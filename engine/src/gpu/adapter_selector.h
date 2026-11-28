#pragma once

#include "gpu/adapter_policy.h"

#include <nlohmann/json_fwd.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <windows.h>

namespace dk::gpu {

struct OutputInfo {
    std::string deviceName; // e.g. \\.\DISPLAY1
    RECT desktopRect{};
    HMONITOR monitor = nullptr;
};

struct AdapterInfo {
    std::string name;
    LUID luid{};
    uint32_t vendorId = 0;
    uint32_t deviceId = 0;
    uint64_t dedicatedVideoMemory = 0;
    uint64_t sharedSystemMemory = 0;
    bool isSoftware = false;
    bool isIntegrated = false;
    std::optional<bool> uma;
    std::vector<OutputInfo> outputs; // monitors this adapter scans out to (empty for a MUX-less dGPU)

    AdapterTraits traits() const noexcept;
};

// Enumerates hardware adapters (software rasterizers are skipped). Creates a throwaway D3D12 device
// per adapter to read the UMA flag, which costs a few tens of milliseconds, so call it once and cache.
std::vector<AdapterInfo> enumerateAdapters();

// The adapter that scans out `monitor`, which is where the desktop for that screen is composited.
const AdapterInfo* findAdapterForMonitor(const std::vector<AdapterInfo>& adapters, HMONITOR monitor) noexcept;
const AdapterInfo* findAdapterByLuid(const std::vector<AdapterInfo>& adapters, LUID luid) noexcept;
const AdapterInfo* pick(const std::vector<AdapterInfo>& adapters, PlacementMode mode) noexcept;

// LUIDs cross the IPC boundary as "HIGHPART:LOWPART" hex strings.
std::string luidToString(LUID luid);
std::optional<LUID> luidFromString(std::string_view text) noexcept;
inline bool operator==(const LUID& a, const LUID& b) noexcept {
    return a.HighPart == b.HighPart && a.LowPart == b.LowPart;
}

void to_json(nlohmann::json& j, const AdapterInfo& adapter);

} // namespace dk::gpu
