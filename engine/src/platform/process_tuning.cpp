#include "platform/process_tuning.h"

#include <spdlog/spdlog.h>

#include <windows.h>

// Windows 11 flag. Defined here so the build doesn't need NTDDI_VERSION raised to Windows 11.
#ifndef PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION
#define PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION 0x4
#endif

namespace dk::platform {

namespace {
bool setThrottling(ULONG controlMask) {
    PROCESS_POWER_THROTTLING_STATE state{};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    // Bits set in ControlMask but clear in StateMask mean "never throttle this".
    state.ControlMask = controlMask;
    state.StateMask = 0;
    return SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state)) != FALSE;
}
} // namespace

void configureForBackgroundCapture() {
    // Windows 10 rejects the Windows 11 timer-resolution bit, so fall back to execution speed alone.
    if (setThrottling(PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION)) {
        spdlog::info("Power throttling (EcoQoS) and timer coalescing disabled for the engine process");
    } else if (setThrottling(PROCESS_POWER_THROTTLING_EXECUTION_SPEED)) {
        spdlog::info("Power throttling (EcoQoS) disabled for the engine process");
    } else {
        spdlog::warn("Could not opt out of power throttling (error {})", GetLastError());
    }
}

} // namespace dk::platform
