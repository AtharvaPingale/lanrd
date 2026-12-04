#pragma once

// The active session (PLAN.md 2): an immutable snapshot published by SessionManager (P2.6) and
// read by rtp-rx (VideoSender) and input-rx without locks.

#include <winsock2.h>

#include <atomic>
#include <cstdint>
#include <memory>

#include "lanrd/crypto.h"

namespace lanrd::host {

struct ActiveSession {
    std::uint64_t sessionGen = 0;  // Increments for every installed session.
    std::uint32_t clientIp = 0;    // IPv4, host byte order.
    std::uint16_t videoPort = 0;   // The client's video port from HELLO.
    std::uint32_t localIp = 0;     // getsockname() of the accepted TCP socket; source for sendFrom.
    crypto::SessionKeys keys;

    ActiveSession() = default;
    ActiveSession(const ActiveSession&) = default;
    ActiveSession& operator=(const ActiveSession&) = default;
    ~ActiveSession() { ::SecureZeroMemory(&keys, sizeof(keys)); }
};

using SessionPtr = std::shared_ptr<const ActiveSession>;

class ActiveSessionSlot {
public:
    SessionPtr load() const { return current_.load(std::memory_order_acquire); }
    void publish(SessionPtr session) {
        current_.store(std::move(session), std::memory_order_release);
    }

private:
    std::atomic<SessionPtr> current_;
};

}  // namespace lanrd::host
