#include "capture/game_detector.h"

#include <dwmapi.h>

#include <algorithm>
#include <string_view>

namespace dk::capture {

HWND findFullscreenForegroundWindow(const std::vector<DWORD>& excludePids) {
    HWND hwnd = GetForegroundWindow();
    if (!hwnd || !IsWindowVisible(hwnd) || IsIconic(hwnd)) {
        return nullptr;
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == GetCurrentProcessId() || std::find(excludePids.begin(), excludePids.end(), pid) != excludePids.end()) {
        return nullptr;
    }

    wchar_t cls[128];
    GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls)));
    const std::wstring_view className(cls);
    if (className == L"Progman" || className == L"WorkerW" || className == L"Shell_TrayWnd" ||
        className == L"Windows.UI.Core.CoreWindow") {
        return nullptr;
    }

    HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONULL);
    MONITORINFO info{sizeof(info)};
    if (!monitor || !GetMonitorInfoW(monitor, &info)) {
        return nullptr;
    }
    RECT bounds{};
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds, sizeof(bounds)))) {
        GetWindowRect(hwnd, &bounds);
    }
    const RECT& m = info.rcMonitor;
    const bool coversMonitor =
        bounds.left <= m.left && bounds.top <= m.top && bounds.right >= m.right && bounds.bottom >= m.bottom;
    return coversMonitor ? hwnd : nullptr;
}

} // namespace dk::capture
