#include "video_sender.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "lanrd/crypto.h"
#include "lanrd/wire.h"

#include "host_clock.h"
#include "net.h"
#include "rtp_rx.h"
#include "sim_loss.h"
#include "utf.h"

namespace {

using namespace std::chrono_literals;
using Bytes = std::vector<std::uint8_t>;
using lanrd::host::ActiveSession;
using lanrd::host::RetransmitRing;
using lanrd::host::RtxBudget;
using lanrd::host::RtxScratch;
using lanrd::host::RtxStatus;
using lanrd::host::VideoSender;
namespace net = lanrd::net;
namespace wire = lanrd::wire;

std::uint16_t localPort(SOCKET s) {
    sockaddr_in a{};
    int len = sizeof(a);
    ::getsockname(s, reinterpret_cast<sockaddr*>(&a), &len);
    return ::ntohs(a.sin_port);
}

Bytes accessUnit(std::size_t n, std::uint8_t seed) {
    Bytes b(n);
    for (std::size_t i = 0; i < n; ++i) {
        b[i] = static_cast<std::uint8_t>(seed + i * 31);
    }
    return b;
}

struct Opened {
    wire::VideoHeader header;
    Bytes plaintext;
};

class VideoSenderTest : public ::testing::Test {
protected:
    void SetUp() override {
        ASSERT_TRUE(winsock_.ok());
        std::wstring error;
        input_ = net::openInputSocket(net::kLoopback, 0, error);
        ASSERT_TRUE(input_.socket) << lanrd::toUtf8(error);
        client_ = net::bindUdp(net::kLoopback, 0, error);
        ASSERT_TRUE(client_) << lanrd::toUtf8(error);
        publish(1, 0x11);
    }

    void publish(std::uint64_t gen, std::uint8_t keyByte) {
        auto s = std::make_shared<ActiveSession>();
        s->sessionGen = gen;
        s->clientIp = net::kLoopback;
        s->videoPort = localPort(client_.get());
        s->localIp = net::kLoopback;
        s->keys.video.fill(keyByte);
        s->keys.nack.fill(static_cast<std::uint8_t>(keyByte + 1));
        videoKey_ = s->keys.video;
        sessions_.publish(std::move(s));
    }

    void makeSender(VideoSender::Options options = {}) {
        sender_ = std::make_unique<VideoSender>(input_.socket.get(), sessions_, *ring_, options);
    }

    // Receives exactly `n` datagrams: waits up to 2 s for them, then 30 ms more for extras.
    std::vector<Bytes> receive(std::size_t n) {
        std::vector<Bytes> out;
        const auto poll = [&] {
            Bytes buffer(2048);
            const int got = ::recv(client_.get(), reinterpret_cast<char*>(buffer.data()),
                                   static_cast<int>(buffer.size()), 0);
            if (got < 0) {
                std::this_thread::sleep_for(1ms);
                return;
            }
            buffer.resize(static_cast<std::size_t>(got));
            out.push_back(std::move(buffer));
        };
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        while (out.size() < n && std::chrono::steady_clock::now() < deadline) {
            poll();
        }
        const auto quiet = std::chrono::steady_clock::now() + 30ms;
        while (std::chrono::steady_clock::now() < quiet) {
            poll();
        }
        EXPECT_EQ(out.size(), n);
        return out;
    }

    std::optional<Opened> open(const Bytes& datagram, const lanrd::crypto::Key16& key) {
        const auto parsed = wire::parseVideoDatagram(datagram);
        if (!parsed) {
            return std::nullopt;
        }
        auto channel = lanrd::crypto::AeadChannel::create(key, lanrd::Channel::Video);
        Opened o{parsed->header, Bytes(parsed->sealed.size() - lanrd::kGcmTag)};
        if (!channel->open(parsed->header.seq, parsed->aad, parsed->sealed, o.plaintext)) {
            return std::nullopt;
        }
        return o;
    }
    std::optional<Opened> open(const Bytes& datagram) { return open(datagram, videoKey_); }

    net::WinsockInit winsock_;
    net::InputSocket input_;
    net::UniqueSocket client_;
    lanrd::host::ActiveSessionSlot sessions_;
    lanrd::crypto::Key16 videoKey_{};
    std::unique_ptr<RetransmitRing> ring_ = std::make_unique<RetransmitRing>();
    std::unique_ptr<VideoSender> sender_;
};

TEST_F(VideoSenderTest, DropsWithoutConsumingAFrameIdWhileNotStreaming) {
    makeSender();
    sender_->resetSession(1);
    const Bytes au = accessUnit(100, 1);
    sender_->onAccessUnit(au, true);
    sender_->onAccessUnitLost();
    EXPECT_EQ(sender_->nextFrameId(), 0u);
    EXPECT_EQ(sender_->stats().notStreaming, 2u);

    sender_->beginEpoch(1);
    sender_->stopStreaming();
    sender_->onAccessUnit(au, true);
    EXPECT_EQ(sender_->nextFrameId(), 0u);
    EXPECT_EQ(sender_->stats().notStreaming, 3u);
    receive(0);
}

TEST_F(VideoSenderTest, SplitsSealsAndSendsEachAccessUnit) {
    makeSender();
    sender_->resetSession(1);
    sender_->beginEpoch(5);
    const Bytes key = accessUnit(2500, 3);
    sender_->onAccessUnit(key, true);
    const auto first = receive(3);
    ASSERT_EQ(first.size(), 3u);
    Bytes joined;
    std::optional<std::uint32_t> ts;
    for (std::size_t i = 0; i < 3; ++i) {
        const auto o = open(first[i]);
        ASSERT_TRUE(o) << i;
        const auto& h = o->header;
        EXPECT_EQ(h.epoch, 5);
        EXPECT_EQ(h.seq, i);
        EXPECT_EQ(h.frameId, 0u);
        EXPECT_EQ(h.packetIndex, i);
        EXPECT_EQ(h.packetCount, 3);
        EXPECT_TRUE(h.keyframe());
        EXPECT_EQ(h.last(), i == 2);
        if (!ts) {
            ts = h.hostSendTsUs;
        }
        EXPECT_EQ(h.hostSendTsUs, *ts);  // Taken once per frame.
        EXPECT_EQ(o->plaintext.size(), i < 2 ? 1200u : 100u);
        joined.insert(joined.end(), o->plaintext.begin(), o->plaintext.end());
    }
    EXPECT_EQ(joined, key);

    const Bytes delta = accessUnit(1200, 9);  // Exactly one full chunk.
    sender_->onAccessUnit(delta, false);
    const auto second = receive(1);
    ASSERT_EQ(second.size(), 1u);
    const auto o = open(second[0]);
    ASSERT_TRUE(o);
    EXPECT_EQ(o->header.seq, 3u);  // The K_video counter continues across frames.
    EXPECT_EQ(o->header.frameId, 1u);
    EXPECT_FALSE(o->header.keyframe());
    EXPECT_TRUE(o->header.last());
    EXPECT_EQ(o->plaintext, delta);

    EXPECT_EQ(sender_->nextFrameId(), 2u);
    const auto s = sender_->stats();
    EXPECT_EQ(s.framesSent, 2u);
    EXPECT_EQ(s.packetsSent, 4u);
    EXPECT_EQ(s.bytesSent, 2 * 1240u + 140u + 1240u);
    EXPECT_EQ(s.sendErrors, 0u);
}

TEST_F(VideoSenderTest, RingHoldsExactlyTheSentDatagrams) {
    makeSender();
    sender_->resetSession(1);
    sender_->beginEpoch(2);
    sender_->onAccessUnit(accessUnit(3000, 4), false);
    const auto sent = receive(3);
    RtxBudget budget(20000);
    RtxScratch scratch;
    const auto r = ring_->collect(1, 2, 0, std::vector<wire::NackRange>{wire::kWholeFrame}, budget,
                                  RtxBudget::Clock::now(), scratch);
    ASSERT_EQ(r.status, RtxStatus::Collected);
    ASSERT_EQ(scratch.size(), 3u);
    for (std::size_t i = 0; i < 3; ++i) {
        const auto d = scratch.datagram(i);
        EXPECT_EQ(Bytes(d.begin(), d.end()), sent[i]) << i;
    }
    // Another epoch or session never matches.
    EXPECT_EQ(ring_
                  ->collect(1, 3, 0, std::vector<wire::NackRange>{{0, 1}}, budget,
                            RtxBudget::Clock::now(), scratch)
                  .status,
              RtxStatus::RingMiss);
}

TEST_F(VideoSenderTest, LostAccessUnitConsumesAFrameIdAndEmptiesItsSlot) {
    makeSender();
    sender_->resetSession(1);
    sender_->beginEpoch(0);
    sender_->onAccessUnitLost();
    EXPECT_EQ(sender_->nextFrameId(), 1u);
    sender_->onAccessUnit(accessUnit(10, 0), false);
    const auto d = receive(1);
    ASSERT_EQ(d.size(), 1u);
    EXPECT_EQ(open(d[0])->header.frameId, 1u);
    EXPECT_EQ(open(d[0])->header.seq, 0u);  // Nothing was sealed for the lost one.

    RtxBudget budget(20000);
    RtxScratch scratch;
    EXPECT_EQ(ring_
                  ->collect(1, 0, 0, std::vector<wire::NackRange>{wire::kWholeFrame}, budget,
                            RtxBudget::Clock::now(), scratch)
                  .status,
              RtxStatus::EmptySlot);
    EXPECT_EQ(sender_->stats().framesLost, 1u);
}

TEST_F(VideoSenderTest, NewSessionResetsCounterFrameIdAndRing) {
    makeSender();
    sender_->resetSession(1);
    sender_->beginEpoch(1);
    sender_->onAccessUnit(accessUnit(2000, 1), true);
    receive(2);
    EXPECT_EQ(sender_->nextFrameId(), 1u);

    publish(2, 0x22);
    sender_->resetSession(2);
    EXPECT_EQ(sender_->nextFrameId(), 0u);
    RtxBudget budget(20000);
    RtxScratch scratch;
    EXPECT_EQ(ring_
                  ->collect(1, 1, 0, std::vector<wire::NackRange>{wire::kWholeFrame}, budget,
                            RtxBudget::Clock::now(), scratch)
                  .status,
              RtxStatus::RingMiss);

    sender_->beginEpoch(1);
    sender_->onAccessUnit(accessUnit(500, 2), true);
    const auto d = receive(1);
    ASSERT_EQ(d.size(), 1u);
    const auto o = open(d[0]);  // The new session's K_video.
    ASSERT_TRUE(o);
    EXPECT_EQ(o->header.seq, 0u);
    EXPECT_EQ(o->header.frameId, 0u);
    lanrd::crypto::Key16 oldKey;
    oldKey.fill(0x11);
    EXPECT_FALSE(open(d[0], oldKey));
}

TEST_F(VideoSenderTest, WithoutAMatchingSessionFramesAreConsumedButNotSent) {
    makeSender();
    sender_->resetSession(3);  // Published: gen 1.
    sender_->beginEpoch(0);
    sender_->onAccessUnit(accessUnit(100, 0), true);
    EXPECT_EQ(sender_->nextFrameId(), 1u);
    EXPECT_EQ(sender_->stats().noSession, 1u);
    receive(0);
}

TEST_F(VideoSenderTest, PacingBusyWaitsBetweenBursts) {
    makeSender({.pacingBurst = 1, .pacingGapUs = 3000});
    sender_->resetSession(1);
    sender_->beginEpoch(0);
    const auto start = std::chrono::steady_clock::now();
    sender_->onAccessUnit(accessUnit(3 * 1200, 0), false);  // 3 packets: 2 gaps, none after.
    const auto elapsed = std::chrono::steady_clock::now() - start;
    EXPECT_GE(elapsed, 6ms);
    EXPECT_LT(elapsed, 500ms);
    receive(3);
}

TEST_F(VideoSenderTest, SimulatedLossOnlyInDebugBuilds) {
    makeSender({.simLossPct = 100});
    sender_->resetSession(1);
    sender_->beginEpoch(0);
    sender_->onAccessUnit(accessUnit(2500, 0), false);
    if (lanrd::host::SimLoss::kSupported) {
        receive(0);
        EXPECT_EQ(sender_->stats().simDropped, 3u);
        // Dropped packets are still in the ring, ready for a NACK.
        RtxBudget budget(20000);
        RtxScratch scratch;
        EXPECT_EQ(ring_
                      ->collect(1, 0, 0, std::vector<wire::NackRange>{wire::kWholeFrame}, budget,
                                RtxBudget::Clock::now(), scratch)
                      .packets,
                  3u);
    } else {
        receive(3);
        EXPECT_EQ(sender_->stats().simDropped, 0u);
    }
}

TEST(SimLossTest, DropsAboutTheConfiguredShare) {
    lanrd::host::SimLoss none(0, "test");
    lanrd::host::SimLoss half(50, "test");
    lanrd::host::SimLoss all(100, "test");
    int dropped = 0;
    for (int i = 0; i < 100000; ++i) {
        EXPECT_FALSE(none.drop());
        dropped += half.drop() ? 1 : 0;
        EXPECT_EQ(all.drop(), lanrd::host::SimLoss::kSupported);
    }
    if (lanrd::host::SimLoss::kSupported) {
        EXPECT_NEAR(dropped, 50000, 1500);
        EXPECT_EQ(half.pct(), 50.0);
    } else {
        EXPECT_EQ(dropped, 0);
        EXPECT_EQ(half.pct(), 0.0);
    }
}

TEST(HostClockTest, MonotonicMicrosecondsAndBusyWait) {
    const auto a = lanrd::host::hostClockUs();
    const auto start = std::chrono::steady_clock::now();
    lanrd::host::busyWaitUs(2000);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    const auto b = lanrd::host::hostClockUs();
    EXPECT_GE(elapsed, 2ms);
    EXPECT_GE(b - a, 2000u);
    EXPECT_LT(b - a, 1'000'000u);
}

// rtp-rx feeding VideoSender: RTP in on 127.0.0.1, sealed video out to the client.
TEST_F(VideoSenderTest, RtpRxDeliversThroughVideoSender) {
    makeSender();
    std::unique_ptr<lanrd::host::RtpRx> rx;
    std::uint16_t port = 0;
    for (std::uint16_t p = 43000 + 2 * (::GetCurrentProcessId() % 1000); p < 64000; p += 2) {
        rx = std::make_unique<lanrd::host::RtpRx>(*sender_,
                                                  lanrd::host::RtpRx::Options{p, 1 << 20, {}});
        std::wstring error;
        if (rx->start(error)) {
            port = p;
            break;
        }
        rx.reset();
    }
    ASSERT_TRUE(rx);
    EXPECT_EQ(rx->resetVideo(1).get(), 0u);
    rx->beginEpoch(4).get();

    const Bytes rtp = {0x80, 0x80 | 96, 0, 1, 0, 0, 0, 0, 0, 0, 0, 9, 0x65, 0xAA, 0xBB};
    const sockaddr_in to = net::makeAddress(net::kLoopback, port);
    std::wstring error;
    auto ffmpeg = net::bindUdp(net::kLoopback, 0, error);
    ::sendto(ffmpeg.get(), reinterpret_cast<const char*>(rtp.data()), static_cast<int>(rtp.size()),
             0, reinterpret_cast<const sockaddr*>(&to), sizeof(to));

    const auto d = receive(1);
    ASSERT_EQ(d.size(), 1u);
    const auto o = open(d[0]);
    ASSERT_TRUE(o);
    EXPECT_EQ(o->header.epoch, 4);
    EXPECT_TRUE(o->header.keyframe());
    EXPECT_EQ(o->plaintext, (Bytes{0, 0, 0, 1, 0x65, 0xAA, 0xBB}));
    EXPECT_EQ(rx->resetVideo(1).get(), 1u);  // Same session: frame_id kept.
    rx->stop();
}

}  // namespace
