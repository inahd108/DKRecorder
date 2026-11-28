#include "common/paths.h"
#include "encode/video_encoder.h"
#include "video/geometry.h"
#include "video/video_pipeline.h"

#include <catch2/catch_test_macros.hpp>

using dk::video::fitRect;

TEST_CASE("fitRect keeps a matching aspect ratio full-frame", "[video]") {
    constexpr RECT r = fitRect(1920, 1080, 1920, 1080);
    STATIC_REQUIRE(r.left == 0);
    STATIC_REQUIRE(r.top == 0);
    STATIC_REQUIRE(r.right == 1920);
    STATIC_REQUIRE(r.bottom == 1080);
    // Downscale 1440p -> 1080p: same aspect, full frame.
    STATIC_REQUIRE(fitRect(2560, 1440, 1920, 1080).right == 1920);
}

TEST_CASE("fitRect pillarboxes 4:3 and 5:4 sources into 16:9", "[video]") {
    const RECT r = fitRect(1280, 1024, 1920, 1080);
    CHECK(r.top == 0);
    CHECK(r.bottom == 1080);
    CHECK(r.right - r.left == 1350);
    CHECK(r.left == 284); // centered, even
    CHECK((r.left % 2) == 0);
}

TEST_CASE("fitRect letterboxes ultrawide sources", "[video]") {
    const RECT r = fitRect(3440, 1440, 1920, 1080);
    CHECK(r.left == 0);
    CHECK(r.right == 1920);
    CHECK(r.bottom - r.top == 802); // 1920 * 1440 / 3440 = 803.7 -> even 802
    CHECK((r.top % 2) == 0);
}

TEST_CASE("fitRect handles odd sizes and degenerate input", "[video]") {
    const RECT odd = fitRect(1001, 777, 1920, 1080);
    CHECK(((odd.right - odd.left) % 2) == 0);
    CHECK(((odd.bottom - odd.top) % 2) == 0);
    const RECT zero = fitRect(0, 0, 1280, 720);
    CHECK(zero.right == 1280);
    CHECK(zero.bottom == 720);
}

TEST_CASE("recording file names are sortable and Windows-safe", "[paths]") {
    std::tm t{};
    t.tm_year = 2026 - 1900;
    t.tm_mon = 10;
    t.tm_mday = 27;
    t.tm_hour = 9;
    t.tm_min = 5;
    t.tm_sec = 3;
    CHECK(dk::recordingFileName(t) == L"Recording 2026-11-27 09-05-03.mp4");
    CHECK(dk::recordingFileName(t, L"Clip") == L"Clip 2026-11-27 09-05-03.mp4");
}

TEST_CASE("protocol strings round-trip for codecs, qualities and capture modes", "[video]") {
    using namespace dk;
    for (auto c : {encode::Codec::H264, encode::Codec::HEVC}) {
        CHECK(encode::codecFromString(encode::toString(c)) == c);
    }
    for (auto q : {encode::Quality::Small, encode::Quality::Balanced, encode::Quality::High, encode::Quality::Max}) {
        CHECK(encode::qualityFromString(encode::toString(q)) == q);
    }
    for (auto m : {video::CaptureMode::Screen, video::CaptureMode::Window, video::CaptureMode::Region,
                   video::CaptureMode::Game}) {
        CHECK(video::captureModeFromString(video::toString(m)) == m);
    }
    CHECK_FALSE(encode::codecFromString("av1").has_value());
    CHECK_FALSE(video::captureModeFromString("webcam").has_value());
}
