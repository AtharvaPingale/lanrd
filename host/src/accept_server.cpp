#include "accept_server.h"

#include <chrono>
#include <exception>

#include <spdlog/spdlog.h>

#include "lanrd/pairing_uri.h"
#include "lanrd/wire.h"

#include "transport.h"
#include "utf.h"
#include "win_util.h"

namespace lanrd::host {
namespace {

constexpr int kPollMs = 100;  // Also how often finished connections are reaped.
constexpr auto kStopWait = std::chrono::seconds(5);

bool isPending(const Connection& c) {
    const ConnectionState s = c.state();
    return !c.finished() && (s == ConnectionState::AwaitHello || s == ConnectionState::AwaitAuth);
}

// ERROR BUSY in plaintext, written straight to the socket: the connection never gets a
// Connection object.
void sendBusy(SOCKET s) {
    std::vector<std::uint8_t> body;
    if (!wire::encodeControl(wire::Error{static_cast<std::uint16_t>(wire::ErrorCode::Busy),
                                         "too many pending connections"},
                             body)) {
        return;
    }
    std::vector<std::uint8_t> frame(kControlLengthPrefix);
    wire::writeFrameLength(std::span(frame).first<kControlLengthPrefix>(),
                           static_cast<std::uint32_t>(body.size()));
    frame.insert(frame.end(), body.begin(), body.end());
    const DWORD timeoutMs = 500;
    ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeoutMs),
                 sizeof(timeoutMs));
    ::send(s, reinterpret_cast<const char*>(frame.data()), static_cast<int>(frame.size()), 0);
    ::shutdown(s, SD_SEND);
}

}  // namespace

bool peerAllowed(std::uint32_t ip, bool allowLoopback) {
    return net::isPrivateIpv4(ip) || (allowLoopback && net::isLoopbackIpv4(ip));
}

Admission admit(std::uint32_t ip, std::span<const std::uint32_t> pendingIps, int maxPending) {
    Admission a;
    int others = 0;
    for (std::size_t i = 0; i < pendingIps.size(); ++i) {
        if (pendingIps[i] == ip) {
            a.replacePending = i;
        } else {
            ++others;
        }
    }
    if (!a.replacePending && others >= maxPending) {
        a.busy = true;
    }
    return a;
}

AcceptServer::AcceptServer(DeviceDirectory& devices, AuthRateLimiter& limiter,
                           ConnectionOwner& owner, Options options)
    : devices_(devices), limiter_(limiter), owner_(owner), options_(options) {}

AcceptServer::~AcceptServer() {
    stop();
}

bool AcceptServer::start(std::wstring& error) {
    net::UniqueSocket s(::WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0,
                                     WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT));
    if (!s) {
        error = net::lastSocketError(L"socket");
        return false;
    }
    BOOL exclusive = TRUE;
    ::setsockopt(s.get(), SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                 reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
    sockaddr_in addr = net::makeAddress(options_.bindIp, options_.port);
    if (::bind(s.get(), reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        error = net::lastSocketError(L"bind");
        return false;
    }
    if (::listen(s.get(), SOMAXCONN) != 0) {
        error = net::lastSocketError(L"listen");
        return false;
    }
    int len = sizeof(addr);
    ::getsockname(s.get(), reinterpret_cast<sockaddr*>(&addr), &len);
    port_ = ::ntohs(addr.sin_port);
    listener_ = std::move(s);
    stopRequested_ = false;
    thread_ = std::thread([this] { run(); });
    return true;
}

void AcceptServer::stop() {
    stopRequested_ = true;
    if (thread_.joinable()) {
        thread_.join();
    }
    listener_.reset();
}

AcceptServer::Stats AcceptServer::stats() const {
    return Stats{accepted_.load(), refusedAddress_.load(), busy_.load(), replacedPending_.load()};
}

void AcceptServer::run() noexcept {
    win::setCurrentThreadName(L"accept");
    try {
        while (!stopRequested_.load()) {
            WSAPOLLFD fd{listener_.get(), POLLRDNORM, 0};
            const int ready = ::WSAPoll(&fd, 1, kPollMs);
            if (ready == SOCKET_ERROR) {
                spdlog::error("accept: {}", lanrd::toUtf8(net::lastSocketError(L"WSAPoll")));
                break;
            }
            if (ready > 0 && (fd.revents & POLLRDNORM)) {
                acceptOne();
            }
            reap();
        }
    } catch (const std::exception& e) {
        spdlog::critical("accept thread stopped: {}", e.what());
    } catch (...) {
        spdlog::critical("accept thread stopped: unknown exception");
    }
    // Close everything and wait (bounded) for the connections' threads to end.
    for (const auto& c : connections_) {
        c->close(CloseReason::HostClosed);
    }
    const auto end = std::chrono::steady_clock::now() + kStopWait;
    while (!connections_.empty() && std::chrono::steady_clock::now() < end) {
        reap();
        if (!connections_.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
    if (!connections_.empty()) {
        spdlog::warn("accept: {} connections did not finish in time", connections_.size());
    }
    connections_.clear();
}

void AcceptServer::reap() {
    std::erase_if(connections_, [](const auto& c) { return c->finished(); });
}

void AcceptServer::acceptOne() {
    sockaddr_in peer{};
    int peerLen = sizeof(peer);
    net::UniqueSocket s(::accept(listener_.get(), reinterpret_cast<sockaddr*>(&peer), &peerLen));
    if (!s) {
        return;
    }
    ::SetHandleInformation(reinterpret_cast<HANDLE>(s.get()), HANDLE_FLAG_INHERIT, 0);
    const std::uint32_t peerIp = ::ntohl(peer.sin_addr.s_addr);
    if (!peerAllowed(peerIp, options_.allowLoopback)) {
        ++refusedAddress_;
        spdlog::warn("accept: refused {} (not a private address)", pairing::formatIpv4(peerIp));
        return;  // Closed by the destructor.
    }

    std::vector<std::uint32_t> pendingIps;
    std::vector<std::size_t> pendingIndex;
    for (std::size_t i = 0; i < connections_.size(); ++i) {
        if (isPending(*connections_[i])) {
            pendingIps.push_back(connections_[i]->peerIp());
            pendingIndex.push_back(i);
        }
    }
    const Admission a = admit(peerIp, pendingIps);
    if (a.busy) {
        ++busy_;
        spdlog::warn("accept: BUSY for {}", pairing::formatIpv4(peerIp));
        sendBusy(s.get());
        return;
    }
    if (a.replacePending) {
        ++replacedPending_;
        connections_[pendingIndex[*a.replacePending]]->close(CloseReason::Replaced);
    }

    sockaddr_in local{};
    int localLen = sizeof(local);
    ::getsockname(s.get(), reinterpret_cast<sockaddr*>(&local), &localLen);
    const BOOL noDelay = TRUE;
    ::setsockopt(s.get(), IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay),
                 sizeof(noDelay));

    auto transport = std::make_unique<TcpTransport>(std::move(s), options_.sendTimeout);
    auto c =
        Connection::create(std::move(transport), devices_, peerIp, ::ntohl(local.sin_addr.s_addr),
                           limiter_, owner_, options_.connection);
    c->start();
    connections_.push_back(std::move(c));
    ++accepted_;
    spdlog::info("accept: connection from {}", pairing::formatIpv4(peerIp));
}

}  // namespace lanrd::host
