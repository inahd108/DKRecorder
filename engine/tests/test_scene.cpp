#include "capture/camera_capture.h"
#include "video/scene.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <stdexcept>

using namespace dk::video;
using Catch::Approx;

TEST_CASE("the default scene is capture-only pass-through") {
    REQUIRE(Scene::captureOnly().isPassThrough());
}

TEST_CASE("a capture plus a visible overlay is composited; a hidden overlay is not") {
    auto scene = parseScene(nlohmann::json::parse(R"({"items":[
        {"id":"cap","kind":"capture"},
        {"id":"t","kind":"text","text":"LIVE","visible":false}
    ]})"));
    REQUIRE(scene.items.size() == 2);
    REQUIRE(scene.items[0].fit); // a capture without a box fills the canvas
    REQUIRE(scene.isPassThrough());
    scene.items[1].visible = true;
    REQUIRE_FALSE(scene.isPassThrough());
}

TEST_CASE("a boxed or translucent capture is not pass-through") {
    auto boxed = parseScene(nlohmann::json::parse(R"({"items":[{"kind":"capture","x":10,"y":10,"w":640}]})"));
    REQUIRE_FALSE(boxed.items[0].fit);
    REQUIRE_FALSE(boxed.isPassThrough());
    auto faded = parseScene(nlohmann::json::parse(R"({"items":[{"kind":"capture","opacity":0.5}]})"));
    REQUIRE_FALSE(faded.isPassThrough());
}

TEST_CASE("scene parsing rejects bad input with readable errors") {
    REQUIRE_THROWS_AS(parseScene(nlohmann::json::parse(R"({})")), std::invalid_argument);
    REQUIRE_THROWS_AS(parseScene(nlohmann::json::parse(R"({"items":[{"kind":"video"}]})")), std::invalid_argument);
    REQUIRE_THROWS_AS(parseScene(nlohmann::json::parse(R"({"items":[{"kind":"image"}]})")), std::invalid_argument);
    REQUIRE_THROWS_AS(parseScene(nlohmann::json::parse(R"({"items":[{"kind":"text","x":"left"}]})")),
                      std::invalid_argument);
    REQUIRE_THROWS_AS(parseScene(nlohmann::json::parse(R"({"items":[{"kind":"text","anchor":"middle"}]})")),
                      std::invalid_argument);
}

TEST_CASE("colours parse from #RRGGBB and #AARRGGBB") {
    auto scene = parseScene(nlohmann::json::parse(R"({"items":[
        {"kind":"color","fill":"#336699"},
        {"kind":"text","text":"a","color":"#80FFFFFF"}
    ]})"));
    REQUIRE(scene.items[0].fill == 0xFF336699u);
    REQUIRE(scene.items[1].color == 0x80FFFFFFu);
}

TEST_CASE("fit letterboxes into the canvas") {
    SceneItem item;
    item.fit = true;
    const auto r = layoutItem(item, 2560, 1080, 1920, 1080); // ultrawide into 16:9
    REQUIRE(r.width() == Approx(1920));
    REQUIRE(r.height() == Approx(810));
    REQUIRE(r.top == Approx(135));
}

TEST_CASE("a box keeps the content's aspect ratio") {
    SceneItem item;
    item.kind = SceneItem::Kind::Image;
    item.w = 400; // height follows
    auto r = layoutItem(item, 800, 600, 1920, 1080);
    REQUIRE(r.width() == Approx(400));
    REQUIRE(r.height() == Approx(300));
    item.h = 100; // both given: fit inside
    r = layoutItem(item, 800, 600, 1920, 1080);
    REQUIRE(r.width() == Approx(133.333f));
    REQUIRE(r.height() == Approx(100));
}

TEST_CASE("anchors measure from the chosen edge") {
    SceneItem item;
    item.kind = SceneItem::Kind::Image;
    item.x = 24;
    item.y = 24;
    item.anchorX = 1.0f; // bottom-right
    item.anchorY = 1.0f;
    auto r = layoutItem(item, 200, 100, 1920, 1080); // natural size
    REQUIRE(r.right == Approx(1896));
    REQUIRE(r.bottom == Approx(1056));
    item.anchorX = 0.5f; // bottom-centre
    item.x = 0;
    r = layoutItem(item, 200, 100, 1920, 1080);
    REQUIRE(r.left == Approx(860));
}

TEST_CASE("text uses its natural size; a colour block without a box fills the canvas") {
    SceneItem text;
    text.kind = SceneItem::Kind::Text;
    text.w = 300; // wrap width, not a scale
    auto r = layoutItem(text, 280, 90, 1920, 1080);
    REQUIRE(r.width() == Approx(280));
    REQUIRE(r.height() == Approx(90));
    SceneItem color;
    color.kind = SceneItem::Kind::Color;
    r = layoutItem(color, 0, 0, 1920, 1080);
    REQUIRE(r.width() == Approx(1920));
    REQUIRE(r.height() == Approx(1080));
}

TEST_CASE("camera layers parse their device and mirror flag, and aren't pass-through") {
    auto scene = parseScene(nlohmann::json::parse(R"({"items":[
        {"kind":"capture"},
        {"kind":"camera","device":"\\\\?\\usb#vid_0c45","mirror":true,"anchor":"bottom-right","x":32,"y":32,"w":480}
    ]})"));
    REQUIRE(scene.items[1].kind == SceneItem::Kind::Camera);
    REQUIRE(scene.items[1].device == "\\\\?\\usb#vid_0c45");
    REQUIRE(scene.items[1].mirror);
    REQUIRE_FALSE(scene.isPassThrough());
    const auto r = layoutItem(scene.items[1], 1280, 720, 1920, 1080);
    REQUIRE(r.width() == Approx(480));
    REQUIRE(r.height() == Approx(270));
    REQUIRE(r.right == Approx(1888));
    scene.items[1].visible = false; // a hidden webcam leaves the plain capture
    REQUIRE(scene.isPassThrough());
}

TEST_CASE("camera mode: the largest frame that fits at 30 fps or more") {
    using dk::capture::CameraMode;
    using dk::capture::pickCameraMode;
    const std::vector<CameraMode> typical = {
        {640, 480, 30, false},   {1280, 720, 10, false}, {1920, 1080, 5, false}, // YUY2: slow at high sizes
        {1280, 720, 30, true},   {1920, 1080, 30, true}, {3840, 2160, 30, true}, // MJPEG
    };
    REQUIRE(pickCameraMode(typical, 1920, 1080) == 4); // 1080p30 MJPEG, not 4K, not 1080p5
}

TEST_CASE("camera mode: same size prefers more fps, then uncompressed") {
    using dk::capture::CameraMode;
    using dk::capture::pickCameraMode;
    REQUIRE(pickCameraMode({{1280, 720, 30, true}, {1280, 720, 60, true}}, 1920, 1080) == 1);
    REQUIRE(pickCameraMode({{1280, 720, 30, true}, {1280, 720, 30, false}}, 1920, 1080) == 1);
}

TEST_CASE("camera mode: slow cameras get their fastest mode; oversized ones their smallest") {
    using dk::capture::CameraMode;
    using dk::capture::pickCameraMode;
    REQUIRE(pickCameraMode({{1920, 1080, 15, false}, {1280, 720, 24, false}}, 1920, 1080) == 1);
    REQUIRE(pickCameraMode({{3840, 2160, 30, true}, {2560, 1440, 30, true}}, 1920, 1080) == 1);
    REQUIRE(pickCameraMode({}, 1920, 1080) == -1);
}
