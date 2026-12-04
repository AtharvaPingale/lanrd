#pragma once

// The accept thread (PLAN.md 5.7 "Pending handshakes", 6.1.6): listens on
// 0.0.0.0:control_port, refuses non-private peers, enforces the pending-handshake limits,
// and owns every Connection until it has finished, so none is destroyed on its own thread.

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "lanrd/constants.h"
#include "lanrd/crypto.h"

#include "connection.h"
#include "net.h"
#include "rate_limiter.h"

namespace lanrd::host {

// A peer may connect if its address is private (RFC 1918 or 169.254/16), or loopback when
// allow_loopback is set.
bool peerAllowed(std::uint32_t ip, bool allowLoopback);

struct Admission {
    bool busy = false;                          // Send ERROR BUSY and close.
    std::optional<std::size_t> replacePending;  // Index of a pending connection to close first.
};

// `pendingIps`: the peers of connections still in AWAIT_HELLO or AWAIT_AUTH. A new connection
// from an IP that already has one replaces it; otherwise it is refused with BUSY if
// `maxPending` connections from other IPs are pending.
Admission admit(std::uint32_t ip, std::span<const std::uint32_t> pendingIps,
                int maxPending = kMaxPendingHandshakes);

class AcceptServer {
public:
    struct Options {
        std::uint32_t bindIp = 0;               // 0.0.0.0
        std::uint16_t port = kHostControlPort;  // 0 picks a free port (tests).
        bool allowLoopback = false;
        std::chrono::milliseconds sendTimeout = kSessionTimeout;
        Connection::Options connection;
    };

    struct Stats {
        std::uint64_t accepted = 0;
        std::uint64_t refusedAddress = 0;  // Not private (or loopback without allow_loopback).
        std::uint64_t busy = 0;
        std::uint64_t replacedPending = 0;
    };

    AcceptServer(DeviceDirectory& devices, AuthRateLimiter& limiter, ConnectionOwner& owner,
                 Options options);
    ~AcceptServer();
    AcceptServer(const AcceptServer&) = delete;
    AcceptServer& operator=(const AcceptServer&) = delete;

    // Binds, listens and starts the "accept" thread. False (with `error`) if the port is taken.
    bool start(std::wstring& error);

    // Stops accepting, closes every connection and waits for them to finish.
    void stop();

    std::uint16_t port() const { return port_; }
    Stats stats() const;

private:
    void run() noexcept;
    void acceptOne();
    void reap();

    DeviceDirectory& devices_;
    AuthRateLimiter& limiter_;
    ConnectionOwner& owner_;
    Options options_;
    net::UniqueSocket listener_;
    std::uint16_t port_ = 0;
    std::atomic<bool> stopRequested_{false};
    std::thread thread_;

    std::vector<std::shared_ptr<Connection>> connections_;  // Accept thread only.

    std::atomic<std::uint64_t> accepted_{0};
    std::atomic<std::uint64_t> refusedAddress_{0};
    std::atomic<std::uint64_t> busy_{0};
    std::atomic<std::uint64_t> replacedPending_{0};
};

}  // namespace lanrd::host
