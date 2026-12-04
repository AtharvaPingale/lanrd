#include "net.h"

#include <mswsock.h>
#include <spdlog/spdlog.h>

#include "utf.h"
#include "win_util.h"

namespace lanrd::net {

WinsockInit::WinsockInit() {
    WSADATA data{};
    ok_ = ::WSAStartup(MAKEWORD(2, 2), &data) == 0;
}

WinsockInit::~WinsockInit() {
    if (ok_) {
        ::WSACleanup();
    }
}

sockaddr_in makeAddress(std::uint32_t ipv4, std::uint16_t port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = ::htonl(ipv4);
    a.sin_port = ::htons(port);
    return a;
}

std::wstring lastSocketError(const wchar_t* what) {
    return win::errorMessage(what, static_cast<DWORD>(::WSAGetLastError()));
}

UniqueSocket bindUdp(std::uint32_t ipv4, std::uint16_t port, std::wstring& error) {
    UniqueSocket s(::WSASocketW(AF_INET, SOCK_DGRAM, IPPROTO_UDP, nullptr, 0,
                                WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT));
    if (!s) {
        error = lastSocketError(L"socket");
        return {};
    }
    // Never share the port with another process.
    BOOL exclusive = TRUE;
    if (::setsockopt(s.get(), SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                     reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) != 0) {
        error = lastSocketError(L"setsockopt(SO_EXCLUSIVEADDRUSE)");
        return {};
    }
    const sockaddr_in addr = makeAddress(ipv4, port);
    if (::bind(s.get(), reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        error = lastSocketError(L"bind");
        return {};
    }
    u_long nonBlocking = 1;
    if (::ioctlsocket(s.get(), FIONBIO, &nonBlocking) != 0) {
        error = lastSocketError(L"ioctlsocket(FIONBIO)");
        return {};
    }
    return s;
}

namespace {

bool disableReset(SOCKET s, DWORD code, const wchar_t* name) {
    BOOL report = FALSE;
    DWORD returned = 0;
    if (::WSAIoctl(s, code, &report, sizeof(report), nullptr, 0, &returned, nullptr, nullptr) ==
        0) {
        return true;
    }
    spdlog::warn("input socket: {}; WSAECONNRESET/WSAENETRESET will be counted and ignored",
                 lanrd::toUtf8(lastSocketError(name)));
    return false;
}

}  // namespace

InputSocket openInputSocket(std::uint32_t ipv4, std::uint16_t port, std::wstring& error,
                            int sendBuffer) {
    InputSocket in;
    UniqueSocket s(::WSASocketW(AF_INET, SOCK_DGRAM, IPPROTO_UDP, nullptr, 0,
                                WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT));
    if (!s) {
        error = lastSocketError(L"socket");
        return {};
    }
    BOOL exclusive = TRUE;
    if (::setsockopt(s.get(), SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                     reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) != 0) {
        error = lastSocketError(L"setsockopt(SO_EXCLUSIVEADDRUSE)");
        return {};
    }
    const sockaddr_in addr = makeAddress(ipv4, port);
    if (::bind(s.get(), reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        error = lastSocketError(L"bind");
        return {};
    }
    // Right after binding: an ICMP "port unreachable" from the phone must never surface as a
    // receive error (PLAN.md 6.1.5, pitfall 38).
    in.connResetDisabled = disableReset(s.get(), SIO_UDP_CONNRESET, L"WSAIoctl(SIO_UDP_CONNRESET)");
    in.netResetDisabled = disableReset(s.get(), SIO_UDP_NETRESET, L"WSAIoctl(SIO_UDP_NETRESET)");

    ::setsockopt(s.get(), SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&sendBuffer),
                 sizeof(sendBuffer));
    int len = sizeof(in.grantedSendBuffer);
    ::getsockopt(s.get(), SOL_SOCKET, SO_SNDBUF, reinterpret_cast<char*>(&in.grantedSendBuffer),
                 &len);
    in.socket = std::move(s);
    return in;
}

SendMessage::SendMessage(std::uint32_t localIp, const sockaddr_in& dest,
                         std::span<const std::uint8_t> bytes)
    : to_(dest), buffer_{}, control_{}, msg_{} {
    buffer_.buf = const_cast<char*>(reinterpret_cast<const char*>(bytes.data()));
    buffer_.len = static_cast<ULONG>(bytes.size());
    msg_.name = reinterpret_cast<sockaddr*>(&to_);
    msg_.namelen = sizeof(to_);
    msg_.lpBuffers = &buffer_;
    msg_.dwBufferCount = 1;
    static_assert(sizeof(control_) >= WSA_CMSG_SPACE(sizeof(IN_PKTINFO)));
    msg_.Control.buf = control_;
    msg_.Control.len = static_cast<ULONG>(WSA_CMSG_SPACE(sizeof(IN_PKTINFO)));
    WSACMSGHDR* c = WSA_CMSG_FIRSTHDR(&msg_);
    c->cmsg_level = IPPROTO_IP;
    c->cmsg_type = IP_PKTINFO;
    c->cmsg_len = WSA_CMSG_LEN(sizeof(IN_PKTINFO));
    auto* info = reinterpret_cast<IN_PKTINFO*>(WSA_CMSG_DATA(c));
    info->ipi_addr.s_addr = ::htonl(localIp);
    info->ipi_ifindex = 0;  // Let the stack pick the interface that owns ipi_addr.
}

int sendFrom(SOCKET s, std::uint32_t localIp, const sockaddr_in& dest,
             std::span<const std::uint8_t> bytes) {
    SendMessage m(localIp, dest, bytes);
    DWORD sent = 0;
    if (::WSASendMsg(s, m.msg(), 0, &sent, nullptr, nullptr) != 0) {
        return ::WSAGetLastError();
    }
    return 0;
}

}  // namespace lanrd::net
