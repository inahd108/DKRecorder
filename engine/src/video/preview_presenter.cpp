#include "video/preview_presenter.h"

#include "common/clock.h"
#include "video/geometry.h"

#include <spdlog/spdlog.h>

#include <dcomp.h>

#include <algorithm>

using Microsoft::WRL::ComPtr;

namespace dk::video {

namespace {
constexpr uint32_t kMinDim = 16;
constexpr uint32_t kMaxDim = 8192;
uint32_t clampDim(uint32_t v) { return std::clamp(v, kMinDim, kMaxDim); }
unsigned hrU(HRESULT hr) { return static_cast<unsigned>(hr); }
} // namespace

PreviewPresenter::~PreviewPresenter() {
    swapChain_.Reset();
    if (surface_) {
        CloseHandle(surface_);
    }
}

HRESULT PreviewPresenter::create(ID3D11Device1* device, uint32_t width, uint32_t height, float dpiScale) {
    device_ = device;
    width_ = clampDim(width);
    height_ = clampDim(height);
    scale_ = dpiScale > 0.1f ? dpiScale : 1.0f;

    HRESULT hr = DCompositionCreateSurfaceHandle(COMPOSITIONOBJECT_ALL_ACCESS, nullptr, &surface_);
    if (FAILED(hr)) {
        spdlog::error("DCompositionCreateSurfaceHandle failed (hr=0x{:08X})", hrU(hr));
        return hr;
    }

    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactoryMedia> factory;
    hr = device_.As(&dxgiDevice);
    if (SUCCEEDED(hr)) {
        hr = dxgiDevice->GetAdapter(&adapter);
    }
    if (SUCCEEDED(hr)) {
        hr = adapter->GetParent(IID_PPV_ARGS(&factory));
    }
    if (FAILED(hr)) {
        return hr;
    }

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = width_;
    desc.Height = height_;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    hr = factory->CreateSwapChainForCompositionSurfaceHandle(device_.Get(), surface_, &desc, nullptr, &swapChain_);
    if (FAILED(hr)) {
        spdlog::error("CreateSwapChainForCompositionSurfaceHandle failed (hr=0x{:08X})", hrU(hr));
        return hr;
    }
    applyDpiTransform();
    windowStart_ = clock::nowTicks();
    spdlog::info("Preview created: {}x{} @ scale {:.2f}", width_, height_, scale_);
    return S_OK;
}

void PreviewPresenter::requestResize(uint32_t width, uint32_t height, float dpiScale) {
    std::lock_guard lock(pendingMutex_);
    pending_ = Pending{clampDim(width), clampDim(height), dpiScale > 0.1f ? dpiScale : 1.0f};
}

void PreviewPresenter::applyDpiTransform() {
    // The panel maps swapchain pixels to DIPs. The inverse scale makes the physical-pixel buffer fit exactly.
    ComPtr<IDXGISwapChain2> sc2;
    if (SUCCEEDED(swapChain_.As(&sc2))) {
        DXGI_MATRIX_3X2_F m{};
        m._11 = 1.0f / scale_;
        m._22 = 1.0f / scale_;
        sc2->SetMatrixTransform(&m);
    }
}

bool PreviewPresenter::applyResize() {
    std::optional<Pending> pending;
    {
        std::lock_guard lock(pendingMutex_);
        pending.swap(pending_);
    }
    if (!pending || (pending->width == width_ && pending->height == height_ && pending->scale == scale_)) {
        return true;
    }
    width_ = pending->width;
    height_ = pending->height;
    scale_ = pending->scale;
    ComPtr<ID3D11DeviceContext> ctx;
    device_->GetImmediateContext(&ctx);
    ctx->ClearState();
    ctx->Flush();
    const HRESULT hr = swapChain_->ResizeBuffers(0, width_, height_, DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(hr)) {
        spdlog::warn("Preview ResizeBuffers failed (hr=0x{:08X})", hrU(hr));
        return hr != DXGI_ERROR_DEVICE_REMOVED;
    }
    applyDpiTransform();
    return true;
}

bool PreviewPresenter::present(VideoProcessor& vp, ID3D11Texture2D* src, const RECT& srcRect) {
    if (!applyResize()) {
        return false;
    }
    ComPtr<ID3D11Texture2D> backBuffer;
    if (FAILED(swapChain_->GetBuffer(0, IID_PPV_ARGS(&backBuffer)))) {
        return true;
    }
    const RECT dst = src ? fitRect(rectWidth(srcRect), rectHeight(srcRect), width_, height_)
                         : RECT{0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_)};
    vp.blit(src, srcRect, backBuffer.Get(), dst);
    backBuffer.Reset();

    // Never wait on DWM: if the last preview frame hasn't been picked up yet, skip this one.
    const HRESULT hr = swapChain_->Present(0, DXGI_PRESENT_DO_NOT_WAIT);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
        return false;
    }
    if (SUCCEEDED(hr)) {
        ++framesInWindow_;
    }
    const int64_t now = clock::nowTicks();
    const double elapsed = clock::ticksToSeconds(now - windowStart_);
    if (elapsed >= 1.0) {
        fps_ = framesInWindow_ / elapsed;
        framesInWindow_ = 0;
        windowStart_ = now;
    }
    return true;
}

} // namespace dk::video
