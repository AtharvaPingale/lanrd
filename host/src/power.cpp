#include "power.h"

namespace lanrd::host {

bool disablePowerThrottling(HANDLE process) noexcept {
    PROCESS_POWER_THROTTLING_STATE state{};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    state.StateMask = 0;  // Controlled by us, and not throttled.
    return ::SetProcessInformation(process, ProcessPowerThrottling, &state, sizeof(state)) != FALSE;
}

}  // namespace lanrd::host
