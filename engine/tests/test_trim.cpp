#include "output/trim.h"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>

#include <windows.h>

using namespace dk::output;
namespace fs = std::filesystem;

namespace {

struct TempDir {
    fs::path path;
    TempDir() : path(fs::temp_directory_path() / ("dk-trim-test-" + std::to_string(GetCurrentProcessId()))) {
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void touch(const fs::path& p) { std::ofstream(p) << "x"; }

} // namespace

TEST_CASE("trimmed copies get a free name next to the original", "[trim]") {
    TempDir dir;
    const auto source = dir.path / L"Clip 2026-11-28 14.00.mp4";
    touch(source);
    const auto first = trimmedPath(source);
    REQUIRE(first.filename() == L"Clip 2026-11-28 14.00 (trimmed).mp4");
    touch(first);
    REQUIRE(trimmedPath(source).filename() == L"Clip 2026-11-28 14.00 (trimmed 2).mp4");
}

TEST_CASE("trimming rejects bad ranges and missing files without leaving anything behind", "[trim]") {
    TempDir dir;
    TrimResult result;
    std::string error;
    REQUIRE_FALSE(trimFile(dir.path / L"a.mp4", dir.path / L"b.mp4", 5.0, 2.0, result, error));
    REQUIRE_FALSE(error.empty());
    error.clear();
    REQUIRE_FALSE(trimFile(dir.path / L"missing.mp4", dir.path / L"out.mp4", 0.0, 2.0, result, error));
    REQUIRE_FALSE(error.empty());
    REQUIRE_FALSE(fs::exists(dir.path / L"out.mp4"));
    REQUIRE_FALSE(fs::exists(dir.path / L"out.mp4.part"));
}
