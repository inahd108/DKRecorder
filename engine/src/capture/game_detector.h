#pragma once

#include <vector>

#include <windows.h>

namespace dk::capture {

// Phase 1 game heuristic: the foreground window when it covers its whole monitor (borderless or
// exclusive fullscreen) and isn't the shell or one of our own processes. Phase 3 refines this with
// graphics-API detection and per-game profiles. Uses no hooks and no process memory access.
HWND findFullscreenForegroundWindow(const std::vector<DWORD>& excludePids);

} // namespace dk::capture
