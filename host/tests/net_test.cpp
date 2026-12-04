#include "net.h"

#include <chrono>
#include <cstdint>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "utf.h"

namespace {

using namespace std::chrono_literals;
using Bytes = std::vector<std::uint8_t>;
namespace net = lanrd::net;

std::uint16_t localPort(SOCKET s) {
    sockaddr_in a{};
    int len = sizeof(a);
    ::getsockname(s, reinterpret_cast<sockaddr*>(&a), &len);
    return ::ntohs(a.sin_port);
}

// A loopback port nothing listens on.
std::uint16_t closedPort() {
    std::wstring error;
    auto s = net::bindUdp(net::kLoopback, 0, error);
    const std::uint16_t port = localPort(s.get());
    s.reset();
    return port;
}

void sendTo(SOCKET s, std::uint16_t port) {
    const sockaddr_in to = net::makeAddress(net::kLoopback, port);
    const char byte = 1;
    ::sendto(s, &byte, 1, 0, reinterpret_cast<const sockaddr*>(&to), sizeof(to));
}

class NetTest : public ::testing::Test {
protected:
    void SetUp() override { ASSERT_TRUE(winsock_.ok()); }
    net::WinsockInit winsock_;
};

TEST_F(NetTest, InputSocketDisablesConnectionResetReports) {
    std::wstring error;
    auto in = net::openInputSocket(net::kLoopback, 0, error);
    ASSERT_TRUE(in.socket) << lanrd::toUtf8(error);
    EXPECT_TRUE(in.connResetDisabled);
    EXPECT_TRUE(in.netResetDisabled);
    EXPECT_GE(in.grantedSendBuffer, net::kInputSendBuffer);

    const DWORD timeoutMs = 300;
    ASSERT_EQ(::setsockopt(in.socket.get(), SOL_SOCKET, SO_RCVTIMEO,
                           reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs)),
              0);
    sendTo(in.socket.get(), closedPort());  // Answered with ICMP "port unreachable".
    char buffer[16];
    EXPECT_EQ(::recv(in.socket.get(), buffer, sizeof(buffer), 0), SOCKET_ERROR);
    EXPECT_EQ(::WSAGetLastError(), WSAETIMEDOUT);  // Not WSAECONNRESET.
}

// The control case: without SIO_UDP_CONNRESET, the same ICMP makes the next receive fail. This
// shows the test above is not passing vacuously.
TEST_F(NetTest, WithoutTheIoctlAClosedPortResetsTheNextReceive) {
    std::wstring error;
    auto s = net::bindUdp(net::kLoopback, 0, error);  // Non-blocking, reports left on.
    ASSERT_TRUE(s) << lanrd::toUtf8(error);
    sendTo(s.get(), closedPort());
    int last = 0;
    const auto end = std::chrono::steady_clock::now() + 2s;
    while (std::chrono::steady_clock::now() < end) {
        char buffer[16];
        if (::recv(s.get(), buffer, sizeof(buffer), 0) == SOCKET_ERROR) {
            last = ::WSAGetLastError();
            if (last != WSAEWOULDBLOCK) {
                break;
            }
        }
        std::this_thread::sleep_for(2ms);
    }
    EXPECT_EQ(last, WSAECONNRESET);
}

TEST_F(NetTest, InputSocketRejectsATakenPort) {
    std::wstring error;
    auto first = net::openInputSocket(net::kLoopback, 0, error);
    ASSERT_TRUE(first.socket);
    auto second = net::openInputSocket(net::kLoopback, localPort(first.socket.get()), error);
    EXPECT_FALSE(second.socket);
    EXPECT_FALSE(error.empty());
}

TEST_F(NetTest, SendMessageCarriesTheSourceAddressInIpPktinfo) {
    const Bytes payload = {1, 2, 3, 4, 5};
    const sockaddr_in dest = net::makeAddress(0xC0A80117, 9000);  // 192.168.1.23
    net::SendMessage m(0xC0A80105, dest, payload);                // from 192.168.1.5
    const WSAMSG& msg = m.view();

    ASSERT_EQ(msg.namelen, static_cast<INT>(sizeof(sockaddr_in)));
    const auto* to = reinterpret_cast<const sockaddr_in*>(msg.name);
    EXPECT_EQ(to->sin_addr.s_addr, dest.sin_addr.s_addr);
    EXPECT_EQ(to->sin_port, dest.sin_port);
    ASSERT_EQ(msg.dwBufferCount, 1u);
    EXPECT_EQ(msg.lpBuffers[0].len, payload.size());
    EXPECT_EQ(reinterpret_cast<const std::uint8_t*>(msg.lpBuffers[0].buf), payload.data());

    WSAMSG copy = msg;
    WSACMSGHDR* c = WSA_CMSG_FIRSTHDR(&copy);
    ASSERT_NE(c, nullptr);
    EXPECT_EQ(c->cmsg_level, IPPROTO_IP);
    EXPECT_EQ(c->cmsg_type, IP_PKTINFO);
    EXPECT_EQ(c->cmsg_len, WSA_CMSG_LEN(sizeof(IN_PKTINFO)));
    const auto* info = reinterpret_cast<const IN_PKTINFO*>(WSA_CMSG_DATA(c));
    EXPECT_EQ(info->ipi_addr.s_addr, ::htonl(0xC0A80105));
    EXPECT_EQ(info->ipi_ifindex, 0u);
    EXPECT_EQ(WSA_CMSG_NXTHDR(&copy, c), nullptr);  // Exactly one control message.
}

// From a socket bound to 0.0.0.0 (as in production), sendFrom delivers with local_ip as the
// source. Windows accepts an IP_PKTINFO source only if the host owns it on the route to the
// destination, so loopback offers just 127.0.0.1 (127.0.0.2 is not an assigned address).
// Choosing between two real interfaces is checked in H2 step 5.
TEST_F(NetTest, SendFromDeliversWithTheGivenSourceAddress) {
    std::wstring error;
    auto in = net::openInputSocket(INADDR_ANY, 0, error);
    ASSERT_TRUE(in.socket) << lanrd::toUtf8(error);
    auto receiver = net::bindUdp(net::kLoopback, 0, error);
    ASSERT_TRUE(receiver) << lanrd::toUtf8(error);
    const sockaddr_in dest = net::makeAddress(net::kLoopback, localPort(receiver.get()));

    const Bytes payload = {0x5A};
    ASSERT_EQ(net::sendFrom(in.socket.get(), net::kLoopback, dest, payload), 0);
    sockaddr_in from{};
    int fromLen = sizeof(from);
    char buffer[16];
    int got = SOCKET_ERROR;
    const auto end = std::chrono::steady_clock::now() + 2s;
    while (got == SOCKET_ERROR && std::chrono::steady_clock::now() < end) {
        got = ::recvfrom(receiver.get(), buffer, sizeof(buffer), 0,
                         reinterpret_cast<sockaddr*>(&from), &fromLen);
        if (got == SOCKET_ERROR) {
            std::this_thread::sleep_for(1ms);
        }
    }
    ASSERT_EQ(got, 1);
    EXPECT_EQ(static_cast<std::uint8_t>(buffer[0]), payload[0]);
    EXPECT_EQ(::ntohl(from.sin_addr.s_addr), net::kLoopback);
    EXPECT_EQ(::ntohs(from.sin_port), localPort(in.socket.get()));
}

// The stack really applies the IP_PKTINFO source: one the host doesn't own is refused rather
// than silently replaced (a plain sendto would succeed).
TEST_F(NetTest, SendFromRefusesASourceTheHostDoesNotOwn) {
    std::wstring error;
    auto in = net::openInputSocket(INADDR_ANY, 0, error);
    ASSERT_TRUE(in.socket) << lanrd::toUtf8(error);
    auto receiver = net::bindUdp(net::kLoopback, 0, error);
    ASSERT_TRUE(receiver) << lanrd::toUtf8(error);
    const sockaddr_in dest = net::makeAddress(net::kLoopback, localPort(receiver.get()));
    const Bytes payload = {1};
    EXPECT_NE(net::sendFrom(in.socket.get(), 0xC0000201, dest, payload), 0);  // 192.0.2.1
    EXPECT_EQ(::sendto(in.socket.get(), reinterpret_cast<const char*>(payload.data()), 1, 0,
                       reinterpret_cast<const sockaddr*>(&dest), sizeof(dest)),
              1);
}

}  // namespace
