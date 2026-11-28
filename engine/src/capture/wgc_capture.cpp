// clang-format off
#include <unknwn.h> // before C++/WinRT, enables classic COM interop
// clang-format on
#include "capture/wgc_capture.h"

#include <spdlog/spdlog.h>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Security.Authorization.AppCapabilityAccess.h>

#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

#include <algorithm>
#include <chrono>
#include <vector>

using Microsoft::WRL::ComPtr;
namespace wgc = winrt::Windows::Graphics::Capture;
namespace wd3d = winrt::Windows::Graphics::DirectX::Direct3D11;
namespace wfm = winrt::Windows::Foundation::Metadata;

namespace dk::capture {

namespace {

constexpr auto kPixelFormat = winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized;

// Borderless capture (no yellow frame) must be requested once. Unpackaged apps are granted it on Windows 11.
bool borderlessAllowed() {
    static const bool allowed = [] {
        try {
            if (!wfm::ApiInformation::IsTypePresent(L"Windows.Graphics.Capture.GraphicsCaptureAccess")) {
                return false;
            }
            const auto status =
                wgc::GraphicsCaptureAccess::RequestAccessAsync(wgc::GraphicsCaptureAccessKind::Borderless).get();
            return status == winrt::Windows::Security::Authorization::AppCapabilityAccess::AppCapabilityAccessStatus::Allowed;
        } catch (const winrt::hresult_error& e) {
            spdlog::warn("Borderless capture access request failed: {}", winrt::to_string(e.message()));
            return false;
        }
    }();
    return allowed;
}

} // namespace

// Pool surfaces: one held as the newest frame, one possibly still being read by the GPU, one for WGC to
// write the next frame into. If all are busy, WGC skips a frame rather than waiting.
constexpr int32_t kPoolBuffers = 3;

struct WgcCapture::Impl {
    // A captured frame we hold on to. Its surface returns to the pool when we close it.
    struct Held {
        wgc::Direct3D11CaptureFrame frame{nullptr};
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11Query> fence; // completes when the GPU has done every read queued so far
        uint32_t width = 0;
        uint32_t height = 0;
        uint64_t id = 0;
        int leases = 0;
    };

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    wd3d::IDirect3DDevice winrtDevice{nullptr};
    wgc::GraphicsCaptureItem item{nullptr};
    wgc::Direct3D11CaptureFramePool pool{nullptr};
    wgc::GraphicsCaptureSession session{nullptr};
    winrt::event_token frameToken{};
    winrt::event_token closedToken{};
    winrt::Windows::Graphics::SizeInt32 poolSize{};

    std::mutex mutex;
    std::shared_ptr<Held> latest;
    std::vector<std::shared_ptr<Held>> retired; // replaced by a newer frame, still leased or being read
    std::vector<ComPtr<ID3D11Query>> spareFences;
    uint64_t frameId = 0;

    std::atomic<bool> closed{false};
    std::atomic<uint64_t> frames{0};

    void onFrame(const wgc::Direct3D11CaptureFramePool& framePool);

    // mutex held.
    bool idleLocked(const Held& h) {
        return h.leases == 0 &&
               (!h.fence || context->GetData(h.fence.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK);
    }
    void closeLocked(Held& h) {
        if (h.fence) {
            spareFences.push_back(std::move(h.fence));
        }
        h.texture.Reset();
        if (h.frame) {
            h.frame.Close(); // the surface goes back to the pool
            h.frame = nullptr;
        }
    }
    void reapLocked() {
        std::erase_if(retired, [this](const std::shared_ptr<Held>& h) {
            if (!idleLocked(*h)) {
                return false;
            }
            closeLocked(*h);
            return true;
        });
    }
};

void WgcCapture::Impl::onFrame(const wgc::Direct3D11CaptureFramePool& framePool) {
    auto frame = framePool.TryGetNextFrame();
    if (!frame) {
        return;
    }
    const auto content = frame.ContentSize();
    auto access = frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
    auto held = std::make_shared<Held>();
    if (FAILED(access->GetInterface(IID_PPV_ARGS(&held->texture)))) {
        frame.Close();
        return;
    }
    D3D11_TEXTURE2D_DESC desc{};
    held->texture->GetDesc(&desc);
    held->width = std::min<UINT>(static_cast<UINT>(std::max(content.Width, 1)), desc.Width);
    held->height = std::min<UINT>(static_cast<UINT>(std::max(content.Height, 1)), desc.Height);
    held->frame = frame;

    {
        std::lock_guard lock(mutex);
        held->id = ++frameId;
        if (latest) {
            if (idleLocked(*latest)) {
                closeLocked(*latest);
            } else {
                retired.push_back(std::move(latest));
            }
        }
        latest = std::move(held);
        reapLocked();
    }
    frames.fetch_add(1);

    // Window resized: resize the pool so later frames aren't cropped. Frames we hold stay valid.
    if (content.Width != poolSize.Width || content.Height != poolSize.Height) {
        poolSize = content;
        framePool.Recreate(winrtDevice, kPixelFormat, kPoolBuffers, content);
    }
}

WgcCapture::Lease& WgcCapture::Lease::operator=(Lease&& other) noexcept {
    if (this != &other) {
        end(nullptr);
        impl_ = std::move(other.impl_);
        held_ = std::move(other.held_);
        texture_ = std::exchange(other.texture_, nullptr);
        width_ = other.width_;
        height_ = other.height_;
        frameId_ = other.frameId_;
    }
    return *this;
}

void WgcCapture::Lease::end(ID3D11DeviceContext* context) {
    if (!impl_ || !held_) {
        return;
    }
    auto* held = static_cast<Impl::Held*>(held_.get());
    {
        std::lock_guard lock(impl_->mutex);
        if (context) {
            // Mark the end of this tick's reads. A later fence covers earlier ones on the same context.
            ComPtr<ID3D11Query> fence;
            if (!impl_->spareFences.empty()) {
                fence = std::move(impl_->spareFences.back());
                impl_->spareFences.pop_back();
            } else {
                const D3D11_QUERY_DESC qd{D3D11_QUERY_EVENT, 0};
                impl_->device->CreateQuery(&qd, &fence);
            }
            if (fence) {
                context->End(fence.Get());
                if (held->fence) {
                    impl_->spareFences.push_back(std::move(held->fence));
                }
                held->fence = std::move(fence);
            }
        }
        --held->leases;
        impl_->reapLocked();
    }
    held_.reset();
    impl_.reset();
    texture_ = nullptr;
}

WgcCapture::WgcCapture() = default;

WgcCapture::~WgcCapture() { stop(); }

bool WgcCapture::isSupported() {
    try {
        return wgc::GraphicsCaptureSession::IsSupported();
    } catch (...) {
        return false;
    }
}

bool WgcCapture::startMonitor(ID3D11Device* device, HMONITOR monitor, const Options& options, std::string& error) {
    return start(device, monitor, nullptr, options, error);
}

bool WgcCapture::startWindow(ID3D11Device* device, HWND window, const Options& options, std::string& error) {
    return start(device, nullptr, window, options, error);
}

bool WgcCapture::start(ID3D11Device* device, HMONITOR monitor, HWND window, const Options& options,
                       std::string& error) {
    stop();
    window_ = window;
    auto impl = std::make_shared<Impl>();
    impl->device = device;
    device->GetImmediateContext(&impl->context);

    try {
        // WinRT view of our D3D11 device for the frame pool.
        ComPtr<IDXGIDevice> dxgiDevice;
        winrt::check_hresult(device->QueryInterface(IID_PPV_ARGS(&dxgiDevice)));
        winrt::com_ptr<::IInspectable> inspectable;
        winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgiDevice.Get(), inspectable.put()));
        impl->winrtDevice = inspectable.as<wd3d::IDirect3DDevice>();

        auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        const auto iid = winrt::guid_of<wgc::GraphicsCaptureItem>();
        if (monitor) {
            winrt::check_hresult(interop->CreateForMonitor(monitor, iid, winrt::put_abi(impl->item)));
        } else {
            winrt::check_hresult(interop->CreateForWindow(window, iid, winrt::put_abi(impl->item)));
        }

        impl->poolSize = impl->item.Size();
        impl->pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(impl->winrtDevice, kPixelFormat, kPoolBuffers,
                                                                         impl->poolSize);
        impl->session = impl->pool.CreateCaptureSession(impl->item);
        impl->session.IsCursorCaptureEnabled(options.cursor);

        if (borderlessAllowed()) {
            try {
                impl->session.IsBorderRequired(false);
            } catch (const winrt::hresult_error&) {
                // Older Windows 10: the yellow border stays. Capture still works.
            }
        }
        if (options.maxFps > 0 &&
            wfm::ApiInformation::IsPropertyPresent(L"Windows.Graphics.Capture.GraphicsCaptureSession",
                                                   L"MinUpdateInterval")) {
            // Don't let WGC deliver more frames than we output: less copying and less DWM work.
            const auto interval = std::chrono::duration_cast<winrt::Windows::Foundation::TimeSpan>(
                std::chrono::duration<double>(1.0 / options.maxFps));
            impl->session.MinUpdateInterval(interval);
        }

        std::weak_ptr<Impl> weak = impl;
        impl->frameToken = impl->pool.FrameArrived([weak](const wgc::Direct3D11CaptureFramePool& pool, auto&&) {
            if (auto self = weak.lock()) {
                self->onFrame(pool);
            }
        });
        impl->closedToken = impl->item.Closed([weak](auto&&, auto&&) {
            if (auto self = weak.lock()) {
                self->closed = true;
            }
        });

        impl->session.StartCapture();
    } catch (const winrt::hresult_error& e) {
        error = winrt::to_string(e.message());
        spdlog::error("Capture start failed: {} (0x{:08X})", error, static_cast<unsigned>(e.code()));
        return false;
    }

    impl_ = std::move(impl);
    spdlog::info("Capture started: {} {}x{}", monitor ? "monitor" : "window", impl_->poolSize.Width,
                 impl_->poolSize.Height);
    return true;
}

void WgcCapture::stop() {
    if (!impl_) {
        return;
    }
    try {
        impl_->pool.FrameArrived(impl_->frameToken);
        impl_->item.Closed(impl_->closedToken);
        impl_->session.Close();
        impl_->pool.Close();
    } catch (const winrt::hresult_error&) {
    }
    impl_.reset();
}

bool WgcCapture::closed() const noexcept { return !impl_ || impl_->closed.load(); }

void WgcCapture::setCursor(bool show) {
    if (!impl_ || !impl_->session) {
        return;
    }
    try {
        impl_->session.IsCursorCaptureEnabled(show);
    } catch (const winrt::hresult_error&) {
        // The session is closing (window gone): the next one takes the setting.
    }
}

uint64_t WgcCapture::frameCount() const noexcept { return impl_ ? impl_->frames.load() : 0; }

WgcCapture::Lease WgcCapture::lease() {
    Lease lease;
    if (!impl_) {
        return lease;
    }
    std::lock_guard lock(impl_->mutex);
    const auto& latest = impl_->latest;
    if (!latest || !latest->texture) {
        return lease;
    }
    ++latest->leases;
    lease.impl_ = impl_;
    lease.held_ = latest;
    lease.texture_ = latest->texture.Get();
    lease.width_ = latest->width;
    lease.height_ = latest->height;
    lease.frameId_ = latest->id;
    return lease;
}

} // namespace dk::capture
