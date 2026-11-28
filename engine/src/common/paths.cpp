#include "common/paths.h"

#include <windows.h>
#include <shlobj.h>

#include <cwchar>

namespace dk {

std::filesystem::path recordingsDirectory() {
    std::filesystem::path base;
    PWSTR videos = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Videos, KF_FLAG_CREATE, nullptr, &videos))) {
        base = videos;
        CoTaskMemFree(videos);
    } else {
        base = std::filesystem::temp_directory_path();
    }
    auto dir = base / L"DKRecorder";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir;
}

std::wstring recordingFileName(const std::tm& local, const wchar_t* prefix) {
    wchar_t buf[96];
    std::swprintf(buf, std::size(buf), L"%ls %04d-%02d-%02d %02d-%02d-%02d.mp4", prefix, local.tm_year + 1900,
                  local.tm_mon + 1, local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec);
    return buf;
}

std::filesystem::path uniquePath(const std::filesystem::path& dir, const std::wstring& name) {
    std::filesystem::path candidate = dir / name;
    std::error_code ec;
    if (!std::filesystem::exists(candidate, ec)) {
        return candidate;
    }
    const std::filesystem::path stem = std::filesystem::path(name).stem();
    const std::filesystem::path ext = std::filesystem::path(name).extension();
    for (int i = 2; i < 1000; ++i) {
        candidate = dir / (stem.wstring() + L" (" + std::to_wstring(i) + L")" + ext.wstring());
        if (!std::filesystem::exists(candidate, ec)) {
            return candidate;
        }
    }
    return candidate;
}

} // namespace dk
