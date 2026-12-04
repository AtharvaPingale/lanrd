#include "rtp_rx.h"

#include <windows.h>

#include <chrono>
#include <cstdint>
#include <future>
#include <mutex>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "net.h"
#include "utf.h"

namespace {

using namespace std::chrono_literals;
using Bytes = std::vector<std::uint8_t>;
using lanrd::host::RtpRx;

// Records every call; all of them come from the rtp-rx thread.
class FakeSink : public lanrd::host::VideoSink {
public:
    void resetSession(std::uint64_t sessionGen) override {
        std::lock_guard l(m);
        resets.push_back(sessionGen);
        frameId = 0;
    }
    void stopStreaming() override {
        std::lock_guard l(m);
        ++stops;
    }
    void beginEpoch(std::uint8_t epoch) override {
        std::lock_guard l(m);
        epochs.push_back(epoch);
    }
    std::uint32_t nextFrameId() const override {
        std::lock_guard l(m);
        return frameId;
    }
    void onAccessUnit(std::span<const std::uint8_t> annexB, bool keyframe) override {
        std::lock_guard l(m);
        units.emplace_back(annexB.begin(), annexB.end());
        keyframes.push_back(keyframe);
        ++frameId;
    }
    void onAccessUnitLost() override {
        std::lock_guard l(m);
        ++lost;
        ++frameId;
    }
    std::size_t unitCount() const {
        std::lock_guard l(m);
        return units.size();
    }

    mutable std::mutex m;
    std::vector<std::uint64_t> resets;
    std::vector<std::uint8_t> epochs;
    std::vector<Bytes> units;
    std::vector<bool> keyframes;
    int lost = 0;
    int stops = 0;
    std::uint32_t frameId = 0;
};

Bytes rtp(std::uint16_t seq, std::uint32_t ts, bool marker, std::uint32_t ssrc,
          const Bytes& payload) {
    Bytes d = {0x80,
               static_cast<std::uint8_t>((marker ? 0x80 : 0) | 96),
               static_cast<std::uint8_t>(seq >> 8),
               static_cast<std::uint8_t>(seq),
               static_cast<std::uint8_t>(ts >> 24),
               static_cast<std::uint8_t>(ts >> 16),
               static_cast<std::uint8_t>(ts >> 8),
               static_cast<std::uint8_t>(ts),
               static_cast<std::uint8_t>(ssrc >> 24),
               static_cast<std::uint8_t>(ssrc >> 16),
               static_cast<std::uint8_t>(ssrc >> 8),
               static_cast<std::uint8_t>(ssrc)};
    d.insert(d.end(), payload.begin(), payload.end());
    return d;
}

const Bytes kSlice = {0x41, 0x9A, 0x02};

template <typename Pred>
bool waitUntil(Pred pred, std::chrono::milliseconds timeout = 2s) {
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        if (pred()) {
            return true;
        }
        std::this_thread::sleep_for(2ms);
    }
    return pred();
}

class RtpRxTest : public ::testing::Test {
protected:
    void SetUp() override {
        ASSERT_TRUE(winsock_.ok());
        // Find a free pair of ports (RTP, RTP + 1).
        for (std::uint16_t port = 41000 + 2 * (::GetCurrentProcessId() % 1000); port < 64000;
             port += 2) {
            rx_ = std::make_unique<RtpRx>(sink_, RtpRx::Options{port, 1 << 20, {}});
            std::wstring error;
            if (rx_->start(error)) {
                port_ = port;
                break;
            }
            rx_.reset();
        }
        ASSERT_TRUE(rx_) << "no free UDP port pair";
        std::wstring error;
        sender_ = lanrd::net::bindUdp(lanrd::net::kLoopback, 0, error);
        ASSERT_TRUE(sender_) << lanrd::toUtf8(error);
    }

    void send(const Bytes& d, std::uint16_t port = 0, SOCKET from = INVALID_SOCKET) {
        const sockaddr_in to = lanrd::net::makeAddress(lanrd::net::kLoopback, port ? port : port_);
        ::sendto(from != INVALID_SOCKET ? from : sender_.get(),
                 reinterpret_cast<const char*>(d.data()), static_cast<int>(d.size()), 0,
                 reinterpret_cast<const sockaddr*>(&to), sizeof(to));
    }

    RtpRx::Stats stats() { return rx_->stats().get(); }

    lanrd::net::WinsockInit winsock_;
    FakeSink sink_;
    std::unique_ptr<RtpRx> rx_;
    std::uint16_t port_ = 0;
    lanrd::net::UniqueSocket sender_;
};

TEST_F(RtpRxTest, ResetVideoResetsTheSessionOnlyWhenSessionGenChanges) {
    EXPECT_EQ(rx_->resetVideo(1).get(), 0u);
    EXPECT_EQ(rx_->resetVideo(1).get(), 0u);
    EXPECT_EQ(rx_->resetVideo(2).get(), 0u);
    std::lock_guard l(sink_.m);
    EXPECT_EQ(sink_.resets, (std::vector<std::uint64_t>{1, 2}));
    EXPECT_EQ(sink_.stops, 3);  // Every ResetVideo stops streaming.
}

TEST_F(RtpRxTest, DropsRtpUntilBeginEpochThenDeliversAccessUnits) {
    rx_->resetVideo(1).get();
    send(rtp(1, 0, true, 0xAAAA, kSlice));
    ASSERT_TRUE(waitUntil([&] { return stats().notStreaming == 1; }));
    EXPECT_EQ(sink_.unitCount(), 0u);

    rx_->beginEpoch(7).get();
    send(rtp(2, 3000, true, 0xAAAA, kSlice));
    ASSERT_TRUE(waitUntil([&] { return sink_.unitCount() == 1; }));
    {
        std::lock_guard l(sink_.m);
        EXPECT_EQ(sink_.epochs, (std::vector<std::uint8_t>{7}));
        EXPECT_EQ(sink_.units[0], (Bytes{0, 0, 0, 1, 0x41, 0x9A, 0x02}));
    }
    const auto s = stats();
    EXPECT_TRUE(s.streaming);
    EXPECT_EQ(s.epoch, 7);
    EXPECT_EQ(s.lockedSsrc, 0xAAAAu);
    EXPECT_EQ(rx_->resetVideo(1).get(), 1u);  // Same session: frame_id kept, reported back.
}

TEST_F(RtpRxTest, LocksToTheFirstSsrcAfterBeginEpoch) {
    rx_->resetVideo(1).get();
    rx_->beginEpoch(1).get();
    send(rtp(1, 0, true, 0x1111, kSlice));
    ASSERT_TRUE(waitUntil([&] { return sink_.unitCount() == 1; }));
    send(rtp(2, 3000, true, 0x2222, kSlice));  // A stale FFmpeg's stream.
    send(rtp(2, 3000, true, 0x1111, kSlice));
    ASSERT_TRUE(waitUntil([&] { return sink_.unitCount() == 2; }));
    EXPECT_EQ(stats().ssrcMismatch, 1u);

    // ResetVideo + BeginEpoch unlock: the next FFmpeg may use any SSRC.
    rx_->resetVideo(1).get();
    rx_->beginEpoch(2).get();
    send(rtp(100, 0, true, 0x2222, kSlice));
    ASSERT_TRUE(waitUntil([&] { return sink_.unitCount() == 3; }));
}

TEST_F(RtpRxTest, ResetVideoDrainsStaleDatagrams) {
    rx_->resetVideo(1).get();
    rx_->beginEpoch(1).get();
    rx_->resetVideo(1).get();  // Not streaming again.
    for (std::uint16_t i = 0; i < 5; ++i) {
        send(rtp(i, 0, false, 0x1, kSlice));
    }
    send(Bytes{1, 2, 3}, static_cast<std::uint16_t>(port_ + 1));  // RTCP
    // Whatever the loop didn't read yet is drained by the next ResetVideo; either way, none
    // of it reaches the sink.
    std::this_thread::sleep_for(20ms);
    rx_->resetVideo(1).get();
    const auto s = stats();
    EXPECT_EQ(s.notStreaming + s.drainedOnReset + s.rtcpDatagrams, 6u);
    EXPECT_EQ(sink_.unitCount(), 0u);
}

TEST_F(RtpRxTest, IgnoresDatagramsNotFromLocalhost) {
    std::wstring error;
    auto other = lanrd::net::bindUdp(0x7F000002, 0, error);  // 127.0.0.2
    ASSERT_TRUE(other) << lanrd::toUtf8(error);
    rx_->resetVideo(1).get();
    rx_->beginEpoch(1).get();
    send(rtp(1, 0, true, 0x1, kSlice), 0, other.get());
    send(Bytes{1, 2, 3}, static_cast<std::uint16_t>(port_ + 1), other.get());
    ASSERT_TRUE(waitUntil([&] { return stats().wrongSource == 2; }));
    EXPECT_EQ(sink_.unitCount(), 0u);
    EXPECT_FALSE(stats().lockedSsrc);  // A foreign datagram doesn't take the SSRC lock.
}

TEST_F(RtpRxTest, ReportsTheReceiveBufferAndRejectsATakenPort) {
    EXPECT_GE(rx_->grantedReceiveBuffer(), 1 << 20);
    FakeSink other;
    RtpRx second(other, RtpRx::Options{port_, 1 << 20, {}});
    std::wstring error;
    EXPECT_FALSE(second.start(error));
    EXPECT_FALSE(error.empty());
}

TEST_F(RtpRxTest, CommandsFailAfterStop) {
    rx_->stop();
    auto f = rx_->resetVideo(1);
    EXPECT_THROW(f.get(), std::future_error);
    EXPECT_FALSE(rx_->failed());
}

}  // namespace
