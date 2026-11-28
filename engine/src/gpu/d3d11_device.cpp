#include "gpu/d3d11_device.h"

#include <spdlog/spdlog.h>

#include <d3d11_4.h> // ID3D11Multithread
#include <dxgi1_6.h>

#include <iterator>

using Microsoft::WRL::ComPtr;

namespace dk::gpu {

HRESULT createD3D11Device(LUID luid, D3D11Device& out) {
    ComPtr<IDXGIFactory4> factory;
    HRESULT hr = CreateDXGIFactory2(0, IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
        return hr;
    }
    ComPtr<IDXGIAdapter1> adapter;
    hr = factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter));
    if (FAILED(hr)) {
        spdlog::error("No adapter with the requested LUID (hr=0x{:08X})", static_cast<unsigned>(hr));
        return hr;
    }

    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    // VIDEO_SUPPORT: required by Media Foundation hardware encoders that share this device.
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
#ifndef NDEBUG
    flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    // With an explicit adapter the driver type must be UNKNOWN.
    hr = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, levels,
                           static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION, &device,
                           &out.featureLevel, &context);
    if (FAILED(hr) && (flags & D3D11_CREATE_DEVICE_VIDEO_SUPPORT)) {
        spdlog::warn("GPU has no D3D11 video support; hardware encoding through Media Foundation is unavailable");
        flags &= ~D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
        hr = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, levels,
                               static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION, &device,
                               &out.featureLevel, &context);
    }
    if (hr == DXGI_ERROR_SDK_COMPONENT_MISSING && (flags & D3D11_CREATE_DEVICE_DEBUG)) {
        spdlog::warn("D3D11 debug layer not installed; creating device without it");
        flags &= ~D3D11_CREATE_DEVICE_DEBUG;
        hr = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, levels,
                               static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION, &device,
                               &out.featureLevel, &context);
    }
    if (FAILED(hr)) {
        spdlog::error("D3D11CreateDevice failed (hr=0x{:08X})", static_cast<unsigned>(hr));
        return hr;
    }

    ComPtr<ID3D11Multithread> multithread;
    if (SUCCEEDED(context.As(&multithread))) {
        multithread->SetMultithreadProtected(TRUE);
    }

    hr = device.As(&out.device);
    if (SUCCEEDED(hr)) {
        hr = context.As(&out.context);
    }
    return hr;
}

} // namespace dk::gpu
