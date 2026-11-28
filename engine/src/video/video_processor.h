#pragma once

#include <cstdint>
#include <vector>

#include <d3d11_1.h>
#include <wrl/client.h>

namespace dk::video {

// Wraps ID3D11VideoProcessor: scale + color-convert a BGRA texture into a BGRA (preview) or NV12
// (encoder) texture in one pass. On Intel this runs on fixed-function video hardware; on NVIDIA and AMD
// it runs on the driver's optimized path. Either way the frame stays on the GPU.
// Not thread-safe: use one instance per thread and per output.
class VideoProcessor {
public:
    bool init(ID3D11Device* device, ID3D11DeviceContext* context);
    void reset();

    // Draws srcRect of `src` into dstRect of `dst`. The rest of dst becomes black.
    // `src` may be null, which draws a black frame.
    bool blit(ID3D11Texture2D* src, const RECT& srcRect, ID3D11Texture2D* dst, const RECT& dstRect);

private:
    bool ensureProcessor(UINT inW, UINT inH, UINT outW, UINT outH);

    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11VideoDevice> videoDevice_;
    Microsoft::WRL::ComPtr<ID3D11VideoContext> videoContext_;
    Microsoft::WRL::ComPtr<ID3D11VideoContext1> videoContext1_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> enumerator_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessor> processor_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> black_;
    UINT inW_ = 0, inH_ = 0, outW_ = 0, outH_ = 0;

    // Input views for the last few source surfaces (capture reads rotate through a small pool). Each view
    // holds a reference to its texture, so a cached pointer can't be reused by another texture.
    struct CachedView {
        ID3D11Texture2D* texture = nullptr;
        Microsoft::WRL::ComPtr<ID3D11VideoProcessorInputView> view;
        uint64_t lastUse = 0;
    };
    std::vector<CachedView> inputViews_;
    uint64_t useCounter_ = 0;
    ID3D11VideoProcessorInputView* inputView(ID3D11Texture2D* src);
    bool loggedFailure_ = false;
};

} // namespace dk::video
