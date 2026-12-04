#include "power.h"

#include <windows.h>

#include <gtest/gtest.h>

namespace {

TEST(Power, DisablesExecutionSpeedThrottlingForThisProcess) {
    ASSERT_TRUE(lanrd::host::disablePowerThrottling(::GetCurrentProcess()))
        << "SetProcessInformation failed: " << ::GetLastError();

    PROCESS_POWER_THROTTLING_STATE state{};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    if (!::GetProcessInformation(::GetCurrentProcess(), ProcessPowerThrottling, &state,
                                 sizeof(state))) {
        GTEST_SKIP() << "GetProcessInformation(ProcessPowerThrottling) unsupported: "
                     << ::GetLastError();
    }
    EXPECT_TRUE(state.ControlMask & PROCESS_POWER_THROTTLING_EXECUTION_SPEED);
    EXPECT_FALSE(state.StateMask & PROCESS_POWER_THROTTLING_EXECUTION_SPEED);
}

}  // namespace
