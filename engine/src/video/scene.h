#pragma once

#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace dk::video {

// One layer of a scene, in canvas pixels (the output size, 1920x1080 by default).
struct SceneItem {
    enum class Kind { Capture, Image, Text, Color, Camera };

    std::string id;
    Kind kind = Kind::Capture;
    bool visible = true;
    // The layer's box. w/h 0 = natural size (capture/image pixels, text extent; a colour block fills the
    // canvas). Given one of w/h, the other follows the aspect ratio; given both, the content fits inside
    // the box, aspect kept. Text: w is the wrap width, h is ignored.
    float x = 0, y = 0, w = 0, h = 0;
    // Which canvas point x/y are measured from: 0 = left/top edge, 0.5 = centre, 1 = right/bottom edge
    // (x/y then count inwards from that edge). "bottom-right" with x=y=24 sits 24 px from that corner.
    float anchorX = 0, anchorY = 0;
    bool fit = false;                 // letterbox into the whole canvas, ignoring the box
    float opacity = 1.0f;

    std::wstring path;                 // image file (PNG, JPEG, BMP, GIF first frame...)
    std::wstring text;                 // text
    std::wstring font = L"Segoe UI";   // text
    float fontSize = 64.0f;            // text, in canvas pixels
    bool bold = true;                  // text
    uint32_t color = 0xFFFFFFFF;       // text colour, ARGB
    uint32_t fill = 0xFF101418;        // colour block, ARGB
    std::string device;                // camera: device id from camera.devices ("" = the first camera)
    bool mirror = false;               // camera: flip left-right
};

struct Scene {
    std::vector<SceneItem> items; // bottom to top

    // Just the capture, full canvas: nothing to composite (the fast path).
    bool isPassThrough() const;

    // The default before the UI sends one: the capture, letterboxed.
    static Scene captureOnly();
};

// Parses scene.set params ({items: [...]}). Throws std::invalid_argument with a readable message.
Scene parseScene(const nlohmann::json& params);

struct RectF {
    float left = 0, top = 0, right = 0, bottom = 0;
    float width() const { return right - left; }
    float height() const { return bottom - top; }
};

// Where a layer lands on the canvas, given its content's natural size (pixels; 0 when it has none).
RectF layoutItem(const SceneItem& item, float naturalW, float naturalH, float canvasW, float canvasH);

} // namespace dk::video
