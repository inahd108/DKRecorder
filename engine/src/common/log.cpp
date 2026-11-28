#include "common/log.h"

#include <spdlog/sinks/msvc_sink.h>
#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>

#include <windows.h>
#include <shlobj.h>

#include <vector>

namespace dk::log {

std::filesystem::path dataDirectory() {
    std::filesystem::path base;
    PWSTR localAppData = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &localAppData))) {
        base = localAppData;
        CoTaskMemFree(localAppData);
    } else {
        base = std::filesystem::temp_directory_path();
    }
    auto dir = base / L"DKRecorder";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir;
}

void init(const char* name, bool console) {
    std::vector<spdlog::sink_ptr> sinks;

    std::error_code ec;
    const auto logDir = dataDirectory() / L"logs";
    std::filesystem::create_directories(logDir, ec);
    const auto logFile = logDir / (std::string(name) + ".log");
    try {
        // spdlog takes narrow filenames (ANSI code page) unless built with SPDLOG_WCHAR_FILENAMES.
        // Fine for ASCII profile paths; revisit when the installer lands.
        sinks.push_back(std::make_shared<spdlog::sinks::rotating_file_sink_mt>(logFile.string(),
                                                                               5 * 1024 * 1024, 3));
    } catch (const spdlog::spdlog_ex&) {
        // Logging to a file is best-effort. The debugger sink still works.
    }

    sinks.push_back(std::make_shared<spdlog::sinks::msvc_sink_mt>());
    if (console) {
        sinks.push_back(std::make_shared<spdlog::sinks::stdout_color_sink_mt>());
    }

    auto logger = std::make_shared<spdlog::logger>(name, sinks.begin(), sinks.end());
    logger->set_pattern("%Y-%m-%d %H:%M:%S.%e [%^%l%$] [%t] %v");
#ifdef NDEBUG
    logger->set_level(spdlog::level::info);
#else
    logger->set_level(spdlog::level::debug);
#endif
    logger->flush_on(spdlog::level::warn);
    spdlog::set_default_logger(logger);
    spdlog::flush_every(std::chrono::seconds(2));
}

} // namespace dk::log
