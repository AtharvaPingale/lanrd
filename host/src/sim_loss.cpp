#include "sim_loss.h"

#include <algorithm>
#include <random>

#include <spdlog/spdlog.h>

namespace lanrd::host {
namespace {

constexpr std::uint32_t kScale = 1'000'000;

}  // namespace

SimLoss::SimLoss(double pct, const char* what) : state_(std::random_device{}() | 1ull) {
    pct = std::clamp(pct, 0.0, 100.0);
    if (pct > 0.0 && !kSupported) {
        spdlog::warn("{}: sim_loss_pct {} ignored: simulated loss works only in Debug builds", what,
                     pct);
        pct = 0.0;
    }
    pct_ = pct;
    threshold_ = static_cast<std::uint32_t>(pct * (kScale / 100));
    if (pct_ > 0.0) {
        spdlog::warn("{}: simulating {}% loss of outgoing video datagrams", what, pct_);
    }
}

bool SimLoss::drop() noexcept {
    if (threshold_ == 0) {
        return false;
    }
    // xorshift64: cheap, allocation-free, good enough for a test knob.
    state_ ^= state_ << 13;
    state_ ^= state_ >> 7;
    state_ ^= state_ << 17;
    return static_cast<std::uint32_t>((state_ >> 11) % kScale) < threshold_;
}

}  // namespace lanrd::host
