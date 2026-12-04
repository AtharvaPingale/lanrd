#include "lanrd/replay_window.h"

namespace lanrd {

static_assert(ReplayWindow::kSize % 64 == 0, "window must be a whole number of 64-bit words");

bool ReplayWindow::check(std::uint64_t seq) const noexcept {
    if (!any_ || seq > top_) {
        return true;
    }
    if (top_ - seq >= kSize) {
        return false;  // Too old to tell whether it was seen.
    }
    return !test(seq);
}

void ReplayWindow::commit(std::uint64_t seq) noexcept {
    if (!check(seq)) {
        return;
    }
    if (!any_) {
        bits_.fill(0);
        top_ = seq;
        any_ = true;
    } else if (seq > top_) {
        // Slide the window forward: forget the seqs that fall out of it, which share bit
        // positions with the new seqs (top_, seq].
        const std::uint64_t advance = seq - top_;
        if (advance >= kSize) {
            bits_.fill(0);
        } else {
            // Counted loop: `s <= seq` would never end for seq == UINT64_MAX.
            for (std::uint64_t i = 1; i <= advance; ++i) {
                clear(top_ + i);
            }
        }
        top_ = seq;
    }
    set(seq);
}

void ReplayWindow::reset() noexcept {
    bits_.fill(0);
    top_ = 0;
    any_ = false;
}

OpenResult openWithReplay(ReplayWindow& window, crypto::AeadChannel& channel, std::uint64_t seq,
                          std::span<const std::uint8_t> aad, std::span<const std::uint8_t> sealed,
                          std::span<std::uint8_t> out) {
    if (!window.check(seq)) {
        return OpenResult::Replayed;
    }
    if (!channel.open(seq, aad, sealed, out)) {
        return OpenResult::AuthFailed;
    }
    window.commit(seq);
    return OpenResult::Ok;
}

}  // namespace lanrd
