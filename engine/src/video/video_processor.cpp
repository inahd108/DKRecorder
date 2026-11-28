#include "video/video_processor.h"

#include <spdlog/spdlog.h>

#include <dxgi1_6.h>

#include <algorithm>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace dk::video {

bool VideoProcessor::init(ID3D11Device* device, ID3D11DeviceContext* context) {
    device_ = device;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&videoDevice_))) ||
        FAILED(context->QueryInterface(IID_PPV_ARGS(&videoContext_)))) {
        spdlog::error("D3D11 video processing is not available on this device");
        return false;
    }
    videoContext_.As(&videoContext1_); // optional: precise DXGI color spaces

    // 16x16 black frame, used when there's no source yet.
    D3D11_TEXTURE2D_DESC td{};
    td.Width = 16;
    td.Height = 16;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    std::vector<uint32_t> pixels(16 * 16, 0xFF000000u);
    const D3D11_SUBRESOURCE_DATA init{pixels.data(), 16 * 4, 0};
    return SUCCEEDED(device->CreateTexture2D(&td, &init, &black_));
}

void VideoProcessor::reset() {
    inputViews_.clear();
    processor_.Reset();
    enumerator_.Reset();
    inW_ = inH_ = outW_ = outH_ = 0;
}

bool VideoProcessor::ensureProcessor(UINT inW, UINT inH, UINT outW, UINT outH) {
    if (processor_ && inW == inW_ && inH == inH_ && outW == outW_ && outH == outH_) {
        return true;
    }
    reset();
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd{};
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputFrameRate = {60, 1};
    cd.InputWidth = inW;
    cd.InputHeight = inH;
    cd.OutputFrameRate = {60, 1};
    cd.OutputWidth = outW;
    cd.OutputHeight = outH;
    cd.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;
    HRESULT hr = videoDevice_->CreateVideoProcessorEnumerator(&cd, &enumerator_);
    if (SUCCEEDED(hr)) {
        hr = videoDevice_->CreateVideoProcessor(enumerator_.Get(), 0, &processor_);
    }
    if (FAILED(hr)) {
        spdlog::error("CreateVideoProcessor {}x{} -> {}x{} failed (hr=0x{:08X})", inW, inH, outW, outH,
                      static_cast<unsigned>(hr));
        reset();
        return false;
    }
    inW_ = inW;
    inH_ = inH;
    outW_ = outW;
    outH_ = outH;

    auto* vc = videoContext_.Get();
    vc->VideoProcessorSetStreamFrameFormat(processor_.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    vc->VideoProcessorSetStreamAutoProcessingMode(processor_.Get(), 0, FALSE);
    D3D11_VIDEO_COLOR black{};
    black.RGBA = {0.0f, 0.0f, 0.0f, 1.0f};
    vc->VideoProcessorSetOutputBackgroundColor(processor_.Get(), FALSE, &black);
    return true;
}

ID3D11VideoProcessorInputView* VideoProcessor::inputView(ID3D11Texture2D* src) {
    ++useCounter_;
    for (auto& cached : inputViews_) {
        if (cached.texture == src) {
            cached.lastUse = useCounter_;
            return cached.view.Get();
        }
    }
    constexpr size_t kMaxViews = 4;
    if (inputViews_.size() >= kMaxViews) {
        inputViews_.erase(std::min_element(inputViews_.begin(), inputViews_.end(),
                                           [](const CachedView& a, const CachedView& b) { return a.lastUse < b.lastUse; }));
    }
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd{};
    ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    CachedView cached{src, nullptr, useCounter_};
    if (FAILED(videoDevice_->CreateVideoProcessorInputView(src, enumerator_.Get(), &ivd, &cached.view))) {
        return nullptr;
    }
    inputViews_.push_back(std::move(cached));
    return inputViews_.back().view.Get();
}

bool VideoProcessor::blit(ID3D11Texture2D* src, const RECT& srcRect, ID3D11Texture2D* dst, const RECT& dstRect) {
    RECT sourceRect = srcRect;
    if (!src) {
        src = black_.Get();
        sourceRect = RECT{0, 0, 16, 16};
    }
    D3D11_TEXTURE2D_DESC sd{};
    D3D11_TEXTURE2D_DESC dd{};
    src->GetDesc(&sd);
    dst->GetDesc(&dd);
    if (!ensureProcessor(sd.Width, sd.Height, dd.Width, dd.Height)) {
        return false;
    }

    ID3D11VideoProcessorInputView* input = inputView(src);
    if (!input) {
        return false;
    }

    // Output views are created per blit and released straight away, so they never pin swapchain
    // back buffers (which would make ResizeBuffers fail).
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd{};
    ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11VideoProcessorOutputView> outputView;
    HRESULT hr = videoDevice_->CreateVideoProcessorOutputView(dst, enumerator_.Get(), &ovd, &outputView);
    if (FAILED(hr)) {
        if (!loggedFailure_) {
            spdlog::error("CreateVideoProcessorOutputView failed (hr=0x{:08X})", static_cast<unsigned>(hr));
            loggedFailure_ = true;
        }
        return false;
    }

    auto* vc = videoContext_.Get();
    const bool yuvOut = dd.Format == DXGI_FORMAT_NV12 || dd.Format == DXGI_FORMAT_P010;
    if (videoContext1_) {
        videoContext1_->VideoProcessorSetStreamColorSpace1(processor_.Get(), 0, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
        videoContext1_->VideoProcessorSetOutputColorSpace1(
            processor_.Get(), yuvOut ? DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    } else {
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE in{};
        in.RGB_Range = 0; // full
        in.YCbCr_Matrix = 1; // BT.709
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE out = in;
        out.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235; // studio range video
        vc->VideoProcessorSetStreamColorSpace(processor_.Get(), 0, &in);
        vc->VideoProcessorSetOutputColorSpace(processor_.Get(), &out);
    }

    const RECT full{0, 0, static_cast<LONG>(dd.Width), static_cast<LONG>(dd.Height)};
    vc->VideoProcessorSetStreamSourceRect(processor_.Get(), 0, TRUE, &sourceRect);
    vc->VideoProcessorSetStreamDestRect(processor_.Get(), 0, TRUE, &dstRect);
    vc->VideoProcessorSetOutputTargetRect(processor_.Get(), TRUE, &full);

    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = input;
    hr = vc->VideoProcessorBlt(processor_.Get(), outputView.Get(), 0, 1, &stream);
    if (FAILED(hr)) {
        if (!loggedFailure_) {
            spdlog::error("VideoProcessorBlt failed (hr=0x{:08X})", static_cast<unsigned>(hr));
            loggedFailure_ = true;
        }
        return false;
    }
    return true;
}

} // namespace dk::video
