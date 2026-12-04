#include "connection.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "lanrd/crypto.h"
#include "lanrd/wire.h"

#include "control_test_client.h"
#include "memory_transport.h"

namespace {

using namespace std::chrono_literals;
using namespace lanrd;
using host::CloseReason;
using host::Connection;
using host::ConnectionState;
using Bytes = std::vector<std::uint8_t>;
using host::test::defaultHello;
using host::test::secretOf;
using host::test::TestClient;

// Records the callbacks; optionally enqueues a STREAM_CONFIG from onAuthenticated, as
// SessionManager's stream flow will.
class Owner : public host::ConnectionOwner {
public:
    void onAuthenticated(const std::shared_ptr<Connection>& c,
                         const host::AuthenticatedInfo& info) override {
        std::lock_guard l(m);
        authenticated = info;
        if (sendConfig) {
            wire::StreamConfig sc;
            sc.epoch = 1;
            sc.width = 3440;
            sc.height = 1440;
            c->enqueue(sc);
        }
        cv.notify_all();
    }
    void onControl(const std::shared_ptr<Connection>&, const wire::ControlMessage& msg) override {
        std::lock_guard l(controlMutex);
        controls.push_back(msg);
        cv.notify_all();
    }
    void onClosed(const std::shared_ptr<Connection>&, CloseReason r) override {
        std::lock_guard l(m);
        closed.push_back(r);
        cv.notify_all();
    }

    std::optional<CloseReason> waitClosed(std::chrono::milliseconds timeout = 3s) {
        std::unique_lock l(m);
        cv.wait_for(l, timeout, [&] { return !closed.empty(); });
        return closed.empty() ? std::nullopt : std::optional(closed.front());
    }
    // TestClient::handshake() returns once AUTH is sent; the host enables sealing when it has
    // verified it. Messages a test enqueues must wait for that, as the real owner does.
    bool waitAuthenticated(std::chrono::milliseconds timeout = 2s) {
        std::unique_lock l(m);
        return cv.wait_for(l, timeout, [&] { return authenticated.has_value(); });
    }
    bool waitControls(std::size_t n, std::chrono::milliseconds timeout = 2s) {
        std::unique_lock l(controlMutex);
        return cv.wait_for(l, timeout, [&] { return controls.size() >= n; });
    }

    bool sendConfig = false;
    std::mutex m;
    std::mutex controlMutex;  // Guards `controls`.
    std::condition_variable_any cv;
    std::optional<host::AuthenticatedInfo> authenticated;
    std::vector<wire::ControlMessage> controls;
    std::vector<CloseReason> closed;
};

class ConnectionTest : public ::testing::Test {
protected:
    // Creates the connection (host side) and the client for it.
    TestClient connect(crypto::Secret32 clientSecret = secretOf(7), std::size_t capacity = 1 << 20,
                       Connection::Options options = {}) {
        auto [hostSide, clientSide] = host::test::transportPair(capacity);
        conn_ = Connection::create(std::move(hostSide), devices_, 0xC0A80117, 0xC0A80105, limiter_,
                                   owner_, options);
        conn_->start();
        return TestClient(std::move(clientSide), clientSecret);
    }

    void TearDown() override {
        if (conn_) {
            conn_->close(CloseReason::HostClosed);
            const auto end = std::chrono::steady_clock::now() + 3s;
            while (!conn_->finished() && std::chrono::steady_clock::now() < end) {
                std::this_thread::sleep_for(1ms);
            }
            EXPECT_TRUE(conn_->finished());
            conn_.reset();
        }
    }

    host::SingleDeviceDirectory devices_{host::test::testDeviceId(), secretOf(7)};
    host::AuthRateLimiter limiter_;
    Owner owner_;
    std::shared_ptr<Connection> conn_;
};

TEST_F(ConnectionTest, HandshakeDerivesTheSameKeysAndSealsFromTheFirstMessage) {
    owner_.sendConfig = true;
    TestClient c = connect();
    ASSERT_TRUE(c.handshake());
    // STREAM_CONFIG, queued from onAuthenticated, is the first sealed message (counter 0).
    const auto first = c.readSealed();
    ASSERT_TRUE(first);
    ASSERT_TRUE(std::holds_alternative<wire::StreamConfig>(*first));
    EXPECT_EQ(std::get<wire::StreamConfig>(*first).width, 3440);
    {
        std::lock_guard l(owner_.m);
        ASSERT_TRUE(owner_.authenticated);
        EXPECT_EQ(owner_.authenticated->keys.video, c.keys().video);
        EXPECT_EQ(owner_.authenticated->keys.nack, c.keys().nack);
        EXPECT_EQ(owner_.authenticated->hello, defaultHello());
        EXPECT_EQ(owner_.authenticated->peerIp, 0xC0A80117u);
        EXPECT_EQ(owner_.authenticated->localIp, 0xC0A80105u);
    }
    EXPECT_EQ(conn_->state(), ConnectionState::Authenticated);
    conn_->markStreaming();
    EXPECT_EQ(conn_->state(), ConnectionState::Streaming);
}

TEST_F(ConnectionTest, MessagesFromSeveralThreadsGetConsecutiveCounters) {
    TestClient c = connect();
    ASSERT_TRUE(c.handshake());
    ASSERT_TRUE(owner_.waitAuthenticated());
    std::vector<std::thread> threads;
    for (std::uint32_t t = 0; t < 4; ++t) {
        threads.emplace_back([&, t] {
            for (std::uint32_t i = 0; i < 50; ++i) {
                conn_->enqueue(wire::Pong{t * 1000 + i, 0, 0});
            }
        });
    }
    for (auto& t : threads) {
        t.join();
    }
    std::set<std::uint32_t> ids;
    for (int i = 0; i < 200; ++i) {
        const auto m = c.readSealed();  // Fails the test if a counter is skipped or reused.
        ASSERT_TRUE(m) << i;
        ids.insert(std::get<wire::Pong>(*m).pingId);
    }
    EXPECT_EQ(ids.size(), 200u);
}

TEST_F(ConnectionTest, AnswersPingAndForwardsControlMessages) {
    TestClient c = connect();
    ASSERT_TRUE(c.handshake());
    c.sendSealed(wire::Ping{42, 123456789});
    const auto pong = c.readSealed();
    ASSERT_TRUE(pong);
    EXPECT_EQ(std::get<wire::Pong>(*pong).pingId, 42u);
    EXPECT_EQ(std::get<wire::Pong>(*pong).clientTsUs, 123456789u);
    EXPECT_GT(std::get<wire::Pong>(*pong).hostTsUs, 0u);

    c.sendSealed(wire::Start{1});
    c.sendSealedBody(Bytes{0x7F, 1, 2, 3});  // Unknown type: ignored after auth.
    c.sendSealed(wire::RestartEncoder{1});
    c.sendSealed(wire::ClientStats{});
    c.sendSealed(wire::ReleaseAll{});
    ASSERT_TRUE(owner_.waitControls(4));
    std::lock_guard l(owner_.controlMutex);
    ASSERT_EQ(owner_.controls.size(), 4u);
    EXPECT_TRUE(std::holds_alternative<wire::Start>(owner_.controls[0]));
    EXPECT_TRUE(std::holds_alternative<wire::RestartEncoder>(owner_.controls[1]));
    EXPECT_TRUE(std::holds_alternative<wire::ClientStats>(owner_.controls[2]));
    EXPECT_TRUE(std::holds_alternative<wire::ReleaseAll>(owner_.controls[3]));
}

TEST_F(ConnectionTest, StopEndsTheSession) {
    TestClient c = connect();
    ASSERT_TRUE(c.handshake());
    c.sendSealed(wire::Stop{});
    EXPECT_EQ(owner_.waitClosed(), CloseReason::Stop);
    EXPECT_TRUE(c.closedByHost());
    EXPECT_EQ(conn_->state(), ConnectionState::Closed);
}

TEST_F(ConnectionTest, WrongProofIsRecordedAndClosesWithoutAMessage) {
    TestClient c = connect(secretOf(8));  // Not the host's secret.
    EXPECT_FALSE(c.handshake());          // The host's proof doesn't verify...
    // ...so this client sends a wrong AUTH by hand.
    c.sendPlain(wire::Auth{});
    EXPECT_EQ(owner_.waitClosed(), CloseReason::AuthFailed);
    EXPECT_TRUE(c.closedByHost());  // No ERROR message: just the close.
    std::lock_guard l(owner_.m);
    EXPECT_FALSE(owner_.authenticated);
}

TEST_F(ConnectionTest, AnUnknownDeviceIdIsAnAuthFailureWithNoAnswer) {
    TestClient c = connect();
    wire::Hello hello = defaultHello();
    hello.deviceId.fill(0x99);  // No such phone.
    EXPECT_FALSE(c.handshake(hello));
    EXPECT_EQ(owner_.waitClosed(), CloseReason::AuthFailed);
    EXPECT_TRUE(c.closedByHost());
    std::lock_guard l(owner_.m);
    EXPECT_FALSE(owner_.authenticated);
}

TEST_F(ConnectionTest, FiveAuthFailuresBanTheIp) {
    for (int i = 0; i < kAuthFailureLimit; ++i) {
        limiter_.recordFailure(0xC0A80117, host::AuthRateLimiter::Clock::now());
    }
    TestClient c = connect();
    Bytes hello;
    ASSERT_TRUE(wire::encodeControl(defaultHello(), hello));
    c.sendFrame(hello);
    EXPECT_EQ(owner_.waitClosed(), CloseReason::RateLimited);
    EXPECT_TRUE(c.closedByHost());  // No HELLO_ACK.
}

TEST_F(ConnectionTest, VersionMismatchSendsAPlaintextError) {
    TestClient c = connect();
    auto hello = defaultHello();
    hello.version = 1;  // This host speaks 2.
    c.sendPlain(hello);
    const auto m = c.readPlain();
    ASSERT_TRUE(m);
    ASSERT_TRUE(std::holds_alternative<wire::Error>(*m));
    EXPECT_EQ(std::get<wire::Error>(*m).code,
              static_cast<std::uint16_t>(wire::ErrorCode::VersionMismatch));
    EXPECT_TRUE(c.closedByHost());
    EXPECT_EQ(owner_.waitClosed(), CloseReason::VersionMismatch);
}

TEST_F(ConnectionTest, ProtocolErrorsBeforeAuth) {
    {
        TestClient c = connect();
        c.sendPlain(wire::Auth{});  // AUTH before HELLO
        EXPECT_EQ(owner_.waitClosed(), CloseReason::ProtocolError);
    }
    TearDown();
    owner_.closed.clear();
    {
        TestClient c = connect();
        c.sendRaw(Bytes{0, 0, 0, 0});  // Zero-length frame
        EXPECT_EQ(owner_.waitClosed(), CloseReason::ProtocolError);
    }
    TearDown();
    owner_.closed.clear();
    {
        TestClient c = connect();
        c.sendRaw(Bytes{0x01, 0x00, 0x01, 0x00});  // 65537 bytes: over MAX_CONTROL_FRAME
        EXPECT_EQ(owner_.waitClosed(), CloseReason::ProtocolError);
    }
    TearDown();
    owner_.closed.clear();
    {
        TestClient c = connect();
        c.sendFrame(Bytes{0x01, 0x01});  // A malformed HELLO
        EXPECT_EQ(owner_.waitClosed(), CloseReason::ProtocolError);
    }
}

TEST_F(ConnectionTest, ProtocolErrorsAfterAuth) {
    {
        TestClient c = connect();
        ASSERT_TRUE(c.handshake());
        c.sendFrame(Bytes(10, 0));  // Shorter than MIN_SEALED_CONTROL once sealed.
        EXPECT_EQ(owner_.waitClosed(), CloseReason::ProtocolError);
    }
    TearDown();
    owner_.closed.clear();
    {
        TestClient c = connect();
        ASSERT_TRUE(c.handshake());
        c.sendFrame(Bytes(40, 0xAB));  // Right length, wrong tag.
        EXPECT_EQ(owner_.waitClosed(), CloseReason::DecryptFailed);
    }
    TearDown();
    owner_.closed.clear();
    {
        TestClient c = connect();
        ASSERT_TRUE(c.handshake());
        c.sendSealed(wire::StreamConfig{});  // A host-to-client message.
        EXPECT_EQ(owner_.waitClosed(), CloseReason::ProtocolError);
    }
    TearDown();
    owner_.closed.clear();
    {
        TestClient c = connect();
        ASSERT_TRUE(c.handshake());
        c.sendSealedBody(Bytes{0x11});  // START without its epoch: malformed.
        EXPECT_EQ(owner_.waitClosed(), CloseReason::ProtocolError);
    }
}

TEST_F(ConnectionTest, HandshakeAndKeepaliveTimeouts) {
    Connection::Options fast;
    fast.handshakeTimeout = 150ms;
    fast.sessionTimeout = 150ms;
    {
        TestClient c = connect(secretOf(7), 1 << 20, fast);
        EXPECT_EQ(owner_.waitClosed(), CloseReason::HandshakeTimeout);
    }
    TearDown();
    owner_.closed.clear();
    {
        TestClient c = connect(secretOf(7), 1 << 20, fast);
        ASSERT_TRUE(c.handshake());
        // Pings keep it alive past one timeout...
        for (int i = 0; i < 4; ++i) {
            std::this_thread::sleep_for(60ms);
            c.sendSealed(wire::Ping{static_cast<std::uint32_t>(i), 0});
            ASSERT_TRUE(c.readSealed());
        }
        {
            std::lock_guard l(owner_.m);
            EXPECT_TRUE(owner_.closed.empty());
        }
        // ...silence ends it.
        EXPECT_EQ(owner_.waitClosed(), CloseReason::KeepaliveTimeout);
    }
}

TEST_F(ConnectionTest, PeerCloseAndHostClose) {
    {
        TestClient c = connect();
        ASSERT_TRUE(c.handshake());
        conn_->close(CloseReason::Replaced);
        EXPECT_EQ(owner_.waitClosed(), CloseReason::Replaced);
        EXPECT_TRUE(c.closedByHost());
        EXPECT_FALSE(conn_->enqueue(wire::Ping{}));
    }
    TearDown();
    owner_.closed.clear();
    {
        auto c = std::make_unique<TestClient>(connect());
        ASSERT_TRUE(c->handshake());
        c.reset();  // Destroying the client end closes it, like a socket close.
        EXPECT_EQ(owner_.waitClosed(), CloseReason::PeerClosed);
    }
}

TEST_F(ConnectionTest, QueueOverflowClosesTheConnection) {
    Connection::Options small;
    small.queueLimit = 8;
    TestClient c = connect(secretOf(7), 64, small);  // A 64-byte pipe that nobody reads.
    ASSERT_TRUE(c.handshake());
    ASSERT_TRUE(owner_.waitAuthenticated());
    bool refused = false;
    for (int i = 0; i < 1000 && !refused; ++i) {
        refused = !conn_->enqueue(wire::Pong{static_cast<std::uint32_t>(i), 0, 0});
    }
    EXPECT_TRUE(refused);
    EXPECT_EQ(owner_.waitClosed(), CloseReason::QueueOverflow);
}

TEST(AuthRateLimiterTest, BansAfterFiveFailuresWithinTheWindow) {
    host::AuthRateLimiter l;
    const auto t0 = host::AuthRateLimiter::Clock::time_point(1000s);
    for (int i = 0; i < 4; ++i) {
        l.recordFailure(1, t0 + std::chrono::seconds(i));
    }
    EXPECT_FALSE(l.isBanned(1, t0 + 4s));
    l.recordFailure(1, t0 + 4s);
    EXPECT_TRUE(l.isBanned(1, t0 + 4s));
    EXPECT_TRUE(l.isBanned(1, t0 + 63s));
    EXPECT_FALSE(l.isBanned(1, t0 + 64s));  // 60 s after the ban began.
    EXPECT_FALSE(l.isBanned(2, t0 + 4s));   // Per IP.

    // Five failures spread over more than 60 s never ban.
    for (int i = 0; i < 10; ++i) {
        l.recordFailure(3, t0 + std::chrono::seconds(20 * i));
        EXPECT_FALSE(l.isBanned(3, t0 + std::chrono::seconds(20 * i))) << i;
    }
}

TEST(AuthRateLimiterTest, TracksABoundedNumberOfIps) {
    host::AuthRateLimiter l;
    const auto t0 = host::AuthRateLimiter::Clock::time_point(1000s);
    for (int i = 0; i < kAuthFailureLimit; ++i) {
        l.recordFailure(99, t0);  // Banned: kept while the ban lasts.
    }
    for (std::uint32_t ip = 1000; ip < 1000 + 5000; ++ip) {
        l.recordFailure(ip, t0 + 1s);
    }
    EXPECT_LE(l.trackedCount(), host::AuthRateLimiter::kMaxTracked);
    EXPECT_TRUE(l.isBanned(99, t0 + 2s));
}

}  // namespace
