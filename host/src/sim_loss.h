#pragma once

// sim_loss_pct (PLAN.md 6.1.1): drops a percentage of outgoing video datagrams, including
// retransmissions, to exercise the NACK path. Debug builds only; Release builds ignore the
// setting and log a warning. Each sending thread owns its own instance (not thread-safe).

#include <cstdint>

namespace lanrd::host {

class SimLoss {
public:
#ifdef NDEBUG
    static constexpr bool kSupported = false;
#else
    static constexpr bool kSupported = true;
#endif

    // `pct` is 0-100. `what` names the sender in the Release-build warning.
    SimLoss(double pct, const char* what);

    // True if this datagram should be dropped.
    bool drop() noexcept;

    // The percentage actually applied (0 in Release builds).
    double pct() const { return pct_; }

private:
    double pct_ = 0.0;
    std::uint32_t threshold_ = 0;  // Drop if a uniform value in [0, kScale) is below this.
    std::uint64_t state_;
};

}  // namespace lanrd::host
