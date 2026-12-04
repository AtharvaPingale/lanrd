#include "drop_sim.h"

namespace lanrd::testclient {

DropSimulator::DropSimulator(double dropPct, int burst, double dropFramePct, std::uint64_t seed)
    : dropPct_(dropPct),
      burst_(burst < 1 ? 1 : burst),
      dropFramePct_(dropFramePct),
      state_(seed * 0x9E3779B97F4A7C15ull + 1) {}

bool DropSimulator::chance(double pct) {
    if (pct <= 0.0) {
        return false;
    }
    // splitmix64
    std::uint64_t z = (state_ += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    z ^= z >> 31;
    return static_cast<double>(z >> 11) / 9007199254740992.0 * 100.0 < pct;
}

bool DropSimulator::shouldDrop(std::optional<std::pair<std::uint8_t, std::uint32_t>> frame,
                               std::uint64_t seq, std::uint64_t nowUs) {
    if (frame && dropFramePct_ > 0.0) {
        auto [it, fresh] = decided_.try_emplace(*frame, false);
        if (fresh) {
            it->second = chance(dropFramePct_);
            if (it->second) {
                chosen_.insert(*frame);
            }
        }
        if (it->second && ++seen_[seq] <= 2) {
            ++dropped_;
            return true;
        }
    }
    if (burstLeft_ > 0 && nowUs - lastDropUs_ > kBurstGapUs) {
        burstLeft_ = 0;  // The burst is over: nothing arrived for a while.
    }
    if (burstLeft_ > 0) {
        --burstLeft_;
        ++dropped_;
        lastDropUs_ = nowUs;
        return true;
    }
    // A drop event starts with probability P/B, so about P% of datagrams are dropped overall.
    if (chance(dropPct_ / burst_)) {
        burstLeft_ = burst_ - 1;
        ++dropped_;
        lastDropUs_ = nowUs;
        return true;
    }
    return false;
}

}  // namespace lanrd::testclient
