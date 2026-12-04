#pragma once

// Winsock helpers (PLAN.md section 8: RAII for SOCKET).

#include <winsock2.h>
#include <ws2tcpip.h>

#include <cstdint>
#include <span>
#include <string>

namespace lanrd::net {

// Keeps Winsock initialized for its lifetime. Construct one in main() and in each test binary
// that uses sockets; extra instances are cheap (WSAStartup is reference-counted).
class WinsockInit {
public:
    WinsockInit();
    ~WinsockInit();
    WinsockInit(const WinsockInit&) = delete;
    WinsockInit& operator=(const WinsockInit&) = delete;
    bool ok() const { return ok_; }

private:
    bool ok_ = false;
};

// Owns a SOCKET; empty is INVALID_SOCKET. (unique_ptr doesn't fit: SOCKET is an integer.)
class UniqueSocket {
public:
    UniqueSocket() = default;
    explicit UniqueSocket(SOCKET s) : s_(s) {}
    ~UniqueSocket() { reset(); }
    UniqueSocket(UniqueSocket&& o) noexcept : s_(o.release()) {}
    UniqueSocket& operator=(UniqueSocket&& o) noexcept {
        if (this != &o) {
            reset(o.release());
        }
        return *this;
    }
    UniqueSocket(const UniqueSocket&) = delete;
    UniqueSocket& operator=(const UniqueSocket&) = delete;

    SOCKET get() const { return s_; }
    explicit operator bool() const { return s_ != INVALID_SOCKET; }
    SOCKET release() {
        const SOCKET s = s_;
        s_ = INVALID_SOCKET;
        return s;
    }
    void reset(SOCKET s = INVALID_SOCKET) {
        if (s_ != INVALID_SOCKET) {
            ::closesocket(s_);
        }
        s_ = s;
    }

private:
    SOCKET s_ = INVALID_SOCKET;
};

// IPv4 address and port in host byte order.
sockaddr_in makeAddress(std::uint32_t ipv4, std::uint16_t port);

// 127.0.0.1 in host byte order.
inline constexpr std::uint32_t kLoopback = 0x7F000001;

// RFC 1918 (10/8, 172.16/12, 192.168/16) or link-local 169.254/16 (PLAN.md 6.1.6).
constexpr bool isPrivateIpv4(std::uint32_t ip) {
    return (ip >> 24) == 10 || (ip >> 20) == 0xAC1 || (ip >> 16) == 0xC0A8 || (ip >> 16) == 0xA9FE;
}

constexpr bool isLoopbackIpv4(std::uint32_t ip) {
    return (ip >> 24) == 127;
}

// A non-blocking UDP socket bound to ipv4:port. On failure returns an empty socket and sets
// `error`.
UniqueSocket bindUdp(std::uint32_t ipv4, std::uint16_t port, std::wstring& error);

// "<what> failed: <message> (<code>)" for WSAGetLastError().
std::wstring lastSocketError(const wchar_t* what);

// The input socket (PLAN.md 6.1.5): receives INPUT and NACK, sends video and retransmissions.
struct InputSocket {
    UniqueSocket socket;
    int grantedSendBuffer = 0;
    bool connResetDisabled = false;  // SIO_UDP_CONNRESET accepted.
    bool netResetDisabled = false;   // SIO_UDP_NETRESET accepted.
};

inline constexpr int kInputSendBuffer = 4 * 1024 * 1024;

// A blocking UDP socket bound to ipv4:port (0.0.0.0 in production) with SO_SNDBUF set and
// Windows' UDP connection-reset reporting turned off. Failing to turn it off only logs a
// warning (input-rx counts and ignores WSAECONNRESET anyway). On failure returns an empty
// socket and sets `error`.
InputSocket openInputSocket(std::uint32_t ipv4, std::uint16_t port, std::wstring& error,
                            int sendBuffer = kInputSendBuffer);

// One WSASendMsg call: the datagram, its destination, and an IP_PKTINFO control message whose
// ipi_addr is the source address to send from. Holds pointers into itself, so it can't be
// copied or moved.
class SendMessage {
public:
    SendMessage(std::uint32_t localIp, const sockaddr_in& dest,
                std::span<const std::uint8_t> bytes);
    SendMessage(const SendMessage&) = delete;
    SendMessage& operator=(const SendMessage&) = delete;

    WSAMSG* msg() { return &msg_; }
    const WSAMSG& view() const { return msg_; }

private:
    sockaddr_in to_;
    WSABUF buffer_;
    alignas(WSACMSGHDR) char control_[64];
    WSAMSG msg_;
};

// Sends `bytes` to `dest` with source address `localIp` (host byte order), so the packet leaves
// from the address the client connected to even on a PC with several interfaces. Returns 0 or
// the WSA error code.
int sendFrom(SOCKET s, std::uint32_t localIp, const sockaddr_in& dest,
             std::span<const std::uint8_t> bytes);

}  // namespace lanrd::net
