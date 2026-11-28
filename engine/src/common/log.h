#pragma once

#include <spdlog/spdlog.h>

#include <filesystem>

namespace dk::log {

// Initializes the default spdlog logger. Logs go to %LOCALAPPDATA%\DKRecorder\logs\<name>.log
// (rotating), to the debugger output, and to stdout when `console` is true.
void init(const char* name, bool console);

// Directory holding DKRecorder's per-user data (%LOCALAPPDATA%\DKRecorder). Created on demand.
std::filesystem::path dataDirectory();

} // namespace dk::log
