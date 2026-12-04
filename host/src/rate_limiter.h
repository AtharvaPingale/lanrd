#pragma once

// Auth-failure rate limiting (PLAN.md 5.1, 5.2): AUTH_FAILURE_LIMIT failed proofs from one IP
// within AUTH_FAILURE_WINDOW ban that IP for AUTH_BAN_DURATION. Shared by every connection's
// reader thread. Memory is bounded: at most kMaxTracked IPs are tracked.

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <unordered_map>

#include "lanrd/constants.h"

namespace lanrd::host {

class AuthRateLimiter {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::size_t kMaxTracked = 1024;

    bool isBanned(std::uint32_t ip, Clock::time_point now);
    void recordFailure(std::uint32_t ip, Clock::time_point now);
    std::size_t trackedCount() const;

private:
    struct Entry {
        std::array<Clock::time_point, kAuthFailureLimit> failures{};  // Ring of the latest.
        int count = 0;                                                // Valid entries, <= limit.
        int next = 0;
        Clock::time_point bannedUntil{};
        Clock::time_point lastSeen{};
    };

    void prune(Clock::time_point now);

    mutable std::mutex mutex_;
    std::unordered_map<std::uint32_t, Entry> entries_;
};

}  // namespace lanrd::host
