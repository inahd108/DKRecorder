#include "capture/sources.h"

#include "common/strings.h"

#include <nlohmann/json.hpp>

#include <dwmapi.h>

#include <algorithm>
#include <regex>

namespace dk::capture {

namespace {

BOOL CALLBACK collectMonitor(HMONITOR monitor, HDC, LPRECT, LPARAM param) {
    auto* out = reinterpret_cast<std::vector<MonitorSource>*>(param);
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (GetMonitorInfoW(monitor, &info)) {
        MonitorSource m;
        m.id = toUtf8(info.szDevice);
        std::smatch number;
        m.name = std::regex_search(m.id, number, std::regex(R"((\d+)$)")) ? "Display " + number.str(1) : "Display";
        m.handle = monitor;
        m.bounds = info.rcMonitor;
        m.primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
        out->push_back(std::move(m));
    }
    return TRUE;
}

bool isCloaked(HWND hwnd) {
    DWORD cloaked = 0;
    return SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0;
}

struct WindowScan {
    const std::vector<DWORD>* exclude;
    std::vector<WindowSource> out;
};

BOOL CALLBACK collectWindow(HWND hwnd, LPARAM param) {
    auto* scan = reinterpret_cast<WindowScan*>(param);
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd) || GetWindow(hwnd, GW_OWNER) != nullptr || isCloaked(hwnd)) {
        return TRUE;
    }
    const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((exStyle & WS_EX_TOOLWINDOW) != 0) {
        return TRUE;
    }
    wchar_t title[256];
    const int titleLen = GetWindowTextW(hwnd, title, static_cast<int>(std::size(title)));
    if (titleLen <= 0) {
        return TRUE;
    }
    wchar_t cls[128];
    GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls)));
    const std::wstring_view className(cls);
    if (className == L"Progman" || className == L"WorkerW" || className == L"Shell_TrayWnd") {
        return TRUE;
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (std::find(scan->exclude->begin(), scan->exclude->end(), pid) != scan->exclude->end()) {
        return TRUE;
    }

    RECT bounds{};
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds, sizeof(bounds)))) {
        GetWindowRect(hwnd, &bounds);
    }
    if (bounds.right - bounds.left < 64 || bounds.bottom - bounds.top < 64) {
        return TRUE;
    }

    WindowSource w;
    w.hwnd = hwnd;
    w.title = toUtf8(std::wstring_view(title, static_cast<size_t>(titleLen)));
    w.pid = pid;
    w.process = processNameForPid(pid);
    w.bounds = bounds;
    scan->out.push_back(std::move(w));
    return TRUE;
}

} // namespace

std::vector<MonitorSource> enumerateMonitors() {
    std::vector<MonitorSource> monitors;
    EnumDisplayMonitors(nullptr, nullptr, collectMonitor, reinterpret_cast<LPARAM>(&monitors));
    std::sort(monitors.begin(), monitors.end(), [](const auto& a, const auto& b) {
        return a.primary != b.primary ? a.primary : a.id < b.id;
    });
    return monitors;
}

std::optional<MonitorSource> findMonitor(const std::string& id) {
    for (auto& m : enumerateMonitors()) {
        if (m.id == id) {
            return m;
        }
    }
    return std::nullopt;
}

std::optional<MonitorSource> primaryMonitor() {
    auto monitors = enumerateMonitors();
    if (monitors.empty()) {
        return std::nullopt;
    }
    return monitors.front(); // sorted primary first
}

std::vector<WindowSource> enumerateWindows(const std::vector<DWORD>& excludePids) {
    WindowScan scan{&excludePids, {}};
    EnumWindows(collectWindow, reinterpret_cast<LPARAM>(&scan));
    return std::move(scan.out);
}

std::string processNameForPid(DWORD pid) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) {
        return {};
    }
    wchar_t path[MAX_PATH];
    DWORD size = MAX_PATH;
    std::string name;
    if (QueryFullProcessImageNameW(process, 0, path, &size)) {
        const std::wstring_view full(path, size);
        const auto slash = full.find_last_of(L"\\/");
        name = toUtf8(slash == std::wstring_view::npos ? full : full.substr(slash + 1));
    }
    CloseHandle(process);
    return name;
}

void to_json(nlohmann::json& j, const MonitorSource& m) {
    j = nlohmann::json{{"id", m.id},
                       {"name", m.name},
                       {"primary", m.primary},
                       {"width", m.bounds.right - m.bounds.left},
                       {"height", m.bounds.bottom - m.bounds.top}};
}

void to_json(nlohmann::json& j, const WindowSource& w) {
    j = nlohmann::json{{"id", reinterpret_cast<uintptr_t>(w.hwnd)},
                       {"title", w.title},
                       {"process", w.process},
                       {"width", w.bounds.right - w.bounds.left},
                       {"height", w.bounds.bottom - w.bounds.top}};
}

} // namespace dk::capture
