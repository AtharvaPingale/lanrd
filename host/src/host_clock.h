#pragma once

// The host clock (protocol/PROTOCOL.md: "QPC-based monotonic microseconds"). host_send_ts_us
// and PONG's host_ts_us both come from here, so the client's clock-offset estimate applies to
// video timestamps.

#include <cstdint>

namespace lanrd::host {

// Microseconds since an arbitrary start (QueryPerformanceCounter).
std::uint64_t hostClockUs() noexcept;

// Spins on QPC until `us` microseconds have passed (pacing, PLAN.md 6.1.5). Never sleeps.
void busyWaitUs(std::uint32_t us) noexcept;

}  // namespace lanrd::host
