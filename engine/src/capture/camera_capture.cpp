#include "capture/camera_capture.h"

#include "common/strings.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <spdlog/spdlog.h>

namespace dk::capture {

using Microsoft::WRL::ComPtr;

namespace {

// Not in every SDK's mferror.h.
constexpr HRESULT kHwMftFailedStartStreaming = static_cast<HRESULT>(0xC00D3704);
constexpr HRESULT kDeviceInvalidated = static_cast<HRESULT>(0xC00DABE0);
constexpr HRESULT kDevicePreempted = static_cast<HRESULT>(0xC00DABE1);

std::string describe(HRESULT hr) {
    if (hr == E_ACCESSDENIED) {
        return "Windows blocks camera access for desktop apps. Turn it on in Settings > Privacy & security > Camera.";
    }
    if (hr == kHwMftFailedStartStreaming || hr == kDevicePreempted) {
        return "The camera is in use by another app.";
    }
    if (hr == kDeviceInvalidated || hr == MF_E_NO_CAPTURE_DEVICES_AVAILABLE || hr == MF_E_SHUTDOWN) {
        return "The camera was disconnected.";
    }
    return fmt::format("The camera didn't start (0x{:08X}).", static_cast<unsigned>(hr));
}

std::string stringAttr(IMFActivate* activate, const GUID& key) {
    WCHAR* value = nullptr;
    UINT32 length = 0;
    if (FAILED(activate->GetAllocatedString(key, &value, &length)) || !value) {
        return {};
    }
    std::string out = toUtf8(std::wstring_view(value, length));
    CoTaskMemFree(value);
    return out;
}

// All video capture devices, activated or not. Caller has called MFStartup.
std::vector<ComPtr<IMFActivate>> enumerate() {
    std::vector<ComPtr<IMFActivate>> out;
    ComPtr<IMFAttributes> attrs;
    if (FAILED(MFCreateAttributes(&attrs, 1)) ||
        FAILED(attrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID))) {
        return out;
    }
    IMFActivate** devices = nullptr;
    UINT32 count = 0;
    if (FAILED(MFEnumDeviceSources(attrs.Get(), &devices, &count))) {
        return out;
    }
    for (UINT32 i = 0; i < count; ++i) {
        out.emplace_back(devices[i]);
        devices[i]->Release(); // the ComPtr holds its own reference
    }
    CoTaskMemFree(devices);
    return out;
}

bool better(const CameraMode& a, const CameraMode& b, uint32_t maxW, uint32_t maxH) {
    const bool fitsA = a.width <= maxW && a.height <= maxH;
    const bool fitsB = b.width <= maxW && b.height <= maxH;
    if (fitsA != fitsB) {
        return fitsA;
    }
    const uint64_t pixelsA = static_cast<uint64_t>(a.width) * a.height;
    const uint64_t pixelsB = static_cast<uint64_t>(b.width) * b.height;
    if (!fitsA && pixelsA != pixelsB) {
        return pixelsA < pixelsB; // nothing fits: the least oversized
    }
    const bool smoothA = a.fps >= 29.5;
    const bool smoothB = b.fps >= 29.5;
    if (smoothA != smoothB) {
        return smoothA;
    }
    const bool fasterA = a.fps > b.fps + 0.5;
    const bool fasterB = b.fps > a.fps + 0.5;
    if (smoothA) {
        if (pixelsA != pixelsB) {
            return pixelsA > pixelsB;
        }
        if (fasterA || fasterB) {
            return fasterA;
        }
    } else {
        if (fasterA || fasterB) {
            return fasterA;
        }
        if (pixelsA != pixelsB) {
            return pixelsA > pixelsB;
        }
    }
    return !a.compressed && b.compressed;
}

struct ComScope {
    HRESULT hr;
    ComScope() : hr(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {}
    ~ComScope() {
        if (SUCCEEDED(hr)) {
            CoUninitialize();
        }
    }
};

} // namespace

std::vector<CameraDevice> listCameras() {
    std::vector<CameraDevice> out;
    ComScope com;
    if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET))) {
        return out;
    }
    for (const auto& device : enumerate()) {
        out.push_back({stringAttr(device.Get(), MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK),
                       stringAttr(device.Get(), MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME)});
    }
    MFShutdown();
    return out;
}

int pickCameraMode(const std::vector<CameraMode>& modes, uint32_t maxW, uint32_t maxH) {
    int best = -1;
    for (int i = 0; i < static_cast<int>(modes.size()); ++i) {
        if (modes[i].width == 0 || modes[i].height == 0) {
            continue;
        }
        if (best < 0 || better(modes[i], modes[best], maxW, maxH)) {
            best = i;
        }
    }
    return best;
}

CameraCapture::CameraCapture() = default;
CameraCapture::~CameraCapture() { stop(); }

bool CameraCapture::start(const std::string& deviceId, ID3D11Device* device, ErrorSink onError, std::string& error) {
    requested_ = deviceId;
    onError_ = std::move(onError);
    device_ = device;
    device->GetImmediateContext(&context_);
    if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET))) {
        error = "Media Foundation isn't available on this PC.";
        return false;
    }
    mfStarted_ = true;

    ComPtr<IMFActivate> activate;
    for (const auto& candidate : enumerate()) {
        const std::string id = stringAttr(candidate.Get(), MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK);
        if (deviceId.empty() || _stricmp(id.c_str(), deviceId.c_str()) == 0) {
            activate = candidate;
            deviceId_ = id;
            name_ = stringAttr(candidate.Get(), MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME);
            break;
        }
    }
    if (!activate) {
        error = deviceId.empty() ? "No camera found." : "That camera isn't connected.";
        stop();
        return false;
    }
    HRESULT hr = activate->ActivateObject(IID_PPV_ARGS(&source_));
    if (FAILED(hr)) {
        error = describe(hr);
        spdlog::warn("Camera '{}' didn't open: 0x{:08X}", name_, static_cast<unsigned>(hr));
        stop();
        return false;
    }

    // Decode (MJPEG) and convert to BGRA on the GPU, straight into D3D11 textures on our device.
    UINT token = 0;
    ComPtr<IMFAttributes> attrs;
    MFCreateAttributes(&attrs, 3);
    if (SUCCEEDED(MFCreateDXGIDeviceManager(&token, &manager_)) && SUCCEEDED(manager_->ResetDevice(device, token))) {
        attrs->SetUnknown(MF_SOURCE_READER_D3D_MANAGER, manager_.Get());
    } else {
        manager_.Reset();
    }
    attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    attrs->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);
    hr = MFCreateSourceReaderFromMediaSource(source_.Get(), attrs.Get(), &reader_);
    if (FAILED(hr)) {
        error = describe(hr);
        stop();
        return false;
    }
    reader_->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    reader_->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), TRUE);

    std::vector<CameraMode> modes;
    std::vector<ComPtr<IMFMediaType>> types;
    for (DWORD i = 0;; ++i) {
        ComPtr<IMFMediaType> type;
        if (FAILED(reader_->GetNativeMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), i, &type))) {
            break;
        }
        CameraMode mode;
        MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &mode.width, &mode.height);
        UINT32 num = 0;
        UINT32 den = 0;
        MFGetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, &num, &den);
        mode.fps = den ? static_cast<double>(num) / den : 0.0;
        GUID subtype{};
        type->GetGUID(MF_MT_SUBTYPE, &subtype);
        mode.compressed = subtype == MFVideoFormat_MJPG || subtype == MFVideoFormat_H264;
        modes.push_back(mode);
        types.push_back(type);
    }
    const int pick = pickCameraMode(modes, 1920, 1080);
    if (pick >= 0) {
        reader_->SetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), nullptr, types[pick].Get());
    }
    ComPtr<IMFMediaType> output;
    MFCreateMediaType(&output);
    output->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    output->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    if (pick >= 0) {
        MFSetAttributeSize(output.Get(), MF_MT_FRAME_SIZE, modes[pick].width, modes[pick].height);
    }
    hr = reader_->SetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), nullptr, output.Get());
    if (FAILED(hr)) {
        error = fmt::format("The camera's picture format can't be converted (0x{:08X}).", static_cast<unsigned>(hr));
        stop();
        return false;
    }
    ComPtr<IMFMediaType> current;
    if (SUCCEEDED(reader_->GetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), &current))) {
        MFGetAttributeSize(current.Get(), MF_MT_FRAME_SIZE, &outW_, &outH_);
        UINT32 stride = 0;
        stride_ = SUCCEEDED(current->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride)) ? static_cast<int32_t>(stride)
                                                                               : static_cast<int32_t>(outW_ * 4);
    }
    spdlog::info("Camera '{}' opened: {}x{} @ {:.0f} fps{}, {} of {} modes{}", name_, outW_, outH_,
                 pick >= 0 ? modes[pick].fps : 0.0, pick >= 0 && modes[pick].compressed ? " (MJPEG)" : "",
                 pick + 1, modes.size(), manager_ ? ", GPU decode" : "");

    stop_ = false;
    thread_ = std::thread([this] { run(); });
    // Wait for the first frame (or the first error): "in use by another app" only shows up here.
    std::unique_lock lock(startMutex_);
    startCv_.wait_for(lock, std::chrono::seconds(3), [this] { return firstResult_; });
    if (!startError_.empty()) {
        error = startError_;
        lock.unlock();
        stop();
        return false;
    }
    return true;
}

void CameraCapture::stop() {
    stop_ = true;
    if (source_) {
        source_->Shutdown(); // unblocks a pending ReadSample
    }
    if (thread_.joinable()) {
        thread_.join();
    }
    const bool wasOpen = reader_ != nullptr;
    reader_.Reset();
    source_.Reset();
    manager_.Reset();
    if (mfStarted_) {
        MFShutdown();
        mfStarted_ = false;
    }
    if (wasOpen) {
        spdlog::info("Camera '{}' closed", name_);
    }
}

ComPtr<ID3D11ShaderResourceView> CameraCapture::view(uint32_t& width, uint32_t& height, uint64_t& frameId) {
    std::lock_guard lock(frameMutex_);
    width = width_;
    height = height_;
    frameId = frameId_.load();
    return frameId ? view_ : nullptr;
}

void CameraCapture::fail(const std::string& error) {
    bool first = false;
    {
        std::lock_guard lock(startMutex_);
        if (!firstResult_) {
            firstResult_ = true;
            startError_ = error;
            first = true;
        }
    }
    startCv_.notify_all();
    spdlog::warn("Camera '{}': {}", name_, error);
    if (!first && onError_) {
        onError_(deviceId_, error);
    }
}

void CameraCapture::run() {
    SetThreadDescription(GetCurrentThread(), L"dk-camera");
    ComScope com;
    while (!stop_) {
        DWORD stream = 0;
        DWORD flags = 0;
        LONGLONG timestamp = 0;
        ComPtr<IMFSample> sample;
        const HRESULT hr = reader_->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0, &stream,
                                               &flags, &timestamp, &sample);
        if (stop_) {
            break;
        }
        if (FAILED(hr) || (flags & MF_SOURCE_READERF_ERROR)) {
            fail(describe(FAILED(hr) ? hr : E_FAIL));
            break;
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
            fail("The camera stopped sending pictures.");
            break;
        }
        if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
            ComPtr<IMFMediaType> current;
            if (SUCCEEDED(reader_->GetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), &current))) {
                MFGetAttributeSize(current.Get(), MF_MT_FRAME_SIZE, &outW_, &outH_);
            }
        }
        if (sample) {
            deliver(sample.Get());
        }
    }
}

bool CameraCapture::ensureTexture(uint32_t width, uint32_t height, DXGI_FORMAT format) {
    {
        std::lock_guard lock(frameMutex_);
        if (texture_ && width_ == width && height_ == height && format_ == format) {
            return true;
        }
    }
    // Created outside frameMutex_ (only this thread replaces the texture), swapped in under it.
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> view;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, &texture)) ||
        FAILED(device_->CreateShaderResourceView(texture.Get(), nullptr, &view))) {
        return false;
    }
    std::lock_guard lock(frameMutex_);
    texture_ = texture;
    view_ = view;
    width_ = width;
    height_ = height;
    format_ = format;
    return true;
}

void CameraCapture::deliver(IMFSample* sample) {
    ComPtr<IMFMediaBuffer> buffer;
    if (FAILED(sample->GetBufferByIndex(0, &buffer))) {
        return;
    }
    // Never hold frameMutex_ across a context call: the compositor holds the device lock while it asks for
    // this camera's view, so the two locks must not nest the other way round here.
    ComPtr<IMFDXGIBuffer> dxgi;
    if (SUCCEEDED(buffer.As(&dxgi))) {
        ComPtr<ID3D11Texture2D> src;
        UINT subresource = 0;
        if (FAILED(dxgi->GetResource(IID_PPV_ARGS(&src))) || FAILED(dxgi->GetSubresourceIndex(&subresource))) {
            return;
        }
        D3D11_TEXTURE2D_DESC desc{};
        src->GetDesc(&desc);
        if (!ensureTexture(desc.Width, desc.Height, desc.Format)) {
            return;
        }
        ComPtr<ID3D11Texture2D> dst;
        {
            std::lock_guard lock(frameMutex_);
            dst = texture_;
        }
        context_->CopySubresourceRegion(dst.Get(), 0, 0, 0, 0, src.Get(), subresource, nullptr);
    } else {
        // System memory (no GPU decode): BGRX rows, possibly bottom-up.
        const uint32_t w = outW_;
        const uint32_t h = outH_;
        if (w == 0 || h == 0 || !ensureTexture(w, h, DXGI_FORMAT_B8G8R8X8_UNORM)) {
            return;
        }
        BYTE* scan0 = nullptr;
        LONG pitch = 0;
        ComPtr<IMF2DBuffer> buffer2d;
        BYTE* locked = nullptr;
        DWORD length = 0;
        const bool is2d = SUCCEEDED(buffer.As(&buffer2d)) && SUCCEEDED(buffer2d->Lock2D(&scan0, &pitch));
        if (!is2d) {
            if (FAILED(buffer->Lock(&locked, nullptr, &length))) {
                return;
            }
            const int32_t stride = stride_ ? stride_ : static_cast<int32_t>(w * 4);
            if (length < static_cast<DWORD>(std::abs(stride)) * h) {
                buffer->Unlock();
                return;
            }
            pitch = stride;
            scan0 = stride < 0 ? locked + static_cast<size_t>(-stride) * (h - 1) : locked;
        }
        std::vector<uint8_t> rows(static_cast<size_t>(w) * h * 4);
        for (uint32_t y = 0; y < h; ++y) {
            std::memcpy(rows.data() + static_cast<size_t>(y) * w * 4, scan0 + static_cast<ptrdiff_t>(y) * pitch, w * 4);
        }
        if (is2d) {
            buffer2d->Unlock2D();
        } else {
            buffer->Unlock();
        }
        ComPtr<ID3D11Texture2D> dst;
        {
            std::lock_guard lock(frameMutex_);
            dst = texture_;
        }
        context_->UpdateSubresource(dst.Get(), 0, nullptr, rows.data(), w * 4, 0);
    }
    if (frameId_.fetch_add(1) == 0) {
        {
            std::lock_guard lock(startMutex_);
            firstResult_ = true;
        }
        startCv_.notify_all();
    }
}

} // namespace dk::capture
