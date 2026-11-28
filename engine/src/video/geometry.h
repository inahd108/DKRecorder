#pragma once

#include <cstdint>

#include <windows.h>

namespace dk::video {

// The largest rectangle with the source's aspect ratio that fits in dst, centered (letterbox or
// pillarbox). Edges are even, so NV12's 2x2 chroma blocks never straddle the image edge.
constexpr RECT fitRect(uint32_t srcW, uint32_t srcH, uint32_t dstW, uint32_t dstH) noexcept {
    if (srcW == 0 || srcH == 0 || dstW == 0 || dstH == 0) {
        return RECT{0, 0, static_cast<LONG>(dstW), static_cast<LONG>(dstH)};
    }
    const uint64_t widthAtFullHeight = static_cast<uint64_t>(dstH) * srcW / srcH;
    uint32_t w = 0;
    uint32_t h = 0;
    if (widthAtFullHeight <= dstW) {
        w = static_cast<uint32_t>(widthAtFullHeight);
        h = dstH;
    } else {
        w = dstW;
        h = static_cast<uint32_t>(static_cast<uint64_t>(dstW) * srcH / srcW);
    }
    w &= ~1u;
    h &= ~1u;
    const LONG x = static_cast<LONG>((dstW - w) / 2) & ~1L;
    const LONG y = static_cast<LONG>((dstH - h) / 2) & ~1L;
    return RECT{x, y, x + static_cast<LONG>(w), y + static_cast<LONG>(h)};
}

constexpr uint32_t rectWidth(const RECT& r) noexcept { return static_cast<uint32_t>(r.right - r.left); }
constexpr uint32_t rectHeight(const RECT& r) noexcept { return static_cast<uint32_t>(r.bottom - r.top); }

} // namespace dk::video
