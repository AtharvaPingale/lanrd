#include "accept_server.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "control_test_client.h"
#include "net.h"
#include "transport.h"
#include "utf.h"

namespace {

using namespace std::chrono_literals;
using namespace lanrd;
using host::AcceptServer;
using host::CloseReason;
using host::Connection;
using host::test::TestClient;

TEST(PeerAllowed, PrivateAndOptionallyLoopback) {
    for (const std::uint32_t ip :
         {0x0A000001u, 0xAC100001u, 0xAC1FFFFFu, 0xC0A80101u, 0xA9FE0001u}) {
        EXPECT_TRUE(host::peerAllowed(ip, false)) << std::hex << ip;
    }
    for (const std::uint32_t ip : {0x08080808u, 0xAC200001u, 0xAC0F0001u, 0x64400001u, 0u}) {
        EXPECT_FALSE(host::peerAllowed(ip, true)) << std::hex << ip;
    }
    EXPECT_FALSE(host::peerAllowed(0x7F000001, false));
    EXPECT_TRUE(host::peerAllowed(0x7F000001, true));
    EXPECT_TRUE(host::peerAllowed(0x7F000005, true));
}

TEST(Admit, ReplacesTheSameIpAndIsBusyAtTheLimit) {
    using V = std::vector<std::uint32_t>;
    auto a = host::admit(1, V{});
    EXPECT_FALSE(a.busy);
    EXPECT_FALSE(a.replacePending);

    a = host::admit(2, V{1, 2, 3});
    EXPECT_FALSE(a.busy);
    EXPECT_EQ(a.replacePending, 1u);

    a = host::admit(5, V{1, 2, 3, 4});  // Four from other IPs: the limit.
    EXPECT_TRUE(a.busy);
    a = host::admit(4, V{1, 2, 3, 4});  // Same IP as one of them: replaces it instead.
    EXPECT_FALSE(a.busy);
    EXPECT_EQ(a.replacePending, 3u);
    a = host::admit(5, V{1, 2, 3});
    EXPECT_FALSE(a.busy);
}

class Owner : public host::ConnectionOwner {
public:
    void onAuthenticated(const std::shared_ptr<Connection>&,
                         const host::AuthenticatedInfo& info) override {
        std::lock_guard l(m);
        authenticated.push_back(info.peerIp);
        localIps.push_back(info.localIp);
        cv.notify_all();
    }
    void onControl(const std::shared_ptr<Connection>&, const wire::ControlMessage&) override {}
    void onClosed(const std::shared_ptr<Connection>&, CloseReason r) override {
        std::lock_guard l(m);
        closed.push_back(r);
        cv.notify_all();
    }
    bool waitAuthenticated(std::size_t n) {
        std::unique_lock l(m);
        return cv.wait_for(l, 3s, [&] { return authenticated.size() >= n; });
    }

    std::mutex m;
    std::condition_variable cv;
    std::vector<std::uint32_t> authenticated;
    std::vector<std::uint32_t> localIps;
    std::vector<CloseReason> closed;
};

class AcceptServerTest : public ::testing::Test {
protected:
    void SetUp() override { ASSERT_TRUE(winsock_.ok()); }

    void startServer(bool allowLoopback) {
        AcceptServer::Options o;
        o.bindIp = net::kLoopback;
        o.port = 0;
        o.allowLoopback = allowLoopback;
        server_ = std::make_unique<AcceptServer>(devices_, limiter_, owner_, o);
        std::wstring error;
        ASSERT_TRUE(server_->start(error)) << toUtf8(error);
    }

    // A connected client socket from `sourceIp`, wrapped for the test client.
    std::unique_ptr<host::Transport> connectFrom(std::uint32_t sourceIp) {
        net::UniqueSocket s(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
        const sockaddr_in from = net::makeAddress(sourceIp, 0);
        EXPECT_EQ(::bind(s.get(), reinterpret_cast<const sockaddr*>(&from), sizeof(from)), 0);
        const sockaddr_in to = net::makeAddress(net::kLoopback, server_->port());
        EXPECT_EQ(::connect(s.get(), reinterpret_cast<const sockaddr*>(&to), sizeof(to)), 0);
        return std::make_unique<host::TcpTransport>(std::move(s), 2000ms);
    }

    template <typename Pred>
    bool waitFor(Pred pred) {
        const auto end = std::chrono::steady_clock::now() + 3s;
        while (std::chrono::steady_clock::now() < end) {
            if (pred()) {
                return true;
            }
            std::this_thread::sleep_for(2ms);
        }
        return pred();
    }

    net::WinsockInit winsock_;
    host::SingleDeviceDirectory devices_{host::test::testDeviceId(), host::test::secretOf(7)};
    host::AuthRateLimiter limiter_;
    Owner owner_;
    std::unique_ptr<AcceptServer> server_;
};

TEST_F(AcceptServerTest, RefusesLoopbackUnlessAllowed) {
    startServer(false);
    TestClient c(connectFrom(net::kLoopback), host::test::secretOf(7));
    EXPECT_TRUE(c.closedByHost());
    EXPECT_TRUE(waitFor([&] { return server_->stats().refusedAddress == 1; }));
    EXPECT_EQ(server_->stats().accepted, 0u);
}

TEST_F(AcceptServerTest, HandshakeOverTcp) {
    startServer(true);
    TestClient c(connectFrom(net::kLoopback), host::test::secretOf(7));
    ASSERT_TRUE(c.handshake());
    ASSERT_TRUE(owner_.waitAuthenticated(1));
    std::lock_guard l(owner_.m);
    EXPECT_EQ(owner_.authenticated[0], net::kLoopback);
    EXPECT_EQ(owner_.localIps[0], net::kLoopback);  // getsockname of the accepted socket
}

TEST_F(AcceptServerTest, ASecondPendingConnectionFromTheSameIpClosesTheFirst) {
    startServer(true);
    TestClient first(connectFrom(0x7F000002), host::test::secretOf(7));
    ASSERT_TRUE(waitFor([&] { return server_->stats().accepted == 1; }));
    TestClient second(connectFrom(0x7F000002), host::test::secretOf(7));
    EXPECT_TRUE(first.closedByHost());
    EXPECT_EQ(server_->stats().replacedPending, 1u);
    ASSERT_TRUE(second.handshake());  // The newer one proceeds.
    ASSERT_TRUE(owner_.waitAuthenticated(1));
}

TEST_F(AcceptServerTest, BusyAtTheTotalPendingLimit) {
    startServer(true);
    std::vector<TestClient> pending;
    for (std::uint32_t i = 0; i < kMaxPendingHandshakes; ++i) {
        pending.emplace_back(connectFrom(0x7F000010 + i), host::test::secretOf(7));
        ASSERT_TRUE(waitFor([&] { return server_->stats().accepted == i + 1; }));
    }
    TestClient refused(connectFrom(0x7F000020), host::test::secretOf(7));
    const auto busy = refused.readPlain();
    ASSERT_TRUE(busy);
    ASSERT_TRUE(std::holds_alternative<wire::Error>(*busy));
    EXPECT_EQ(std::get<wire::Error>(*busy).code, static_cast<std::uint16_t>(wire::ErrorCode::Busy));
    EXPECT_TRUE(refused.closedByHost());
    EXPECT_EQ(server_->stats().busy, 1u);

    // Once one of them authenticates it no longer counts as pending.
    ASSERT_TRUE(pending[0].handshake());
    ASSERT_TRUE(owner_.waitAuthenticated(1));
    TestClient next(connectFrom(0x7F000021), host::test::secretOf(7));
    ASSERT_TRUE(next.handshake());
    ASSERT_TRUE(owner_.waitAuthenticated(2));
}

TEST_F(AcceptServerTest, StopClosesEveryConnection) {
    startServer(true);
    TestClient a(connectFrom(0x7F000002), host::test::secretOf(7));
    TestClient b(connectFrom(0x7F000003), host::test::secretOf(7));
    ASSERT_TRUE(b.handshake());
    ASSERT_TRUE(owner_.waitAuthenticated(1));
    server_->stop();
    EXPECT_TRUE(a.closedByHost());
    EXPECT_TRUE(b.closedByHost());
    std::lock_guard l(owner_.m);
    EXPECT_EQ(owner_.closed.size(), 2u);
}

}  // namespace
