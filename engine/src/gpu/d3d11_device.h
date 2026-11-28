#pragma once

#include <d3d11_1.h>
#include <wrl/client.h>

namespace dk::gpu {

struct D3D11Device {
    Microsoft::WRL::ComPtr<ID3D11Device1> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext1> context;
    D3D_FEATURE_LEVEL featureLevel{};
};

// Creates a D3D11.1 device on the adapter with `luid`. The device is multithread-protected because the
// capture callbacks, Media Foundation and the encoders will touch it from several threads.
// The debug layer is requested in debug builds and skipped silently if the Graphics Tools aren't installed.
HRESULT createD3D11Device(LUID luid, D3D11Device& out);

} // namespace dk::gpu
