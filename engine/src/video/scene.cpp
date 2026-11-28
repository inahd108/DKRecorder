#include "video/scene.h"

#include "common/strings.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace dk::video {

namespace {

uint32_t parseColor(const nlohmann::json& j, const char* key, uint32_t fallback) {
    auto it = j.find(key);
    if (it == j.end()) {
        return fallback;
    }
    if (it->is_number_unsigned()) {
        return it->get<uint32_t>();
    }
    if (it->is_string()) {
        // "#RRGGBB" or "#AARRGGBB"
        std::string s = it->get<std::string>();
        if (!s.empty() && s[0] == '#') {
            s.erase(0, 1);
        }
        try {
            uint32_t v = static_cast<uint32_t>(std::stoul(s, nullptr, 16));
            return s.size() <= 6 ? (0xFF000000u | v) : v;
        } catch (const std::exception&) {
        }
    }
    throw std::invalid_argument(std::string("\"") + key + "\" must be a colour like #RRGGBB");
}

float number(const nlohmann::json& j, const char* key, float fallback) {
    auto it = j.find(key);
    if (it == j.end()) {
        return fallback;
    }
    if (!it->is_number() || !std::isfinite(it->get<double>())) {
        throw std::invalid_argument(std::string("\"") + key + "\" must be a number");
    }
    return it->get<float>();
}

// "top-left", "top", "top-right", "left", "center", "right", "bottom-left", "bottom", "bottom-right"
void parseAnchor(const std::string& text, float& ax, float& ay) {
    ax = 0.0f;
    ay = 0.0f;
    if (text.empty() || text == "top-left") {
        return;
    }
    const bool top = text.rfind("top", 0) == 0;
    const bool bottom = text.rfind("bottom", 0) == 0;
    const bool left = text.ends_with("left");
    const bool right = text.ends_with("right");
    const bool center = text == "center" || text == "centre";
    if (!top && !bottom && !left && !right && !center) {
        throw std::invalid_argument("Unknown anchor \"" + text + "\"");
    }
    ax = left ? 0.0f : right ? 1.0f : 0.5f;
    ay = top ? 0.0f : bottom ? 1.0f : 0.5f;
}

} // namespace

bool Scene::isPassThrough() const {
    const SceneItem* only = nullptr;
    for (const auto& item : items) {
        if (!item.visible) {
            continue;
        }
        if (only) {
            return false;
        }
        only = &item;
    }
    return only && only->kind == SceneItem::Kind::Capture && only->fit && only->opacity >= 0.999f;
}

Scene Scene::captureOnly() {
    Scene scene;
    SceneItem capture;
    capture.id = "capture";
    capture.fit = true;
    scene.items.push_back(capture);
    return scene;
}

Scene parseScene(const nlohmann::json& params) {
    auto items = params.find("items");
    if (items == params.end() || !items->is_array()) {
        throw std::invalid_argument("\"items\" must be a list of layers");
    }
    if (items->size() > 64) {
        throw std::invalid_argument("A scene can hold up to 64 layers");
    }
    Scene scene;
    for (const auto& j : *items) {
        if (!j.is_object()) {
            throw std::invalid_argument("Each layer must be an object");
        }
        SceneItem item;
        item.id = j.value("id", std::string());
        const std::string kind = j.value("kind", std::string("capture"));
        if (kind == "capture") {
            item.kind = SceneItem::Kind::Capture;
        } else if (kind == "image") {
            item.kind = SceneItem::Kind::Image;
        } else if (kind == "text") {
            item.kind = SceneItem::Kind::Text;
        } else if (kind == "color") {
            item.kind = SceneItem::Kind::Color;
        } else if (kind == "camera") {
            item.kind = SceneItem::Kind::Camera;
        } else {
            throw std::invalid_argument("Unknown layer kind \"" + kind + "\"");
        }
        item.visible = j.value("visible", true);
        item.x = number(j, "x", 0);
        item.y = number(j, "y", 0);
        item.w = std::max(0.0f, number(j, "w", 0));
        item.h = std::max(0.0f, number(j, "h", 0));
        parseAnchor(j.value("anchor", std::string()), item.anchorX, item.anchorY);
        item.fit = j.value("fit", item.kind == SceneItem::Kind::Capture && !j.contains("w") && !j.contains("h"));
        item.opacity = std::clamp(number(j, "opacity", 1.0f), 0.0f, 1.0f);
        item.path = toWide(j.value("path", std::string()));
        item.text = toWide(j.value("text", std::string()));
        item.font = toWide(j.value("font", std::string("Segoe UI")));
        item.fontSize = std::clamp(number(j, "size", 64.0f), 6.0f, 400.0f);
        item.bold = j.value("bold", true);
        item.color = parseColor(j, "color", 0xFFFFFFFF);
        item.fill = parseColor(j, "fill", 0xFF101418);
        item.device = j.value("device", std::string());
        item.mirror = j.value("mirror", false);
        if (item.kind == SceneItem::Kind::Image && item.path.empty()) {
            throw std::invalid_argument("An image layer needs a \"path\"");
        }
        if (item.kind == SceneItem::Kind::Text && item.text.size() > 500) {
            throw std::invalid_argument("Text layers hold up to 500 characters");
        }
        scene.items.push_back(std::move(item));
    }
    return scene;
}

RectF layoutItem(const SceneItem& item, float natW, float natH, float cw, float ch) {
    using Kind = SceneItem::Kind;
    if (item.fit || (item.kind == Kind::Color && item.w <= 0 && item.h <= 0)) {
        if (item.kind == Kind::Color || natW <= 0 || natH <= 0) {
            return RectF{0, 0, cw, ch};
        }
        const float s = std::min(cw / natW, ch / natH);
        const float w = natW * s;
        const float h = natH * s;
        return RectF{(cw - w) / 2, (ch - h) / 2, (cw + w) / 2, (ch + h) / 2};
    }
    float w = item.w;
    float h = item.h;
    if (item.kind == Kind::Text) {
        w = natW;
        h = natH;
    } else if (item.kind == Kind::Color) {
        w = w > 0 ? w : cw;
        h = h > 0 ? h : ch;
    } else if (w <= 0 && h <= 0) {
        w = natW;
        h = natH;
    } else if (natW > 0 && natH > 0) {
        if (w <= 0) {
            w = h * natW / natH;
        } else if (h <= 0) {
            h = w * natH / natW;
        } else {
            const float s = std::min(w / natW, h / natH);
            w = natW * s;
            h = natH * s;
        }
    }
    auto origin = [](float anchor, float offset, float size, float canvas) {
        if (anchor <= 0.0f) {
            return offset;
        }
        if (anchor >= 1.0f) {
            return canvas - offset - size;
        }
        return (canvas - size) * anchor + offset;
    };
    const float x = origin(item.anchorX, item.x, w, cw);
    const float y = origin(item.anchorY, item.y, h, ch);
    return RectF{x, y, x + w, y + h};
}

} // namespace dk::video
