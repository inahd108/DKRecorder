#include "gpu/adapter_selector.h"

#include "common/strings.h"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <charconv>
#include <cstdio>

using Microsoft::WRL::ComPtr;

namespace dk::gpu {

AdapterTraits AdapterInfo::traits() const noexcept {
    return AdapterTraits{vendorId, dedicatedVideoMemory, isSoftware, uma};
}

namespace {

std::optional<bool> queryUma(IDXGIAdapter1* adapter) {
    ComPtr<ID3D12Device> device;
    if (FAILED(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) {
        return std::nullopt;
    }
    D3D12_FEATURE_DATA_ARCHITECTURE arch{};
    arch.NodeIndex = 0;
    if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_ARCHITECTURE, &arch, sizeof(arch)))) {
        return std::nullopt;
    }
    return arch.UMA != FALSE;
}

std::vector<OutputInfo> enumerateOutputs(IDXGIAdapter1* adapter) {
    std::vector<OutputInfo> outputs;
    ComPtr<IDXGIOutput> output;
    for (UINT i = 0; adapter->EnumOutputs(i, &output) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_OUTPUT_DESC desc{};
        if (SUCCEEDED(output->GetDesc(&desc)) && desc.AttachedToDesktop) {
            outputs.push_back(OutputInfo{toUtf8(desc.DeviceName), desc.DesktopCoordinates, desc.Monitor});
        }
        output.Reset();
    }
    return outputs;
}

} // namespace

std::vector<AdapterInfo> enumerateAdapters() {
    std::vector<AdapterInfo> result;

    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)))) {
        spdlog::error("CreateDXGIFactory2 failed; no GPU adapters available");
        return result;
    }

    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adapter->GetDesc1(&desc))) {
            adapter.Reset();
            continue;
        }

        AdapterInfo info;
        info.name = toUtf8(desc.Description);
        info.luid = desc.AdapterLuid;
        info.vendorId = desc.VendorId;
        info.deviceId = desc.DeviceId;
        info.dedicatedVideoMemory = desc.DedicatedVideoMemory;
        info.sharedSystemMemory = desc.SharedSystemMemory;
        info.isSoftware = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;

        if (!info.isSoftware) {
            info.uma = queryUma(adapter.Get());
            info.isIntegrated = isLikelyIntegrated(info.traits());
            info.outputs = enumerateOutputs(adapter.Get());
            spdlog::info("GPU {}: {} [{}] VRAM {} MB, {}, {} output(s), LUID {}", i, info.name,
                         vendorName(info.vendorId), info.dedicatedVideoMemory >> 20,
                         info.isIntegrated ? "integrated" : "discrete", info.outputs.size(),
                         luidToString(info.luid));
            result.push_back(std::move(info));
        }
        adapter.Reset();
    }
    return result;
}

const AdapterInfo* findAdapterForMonitor(const std::vector<AdapterInfo>& adapters, HMONITOR monitor) noexcept {
    for (const auto& a : adapters) {
        for (const auto& o : a.outputs) {
            if (o.monitor == monitor) {
                return &a;
            }
        }
    }
    return nullptr;
}

const AdapterInfo* findAdapterByLuid(const std::vector<AdapterInfo>& adapters, LUID luid) noexcept {
    for (const auto& a : adapters) {
        if (a.luid == luid) {
            return &a;
        }
    }
    return nullptr;
}

const AdapterInfo* pick(const std::vector<AdapterInfo>& adapters, PlacementMode mode) noexcept {
    std::vector<AdapterTraits> traits;
    traits.reserve(adapters.size());
    for (const auto& a : adapters) {
        traits.push_back(a.traits());
    }
    const auto index = pickAdapter(traits, mode);
    return index ? &adapters[*index] : nullptr;
}

std::string luidToString(LUID luid) {
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%08lX:%08lX", static_cast<unsigned long>(luid.HighPart),
                  static_cast<unsigned long>(luid.LowPart));
    return buf;
}

std::optional<LUID> luidFromString(std::string_view text) noexcept {
    const auto colon = text.find(':');
    if (colon == std::string_view::npos) {
        return std::nullopt;
    }
    const auto high = text.substr(0, colon);
    const auto low = text.substr(colon + 1);
    uint32_t hi = 0;
    uint32_t lo = 0;
    auto r1 = std::from_chars(high.data(), high.data() + high.size(), hi, 16);
    auto r2 = std::from_chars(low.data(), low.data() + low.size(), lo, 16);
    if (r1.ec != std::errc{} || r2.ec != std::errc{} || r1.ptr != high.data() + high.size() ||
        r2.ptr != low.data() + low.size()) {
        return std::nullopt;
    }
    LUID luid{};
    luid.HighPart = static_cast<LONG>(hi);
    luid.LowPart = lo;
    return luid;
}

void to_json(nlohmann::json& j, const AdapterInfo& adapter) {
    auto outputs = nlohmann::json::array();
    for (const auto& o : adapter.outputs) {
        outputs.push_back({{"name", o.deviceName},
                           {"x", o.desktopRect.left},
                           {"y", o.desktopRect.top},
                           {"width", o.desktopRect.right - o.desktopRect.left},
                           {"height", o.desktopRect.bottom - o.desktopRect.top}});
    }
    j = nlohmann::json{{"luid", luidToString(adapter.luid)},
                       {"name", adapter.name},
                       {"vendor", vendorName(adapter.vendorId)},
                       {"vendorId", adapter.vendorId},
                       {"deviceId", adapter.deviceId},
                       {"dedicatedMB", adapter.dedicatedVideoMemory >> 20},
                       {"sharedMB", adapter.sharedSystemMemory >> 20},
                       {"integrated", adapter.isIntegrated},
                       {"outputs", std::move(outputs)}};
}

} // namespace dk::gpu
