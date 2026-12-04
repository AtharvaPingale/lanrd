#pragma once

// Anti-replay window over 64-bit sequence numbers (PLAN.md 5.4, 7.2; PROTOCOL.md section 5).
// Accepts each seq at most once, and rejects anything kReplayWindow or more behind the newest
// accepted seq. check() has no side effects; commit() records a seq and must only be called
// after the packet authenticated. One window per key, owned by one thread.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "lanrd/constants.h"
#include "lanrd/crypto.h"

namespace lanrd {

class ReplayWindow {
public:
    static constexpr std::size_t kSize = kReplayWindow;

    // True if `seq` would be accepted: newer than everything so far, or within the window and
    // not seen yet.
    bool check(std::uint64_t seq) const noexcept;

    // Records `seq` as seen. Call only after check(seq) returned true and the packet
    // authenticated; committing a rejected seq is a no-op.
    void commit(std::uint64_t seq) noexcept;

    void reset() noexcept;

    bool empty() const noexcept { return !any_; }
    std::uint64_t newest() const noexcept { return top_; }

private:
    bool test(std::uint64_t seq) const noexcept {
        return (bits_[(seq % kSize) / 64] >> (seq % 64)) & 1u;
    }
    void set(std::uint64_t seq) noexcept {
        bits_[(seq % kSize) / 64] |= std::uint64_t{1} << (seq % 64);
    }
    void clear(std::uint64_t seq) noexcept {
        bits_[(seq % kSize) / 64] &= ~(std::uint64_t{1} << (seq % 64));
    }

    std::array<std::uint64_t, kSize / 64> bits_{};
    std::uint64_t top_ = 0;
    bool any_ = false;
};

enum class OpenResult {
    Ok,
    Replayed,    // Duplicate or too old: dropped before decryption.
    AuthFailed,  // Tag mismatch: dropped; the window is unchanged.
};

// The receiver order from PLAN.md 5.4: window.check(seq) -> AEAD open -> window.commit(seq)
// only if open succeeded. `out` must hold sealed.size() - kGcmTag bytes.
OpenResult openWithReplay(ReplayWindow& window, crypto::AeadChannel& channel, std::uint64_t seq,
                          std::span<const std::uint8_t> aad, std::span<const std::uint8_t> sealed,
                          std::span<std::uint8_t> out);

}  // namespace lanrd
