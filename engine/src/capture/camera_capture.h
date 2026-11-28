#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <d3d11_1.h>
#include <guiddef.h>
#include <wrl/client.h>

struct IMFMediaSource;
struct IMFSourceReader;
struct IMFDXGIDeviceManager;
struct IMFSample;

namespace dk::capture {

struct CameraDevice {
    std::string id;   // the device's symbolic link: stable across reboots and USB ports
    std::string name; // "USB2.0 HD UVC WebCam"
};

// Video capture devices Media Foundation can open. Listing doesn't turn any camera on.
std::vector<CameraDevice> listCameras();

struct CameraMode {
    uint32_t width = 0;
    uint32_t height = 0;
    double fps = 0.0;
    bool compressed = false; // MJPEG/H.264 from the camera, decoded here
};

// The capture mode to ask for: the largest frame that fits maxW x maxH at 30 fps or more (the fastest one
// if none reaches 30), preferring more fps, then uncompressed. -1 if `modes` is empty.
int pickCameraMode(const std::vector<CameraMode>& modes, uint32_t maxW, uint32_t maxH);

// One webcam, read on its own thread with Media Foundation's source reader. The reader decodes MJPEG
// and converts to BGRA on the GPU (the engine's D3D11 device, through a DXGI device manager); each frame
// is copied into one texture the compositor samples. The camera is on (its light lit) only between
// start() and stop().
class CameraCapture {
public:
    using ErrorSink = std::function<void(const std::string& deviceId, const std::string& error)>;

    CameraCapture(); // defined with the Media Foundation types complete
    ~CameraCapture();
    CameraCapture(const CameraCapture&) = delete;
    CameraCapture& operator=(const CameraCapture&) = delete;

    // Opens the camera (empty id = the first one) and waits briefly for the first frame, so "blocked by
    // privacy settings" or "in use by another app" come back here. `onError` reports later failures
    // (unplugged) from the reading thread.
    bool start(const std::string& deviceId, ID3D11Device* device, ErrorSink onError, std::string& error);
    void stop(); // idempotent; the camera turns off

    // The latest frame (null until the first one). Any thread. A reference, so a resize on the camera
    // thread can't free a texture the caller is about to draw.
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view(uint32_t& width, uint32_t& height, uint64_t& frameId);

    const std::string& requestedId() const noexcept { return requested_; }
    const std::string& deviceId() const noexcept { return deviceId_; }
    const std::string& name() const noexcept { return name_; }

private:
    void run();
    void deliver(IMFSample* sample);
    bool ensureTexture(uint32_t width, uint32_t height, DXGI_FORMAT format);
    void fail(const std::string& error);

    std::string requested_;
    std::string deviceId_;
    std::string name_;
    ErrorSink onError_;
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Microsoft::WRL::ComPtr<IMFDXGIDeviceManager> manager_;
    Microsoft::WRL::ComPtr<IMFMediaSource> source_;
    Microsoft::WRL::ComPtr<IMFSourceReader> reader_;
    bool mfStarted_ = false;
    uint32_t outW_ = 0, outH_ = 0; // the reader's output size (system-memory path)
    int32_t stride_ = 0;           // its row stride in bytes; negative = bottom-up rows

    std::mutex frameMutex_; // guards the texture, view and size
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view_;
    uint32_t width_ = 0, height_ = 0;
    DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
    std::atomic<uint64_t> frameId_{0};

    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::mutex startMutex_;
    std::condition_variable startCv_;
    bool firstResult_ = false; // first frame or first error arrived
    std::string startError_;
};

} // namespace dk::capture
