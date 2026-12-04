#pragma once

#include <windows.h>

namespace lanrd::host {

// Opts `process` out of EcoQoS execution-speed throttling (PLAN.md 6.1.1):
// SetProcessInformation(ProcessPowerThrottling) with ControlMask = EXECUTION_SPEED and
// StateMask = 0. Returns false on failure; GetLastError() has the reason.
bool disablePowerThrottling(HANDLE process) noexcept;

}  // namespace lanrd::host
