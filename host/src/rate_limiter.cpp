#include "rate_limiter.h"

#include <algorithm>

namespace lanrd::host {

bool AuthRateLimiter::isBanned(std::uint32_t ip, Clock::time_point now) {
    std::lock_guard lock(mutex_);
    const auto it = entries_.find(ip);
    return it != entries_.end() && now < it->second.bannedUntil;
}

void AuthRateLimiter::recordFailure(std::uint32_t ip, Clock::time_point now) {
    std::lock_guard lock(mutex_);
    if (entries_.size() >= kMaxTracked && !entries_.contains(ip)) {
        prune(now);
    }
    Entry& e = entries_[ip];
    e.lastSeen = now;
    e.failures[static_cast<std::size_t>(e.next)] = now;
    e.next = (e.next + 1) % kAuthFailureLimit;
    e.count = std::min(e.count + 1, kAuthFailureLimit);
    // With the ring full, `next` points at the oldest of the last kAuthFailureLimit failures.
    if (e.count == kAuthFailureLimit &&
        now - e.failures[static_cast<std::size_t>(e.next)] <= kAuthFailureWindow) {
        e.bannedUntil = now + kAuthBanDuration;
        e.count = 0;
        e.next = 0;
    }
}

std::size_t AuthRateLimiter::trackedCount() const {
    std::lock_guard lock(mutex_);
    return entries_.size();
}

void AuthRateLimiter::prune(Clock::time_point now) {
    // Drop IPs that are neither banned nor have a failure inside the window.
    std::erase_if(entries_, [&](const auto& kv) {
        const Entry& e = kv.second;
        return now >= e.bannedUntil && now - e.lastSeen > kAuthFailureWindow;
    });
    if (entries_.size() < kMaxTracked) {
        return;
    }
    // Still full (a flood of distinct IPs): drop the least recently seen unbanned one.
    auto victim = entries_.end();
    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
        if (now < it->second.bannedUntil) {
            continue;
        }
        if (victim == entries_.end() || it->second.lastSeen < victim->second.lastSeen) {
            victim = it;
        }
    }
    if (victim == entries_.end()) {
        victim = entries_.begin();  // Every tracked IP is banned: drop an arbitrary one.
    }
    entries_.erase(victim);
}

}  // namespace lanrd::host
