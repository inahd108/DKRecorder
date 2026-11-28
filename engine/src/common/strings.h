#pragma once

#include <string>
#include <string_view>

namespace dk {

// UTF-16 (Win32) <-> UTF-8 (JSON, logs) conversions. Invalid sequences are replaced, never thrown.
std::string toUtf8(std::wstring_view wide);
std::wstring toWide(std::string_view utf8);

} // namespace dk
