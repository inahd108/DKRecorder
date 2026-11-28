#pragma once

#include "video/video_processor.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>

#include <d3d11_1.h>
#include <dxgi1_3.h>
#include <windows.h>
#include <wrl/client.h>

namespace dk::video {

// Presents the pipeline's frames into a DirectComposition surface that the UI process shows in a
// SwapChainPanel (ISwapChainPanelNative2::SetSwapChainHandle). Frames go engine -> DWM directly, so the UI
// does no per-frame work. The presenter never blocks the pipeline: if DWM hasn't picked up the previous
// frame yet, that preview frame is skipped. Recording is unaffected.
class PreviewPresenter {
public:
    PreviewPresenter() = default;
    ~PreviewPresenter();
    PreviewPresenter(const PreviewPresenter&) = delete;
    PreviewPresenter& operator=(const PreviewPresenter&) = delete;

    HRESULT create(ID3D11Device1* device, uint32_t width, uint32_t height, float dpiScale);
    HANDLE surfaceHandle() const noexcept { return surface_; }

    void requestResize(uint32_t width, uint32_t height, float dpiScale);

    // Render thread only. Returns false if the device was lost.
    bool present(VideoProcessor& vp, ID3D11Texture2D* src, const RECT& srcRect);

    double fps() const noexcept { return fps_.load(); }

private:
    struct Pending {
        uint32_t width;
        uint32_t height;
        float scale;
    };
    bool applyResize();
    void applyDpiTransform();

    Microsoft::WRL::ComPtr<ID3D11Device1> device_;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> swapChain_;
    HANDLE surface_ = nullptr;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    float scale_ = 1.0f;

    std::mutex pendingMutex_;
    std::optional<Pending> pending_;

    std::atomic<double> fps_{0.0};
    int64_t windowStart_ = 0;
    int framesInWindow_ = 0;
};

} // namespace dk::video
