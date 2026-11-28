#pragma once

#include <ctime>
#include <filesystem>
#include <string>

namespace dk {

// %USERPROFILE%\Videos\DKRecorder (created on demand).
std::filesystem::path recordingsDirectory();

// "Recording 2026-11-27 10-31-05.mp4". Sortable, no characters Windows rejects.
std::wstring recordingFileName(const std::tm& local, const wchar_t* prefix = L"Recording");

// A path in `dir` for `name` that doesn't exist yet (adds " (2)", " (3)"... before the extension).
std::filesystem::path uniquePath(const std::filesystem::path& dir, const std::wstring& name);

} // namespace dk
