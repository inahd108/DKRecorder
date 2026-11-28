#pragma once

namespace dk::platform {

// Process-wide scheduling setup for a background recorder:
//  - opts out of EcoQoS / power throttling, so Windows doesn't park the engine on efficiency cores or
//    coalesce its timers while the game has focus;
//  - asks Windows to honor our timer resolution even when we have no visible window.
// GPU thread priority is deliberately left at default here. Raising it is an opt-in "elevated mode"
// because it trades game frame rate for recording smoothness.
void configureForBackgroundCapture();

} // namespace dk::platform
