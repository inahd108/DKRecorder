#pragma once

#include "capture/camera_capture.h"
#include "video/scene.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <d3d11_1.h>
#include <wrl/client.h>

namespace dk::video {

// Draws a scene (capture + image/text/colour layers) into a BGRA canvas on the GPU: one textured quad
// per layer, premultiplied alpha. Image and text layers are decoded/rasterized once, when the scene is
// set, so a tick costs one draw per visible layer. A tick with nothing new (same capture frame, same
// scene) draws nothing and reuses the canvas.
//
// The scene with just the capture, full canvas, never comes here: the pipeline sends the capture
// straight to the scaler/encoder (pass-through), so plain recording costs nothing extra.
class Compositor {
public:
    struct LayerInfo {
        std::string id;
        uint32_t width = 0;  // natural size of the content, 0 when it has none (colour, capture)
        uint32_t height = 0;
        std::string error;   // set when the layer couldn't be loaded; it's skipped
    };

    // Render thread (or before it starts).
    bool init(ID3D11Device* device, ID3D11DeviceContext* context, uint32_t width, uint32_t height, std::string& error);

    // Any thread. Loads images, rasterizes text and opens cameras off the render thread, then swaps the
    // scene in. A camera is only on while a visible layer shows it; cameras left out are turned off here.
    std::vector<LayerInfo> setScene(const Scene& scene);

    // Where camera failures after start (unplugged, taken by another app) are reported. Before setScene.
    void setCameraErrorSink(capture::CameraCapture::ErrorSink sink) { cameraErrors_ = std::move(sink); }

    // True while the current scene is just the capture (or no scene was set): skip render().
    bool passThrough() const noexcept { return passThrough_.load(); }
    size_t layerCount() const noexcept { return layerCount_.load(); }

    // Render thread. Draws the scene into the canvas and returns it (owned by the compositor, valid until
    // the next render). `capture` may be null (nothing captured): capture layers are then skipped.
    // `readCapture` says whether the capture surface was read by GPU work queued here.
    ID3D11Texture2D* render(ID3D11Texture2D* capture, const RECT& srcRect, uint64_t captureFrameId, bool& readCapture);

    uint32_t width() const noexcept { return width_; }
    uint32_t height() const noexcept { return height_; }

    // [{id, width, height, error?}] for scene.set replies and the scene.loaded event.
    static nlohmann::json toJson(const std::vector<LayerInfo>& layers);

private:
    struct Layer {
        SceneItem item;
        std::string key; // content identity (file + timestamp, text + style), for reuse across scene updates
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
        std::shared_ptr<capture::CameraCapture> camera; // camera layers (shared by layers of one device)
        uint32_t width = 0, height = 0;
        bool ready = false;
    };
    struct Prepared {
        std::vector<Layer> layers;
        uint64_t version = 0;
        bool usesCapture = false;
    };
    uint64_t cameraStamp(const Prepared& scene) const; // changes whenever a shown camera has a new frame

    void draw(const RectF& dst, const float uv[4], const float color[4], ID3D11PixelShader* ps,
              ID3D11ShaderResourceView* view);
    ID3D11ShaderResourceView* captureView(ID3D11Texture2D* capture, uint32_t& texW, uint32_t& texH);

    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> canvas_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> canvasTarget_;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> psTexture_; // premultiplied texture * opacity
    Microsoft::WRL::ComPtr<ID3D11PixelShader> psOpaque_;  // capture: alpha ignored (windows can carry junk alpha)
    Microsoft::WRL::ComPtr<ID3D11PixelShader> psColor_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> constants_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_;
    Microsoft::WRL::ComPtr<ID3D11BlendState> blend_;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> rasterizer_;
    uint32_t width_ = 0, height_ = 0;

    std::mutex sceneMutex_;   // guards prepared_
    std::mutex prepareMutex_; // one setScene at a time
    std::shared_ptr<const Prepared> prepared_;
    uint64_t nextVersion_ = 1;
    std::atomic<bool> passThrough_{true};
    std::atomic<size_t> layerCount_{0};
    capture::CameraCapture::ErrorSink cameraErrors_;

    // Render-thread state.
    struct CaptureView {
        ID3D11Texture2D* texture = nullptr;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view; // holds a reference to the texture
        uint32_t width = 0, height = 0;
        uint64_t lastUse = 0;
    };
    std::vector<CaptureView> captureViews_;
    uint64_t useCounter_ = 0;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> captureCopy_; // for capture surfaces that can't be sampled directly
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> captureCopyView_;
    uint64_t renderedVersion_ = 0;
    uint64_t renderedFrame_ = 0;
    RECT renderedSrc_{};
    bool renderedHadCapture_ = false;
    uint64_t renderedCameraStamp_ = 0;
    bool loggedCopyFallback_ = false;
};

} // namespace dk::video
