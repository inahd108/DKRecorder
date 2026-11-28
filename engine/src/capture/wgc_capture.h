#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#include <d3d11_1.h>
#include <windows.h>
#include <wrl/client.h>

namespace dk::capture {

// Windows.Graphics.Capture source for one monitor or window. Frames arrive on a system thread pool
// thread (free-threaded frame pool).
//
// Zero-copy: the render thread reads the capture surface itself (a lease). A frame goes back to the pool
// only after the GPU has finished every read queued against it (an event query per lease), so WGC never
// overwrites a surface we're still converting. This saves a full-frame GPU copy per captured frame; on
// an integrated GPU that copy competes with the game for the 3D engine and memory bandwidth.
//
// No DLL injection, hooks or game memory access: a supported OS API, safe with anti-cheat.
class WgcCapture {
public:
    struct Impl;

    // The newest frame, borrowed for one render tick. Call finish() once the GPU commands that read it
    // are queued; a lease dropped without finish() returns the frame at once.
    class Lease {
    public:
        Lease() = default;
        Lease(Lease&& other) noexcept { *this = std::move(other); }
        Lease& operator=(Lease&& other) noexcept;
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
        ~Lease() { end(nullptr); }

        explicit operator bool() const noexcept { return texture_ != nullptr; }
        ID3D11Texture2D* texture() const noexcept { return texture_; }
        uint32_t width() const noexcept { return width_; }   // content size; the surface may be larger
        uint32_t height() const noexcept { return height_; }
        uint64_t frameId() const noexcept { return frameId_; }
        void finish(ID3D11DeviceContext* context) { end(context); }

    private:
        friend class WgcCapture;
        void end(ID3D11DeviceContext* context);
        std::shared_ptr<Impl> impl_;
        std::shared_ptr<void> held_; // Impl::Held
        ID3D11Texture2D* texture_ = nullptr;
        uint32_t width_ = 0;
        uint32_t height_ = 0;
        uint64_t frameId_ = 0;
    };
    struct Options {
        bool cursor = true;
        double maxFps = 60.0; // MinUpdateInterval (Windows 11 24H2+); 0 = uncapped
    };

    WgcCapture();
    ~WgcCapture();
    WgcCapture(const WgcCapture&) = delete;
    WgcCapture& operator=(const WgcCapture&) = delete;

    static bool isSupported();

    // `device` must be multithread-protected. Throws nothing; returns false and fills `error` on failure.
    bool startMonitor(ID3D11Device* device, HMONITOR monitor, const Options& options, std::string& error);
    bool startWindow(ID3D11Device* device, HWND window, const Options& options, std::string& error);
    void stop();
    // Shows or hides the mouse pointer in the running capture (no restart).
    void setCursor(bool show);

    // The newest frame (BGRA), or an empty lease before the first one.
    Lease lease();

    // The captured window was closed or the monitor went away.
    bool closed() const noexcept;
    HWND window() const noexcept { return window_; }
    uint64_t frameCount() const noexcept;

private:
    bool start(ID3D11Device* device, HMONITOR monitor, HWND window, const Options& options, std::string& error);

    // Shared with the frame callback through a weak_ptr, so a callback still running during stop()
    // keeps its state alive until it returns.
    std::shared_ptr<Impl> impl_;
    HWND window_ = nullptr;
};

} // namespace dk::capture
