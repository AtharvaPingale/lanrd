#include "input_rx.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "lanrd/crypto.h"
#include "lanrd/wire.h"

#include "net.h"
#include "sim_loss.h"
#include "utf.h"

namespace {

using namespace std::chrono_literals;
using namespace lanrd;
using host::InputRx;
using Bytes = std::vector<std::uint8_t>;

std::uint16_t localPort(SOCKET s) {
    sockaddr_in a{};
    int len = sizeof(a);
    ::getsockname(s, reinterpret_cast<sockaddr*>(&a), &len);
    return ::ntohs(a.sin_port);
}

class Sink : public host::InputSink {
public:
    void onInput(const wire::InputEvent& e) override {
        std::lock_guard l(m);
        events.push_back(e);
    }
    std::size_t count() {
        std::lock_guard l(m);
        return events.size();
    }
    std::mutex m;
    std::vector<wire::InputEvent> events;
};

template <typename Pred>
bool waitFor(Pred pred, std::chrono::milliseconds timeout = 2s) {
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        if (pred()) {
            return true;
        }
        std::this_thread::sleep_for(1ms);
    }
    return pred();
}

class InputRxTest : public ::testing::Test {
protected:
    void SetUp() override {
        ASSERT_TRUE(winsock_.ok());
        std::wstring error;
        input_ = net::openInputSocket(net::kLoopback, 0, error);
        ASSERT_TRUE(input_.socket) << toUtf8(error);
        phone_ = net::bindUdp(net::kLoopback, 0, error);  // Sends INPUT/NACK, gets video.
        ASSERT_TRUE(phone_) << toUtf8(error);
        publish(1, 0x40);
    }

    void publish(std::uint64_t gen, std::uint8_t keyByte) {
        auto s = std::make_shared<host::ActiveSession>();
        s->sessionGen = gen;
        s->clientIp = net::kLoopback;
        s->videoPort = localPort(phone_.get());
        s->localIp = net::kLoopback;
        s->keys.input.fill(keyByte);
        s->keys.nack.fill(static_cast<std::uint8_t>(keyByte + 1));
        keys_ = s->keys;
        sessions_.publish(std::move(s));
    }

    void startRx(InputRx::Options o = {}, SOCKET socket = INVALID_SOCKET) {
        rx_ = std::make_unique<InputRx>(socket != INVALID_SOCKET ? socket : input_.socket.get(),
                                        sessions_, *ring_, sink_, o);
        rx_->start();
    }

    Bytes seal(wire::ClientKind kind, std::uint64_t seq, const Bytes& plain,
               const crypto::SessionKeys* keys = nullptr) {
        const auto& k = keys ? *keys : keys_;
        Bytes d(kClientUdpHeaderSize + plain.size() + kGcmTag);
        const auto header = std::span(d).first<kClientUdpHeaderSize>();
        wire::writeClientUdpHeader(header, wire::ClientUdpHeader{kind, seq});
        auto ch = crypto::AeadChannel::create(
            kind == wire::ClientKind::Input ? k.input : k.nack,
            kind == wire::ClientKind::Input ? Channel::Input : Channel::Nack);
        EXPECT_TRUE(ch->seal(seq, header, plain, std::span(d).subspan(kClientUdpHeaderSize)));
        return d;
    }
    Bytes mouse(std::uint16_t x, std::uint16_t y) {
        Bytes p(wire::kInputPlaintextSize);
        wire::encodeInput(wire::MouseAbs{x, y}, p);
        return p;
    }
    Bytes scroll(std::int16_t dy) {
        Bytes p(wire::kInputPlaintextSize);
        wire::encodeInput(wire::Scroll{0, dy}, p);
        return p;
    }
    Bytes nack(std::uint8_t epoch, std::uint32_t frameId, std::vector<wire::NackRange> ranges) {
        wire::Nack n;
        n.epoch = epoch;
        n.frameId = frameId;
        n.rangeCount = static_cast<std::uint8_t>(ranges.size());
        std::copy(ranges.begin(), ranges.end(), n.ranges.begin());
        Bytes p(wire::kMaxNackPlaintext);
        p.resize(wire::encodeNack(n, p));
        return p;
    }

    void send(const Bytes& d, SOCKET from = INVALID_SOCKET) {
        const sockaddr_in to = net::makeAddress(net::kLoopback, localPort(input_.socket.get()));
        ::sendto(from != INVALID_SOCKET ? from : phone_.get(),
                 reinterpret_cast<const char*>(d.data()), static_cast<int>(d.size()), 0,
                 reinterpret_cast<const sockaddr*>(&to), sizeof(to));
    }

    // Datagrams the phone received on its video port within `quiet` of the last one.
    std::vector<Bytes> received(std::chrono::milliseconds quiet = 100ms) {
        std::vector<Bytes> out;
        auto end = std::chrono::steady_clock::now() + quiet;
        while (std::chrono::steady_clock::now() < end) {
            Bytes b(2048);
            const int got = ::recv(phone_.get(), reinterpret_cast<char*>(b.data()),
                                   static_cast<int>(b.size()), 0);
            if (got >= 0) {
                b.resize(static_cast<std::size_t>(got));
                out.push_back(std::move(b));
                end = std::chrono::steady_clock::now() + quiet;
            } else {
                std::this_thread::sleep_for(1ms);
            }
        }
        return out;
    }

    // Stores a frame of `packets` datagrams, each filled with its index.
    void storeFrame(std::uint64_t gen, std::uint8_t epoch, std::uint32_t frameId, int packets) {
        ring_->store(gen, epoch, frameId, static_cast<std::size_t>(packets) * kVideoChunk,
                     [](std::uint16_t index, std::span<std::uint8_t> d) {
                         std::fill(d.begin(), d.end(), static_cast<std::uint8_t>(index));
                         return true;
                     });
    }

    InputRx::Stats stats() { return rx_->stats(); }

    net::WinsockInit winsock_;
    net::InputSocket input_;
    net::UniqueSocket phone_;
    host::ActiveSessionSlot sessions_;
    crypto::SessionKeys keys_;
    std::unique_ptr<host::RetransmitRing> ring_ = std::make_unique<host::RetransmitRing>();
    Sink sink_;
    std::unique_ptr<InputRx> rx_;
};

TEST_F(InputRxTest, InputEventsReachTheSink) {
    startRx();
    send(seal(wire::ClientKind::Input, 0, mouse(100, 200)));
    send(seal(wire::ClientKind::Input, 1, scroll(-120)));
    ASSERT_TRUE(waitFor([&] { return sink_.count() == 2; }));
    std::lock_guard l(sink_.m);
    EXPECT_EQ(std::get<wire::MouseAbs>(sink_.events[0]), (wire::MouseAbs{100, 200}));
    EXPECT_EQ(std::get<wire::Scroll>(sink_.events[1]).dy, -120);
}

TEST_F(InputRxTest, AStaleMouseAbsIsDroppedButScrollIsNot) {
    startRx();
    send(seal(wire::ClientKind::Input, 5, mouse(5, 5)));
    send(seal(wire::ClientKind::Input, 3, mouse(3, 3)));  // Reordered: older than seq 5.
    send(seal(wire::ClientKind::Input, 4, scroll(1)));
    ASSERT_TRUE(waitFor([&] { return stats().datagrams == 3; }));
    ASSERT_TRUE(waitFor([&] { return sink_.count() == 2; }));
    EXPECT_EQ(stats().staleMouse, 1u);
}

TEST_F(InputRxTest, ReplaysAndForgeriesAreDroppedWithoutTouchingTheWindow) {
    startRx();
    Bytes forged = seal(wire::ClientKind::Input, 7, mouse(1, 1));
    forged.back() ^= 0x01;
    send(forged);  // seq 7, bad tag: the window must not record 7.
    ASSERT_TRUE(waitFor([&] { return stats().authFailed == 1; }));
    const Bytes genuine = seal(wire::ClientKind::Input, 7, mouse(2, 2));
    send(genuine);
    send(genuine);  // A replay.
    ASSERT_TRUE(waitFor([&] { return stats().replayed == 1; }));
    EXPECT_EQ(sink_.count(), 1u);
    // INPUT and NACK have separate windows: NACK seq 7 is new.
    send(seal(wire::ClientKind::Nack, 7, nack(1, 0, {{0, 1}})));
    ASSERT_TRUE(waitFor([&] { return stats().nacks == 1; }));
}

TEST_F(InputRxTest, DropsWrongSourcesNoSessionAndMalformedDatagrams) {
    startRx();
    std::wstring error;
    auto other = net::bindUdp(0x7F000002, 0, error);
    ASSERT_TRUE(other) << toUtf8(error);
    send(seal(wire::ClientKind::Input, 0, mouse(1, 1)), other.get());
    ASSERT_TRUE(waitFor([&] { return stats().wrongSource == 1; }));

    send(Bytes{1, 2, 3});
    Bytes badKind = seal(wire::ClientKind::Input, 1, mouse(1, 1));
    badKind[1] = 0x09;
    send(badKind);
    ASSERT_TRUE(waitFor([&] { return stats().malformed == 2; }));

    sessions_.publish(nullptr);
    send(seal(wire::ClientKind::Input, 2, mouse(1, 1)));
    ASSERT_TRUE(waitFor([&] { return stats().noSession == 1; }));
    EXPECT_EQ(sink_.count(), 0u);
}

TEST_F(InputRxTest, ANewSessionGenResetsReplayWindowsAndMouseOrder) {
    startRx();
    send(seal(wire::ClientKind::Input, 10, mouse(1, 1)));
    ASSERT_TRUE(waitFor([&] { return sink_.count() == 1; }));
    const auto oldKeys = keys_;
    publish(2, 0x50);
    send(seal(wire::ClientKind::Input, 0, mouse(2, 2)));  // seq 0 again, new key: accepted.
    ASSERT_TRUE(waitFor([&] { return sink_.count() == 2; }));
    send(seal(wire::ClientKind::Input, 1, mouse(3, 3), &oldKeys));  // The old session's key.
    ASSERT_TRUE(waitFor([&] { return stats().authFailed == 1; }));
    EXPECT_EQ(stats().staleMouse, 0u);
}

TEST_F(InputRxTest, ANackResendsTheOriginalDatagrams) {
    startRx();
    storeFrame(1, 3, 42, 4);
    send(seal(wire::ClientKind::Nack, 0, nack(3, 42, {{1, 2}})));
    const auto got = received();
    ASSERT_EQ(got.size(), 2u);
    for (std::size_t i = 0; i < 2; ++i) {
        EXPECT_EQ(got[i].size(), kMaxVideoDatagram);
        EXPECT_EQ(got[i][0], i + 1);  // Packets 1 and 2, byte for byte.
    }
    send(seal(wire::ClientKind::Nack, 1, nack(3, 42, {wire::kWholeFrame})));
    EXPECT_EQ(received().size(), 4u);  // WHOLE_FRAME, clamped to 4 packets.
    const auto s = stats();
    EXPECT_EQ(s.nacks, 2u);
    EXPECT_EQ(s.rtxPackets, 6u);
    EXPECT_EQ(s.rtxBytes, 6u * kMaxVideoDatagram);
}

TEST_F(InputRxTest, RefusedRetransmissionsAreCounted) {
    startRx(InputRx::Options{480, 0});  // RTX_BUDGET: 3000 bytes, two datagrams.
    storeFrame(1, 1, 5, 6);
    ring_->markEmpty(1, 1, 6);
    send(seal(wire::ClientKind::Nack, 0, nack(1, 99, {{0, 1}})));  // Not in the ring.
    send(seal(wire::ClientKind::Nack, 1, nack(1, 6, {{0, 1}})));   // Discarded by the host.
    send(seal(wire::ClientKind::Nack, 2, nack(2, 5, {{0, 1}})));   // Another epoch.
    // The outcome counters are bumped after `nacks`, so wait for them.
    ASSERT_TRUE(waitFor([&] { return stats().rtxRingMiss + stats().rtxEmptySlot == 3; }));
    EXPECT_EQ(stats().nacks, 3u);
    EXPECT_EQ(stats().rtxRingMiss, 2u);
    EXPECT_EQ(stats().rtxEmptySlot, 1u);

    send(seal(wire::ClientKind::Nack, 3, nack(1, 5, {wire::kWholeFrame})));
    EXPECT_EQ(received().size(), 2u);
    EXPECT_EQ(stats().rtxOverBudget, 4u);
}

TEST_F(InputRxTest, EachPacketIsResentAtMostThreeTimes) {
    startRx();
    storeFrame(1, 1, 5, 1);
    for (std::uint64_t seq = 0; seq < 5; ++seq) {
        send(seal(wire::ClientKind::Nack, seq, nack(1, 5, {{0, 1}})));
    }
    EXPECT_EQ(received().size(), static_cast<std::size_t>(kRtxMaxResends));
    EXPECT_EQ(stats().rtxCapped, 2u);
}

// PLAN.md 9.1: after an ICMP "port unreachable", input-rx keeps receiving.
TEST_F(InputRxTest, ConnectionResetIsCountedAndInputStillFlows) {
    // A socket with Windows' reset reporting left on, to exercise the counting path.
    std::wstring error;
    auto raw = net::bindUdp(net::kLoopback, 0, error);
    ASSERT_TRUE(raw) << toUtf8(error);
    startRx({}, raw.get());
    auto closed = net::bindUdp(net::kLoopback, 0, error);
    const sockaddr_in dead = net::makeAddress(net::kLoopback, localPort(closed.get()));
    closed.reset();
    const char byte = 0;
    ::sendto(raw.get(), &byte, 1, 0, reinterpret_cast<const sockaddr*>(&dead), sizeof(dead));
    ASSERT_TRUE(waitFor([&] { return stats().connResets >= 1; }));

    const sockaddr_in to = net::makeAddress(net::kLoopback, localPort(raw.get()));
    const Bytes d = seal(wire::ClientKind::Input, 0, mouse(9, 9));
    ::sendto(phone_.get(), reinterpret_cast<const char*>(d.data()), static_cast<int>(d.size()), 0,
             reinterpret_cast<const sockaddr*>(&to), sizeof(to));
    ASSERT_TRUE(waitFor([&] { return sink_.count() == 1; }));
    EXPECT_FALSE(rx_->failed());
    rx_->stop();
}

TEST_F(InputRxTest, TheRealInputSocketNeverReportsResets) {
    startRx();
    std::wstring error;
    auto closed = net::bindUdp(net::kLoopback, 0, error);
    const sockaddr_in dead = net::makeAddress(net::kLoopback, localPort(closed.get()));
    closed.reset();
    const char byte = 0;
    ::sendto(input_.socket.get(), &byte, 1, 0, reinterpret_cast<const sockaddr*>(&dead),
             sizeof(dead));
    send(seal(wire::ClientKind::Input, 0, mouse(9, 9)));
    ASSERT_TRUE(waitFor([&] { return sink_.count() == 1; }));
    std::this_thread::sleep_for(50ms);
    EXPECT_EQ(stats().connResets, 0u);
}

TEST_F(InputRxTest, SimulatedLossAppliesToRetransmissionsInDebugBuilds) {
    startRx(InputRx::Options{20000, 100});
    storeFrame(1, 1, 5, 2);
    send(seal(wire::ClientKind::Nack, 0, nack(1, 5, {wire::kWholeFrame})));
    ASSERT_TRUE(waitFor([&] { return stats().nacks == 1; }));
    const auto got = received();
    if (host::SimLoss::kSupported) {
        EXPECT_TRUE(got.empty());
        EXPECT_EQ(stats().simDropped, 2u);
    } else {
        EXPECT_EQ(got.size(), 2u);
    }
}

}  // namespace
