#pragma once

#include <nlohmann/json_fwd.hpp>

#include <optional>
#include <string>
#include <vector>

#include <windows.h>

namespace dk::capture {

struct MonitorSource {
    std::string id;   // device name, e.g. \\.\DISPLAY1 (stable for the session)
    std::string name; // "Display 1"
    HMONITOR handle = nullptr;
    RECT bounds{};
    bool primary = false;
};

struct WindowSource {
    HWND hwnd = nullptr;
    std::string title;
    std::string process; // executable name, e.g. notepad.exe
    DWORD pid = 0;
    RECT bounds{};
};

std::vector<MonitorSource> enumerateMonitors();
std::optional<MonitorSource> findMonitor(const std::string& id);
std::optional<MonitorSource> primaryMonitor();

// Top-level windows worth capturing: visible, titled, not cloaked, not tool windows, not ours.
// Processes are opened with PROCESS_QUERY_LIMITED_INFORMATION only (anti-cheat friendly).
std::vector<WindowSource> enumerateWindows(const std::vector<DWORD>& excludePids);

std::string processNameForPid(DWORD pid);

void to_json(nlohmann::json& j, const MonitorSource& m);
void to_json(nlohmann::json& j, const WindowSource& w);

} // namespace dk::capture
