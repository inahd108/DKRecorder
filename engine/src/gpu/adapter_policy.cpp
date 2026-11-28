#include "gpu/adapter_policy.h"

#include <cstring>

namespace dk::gpu {

namespace {
constexpr uint64_t kIntegratedHeuristicLimit = 1ull << 30; // 1 GiB of dedicated VRAM
}

const char* vendorName(uint32_t vendorId) noexcept {
    switch (vendorId) {
    case vendor::Nvidia:
        return "NVIDIA";
    case vendor::Amd:
        return "AMD";
    case vendor::Intel:
        return "Intel";
    case vendor::Microsoft:
        return "Microsoft";
    default:
        return "Unknown";
    }
}

bool isLikelyIntegrated(const AdapterTraits& traits) noexcept {
    if (traits.isSoftware) {
        return false;
    }
    if (traits.uma.has_value()) {
        return *traits.uma;
    }
    // Without D3D12: integrated parts expose only a small carve-out as "dedicated" memory.
    const bool apuVendor = traits.vendorId == vendor::Intel || traits.vendorId == vendor::Amd;
    return apuVendor && traits.dedicatedVideoMemory < kIntegratedHeuristicLimit;
}

std::optional<size_t> pickAdapter(std::span<const AdapterTraits> adapters, PlacementMode mode) noexcept {
    std::optional<size_t> bestDiscrete;
    std::optional<size_t> bestIntegrated;

    for (size_t i = 0; i < adapters.size(); ++i) {
        const auto& a = adapters[i];
        if (a.isSoftware || a.vendorId == vendor::Microsoft) {
            continue;
        }
        if (isLikelyIntegrated(a)) {
            if (!bestIntegrated) {
                bestIntegrated = i;
            }
        } else if (!bestDiscrete ||
                   a.dedicatedVideoMemory > adapters[*bestDiscrete].dedicatedVideoMemory) {
            bestDiscrete = i;
        }
    }

    if (mode == PlacementMode::LowestImpact && bestIntegrated) {
        return bestIntegrated;
    }
    return bestDiscrete ? bestDiscrete : bestIntegrated;
}

const char* toString(PlacementMode mode) noexcept {
    return mode == PlacementMode::Quality ? "quality" : "lowestImpact";
}

std::optional<PlacementMode> placementModeFromString(const char* text) noexcept {
    if (!text) {
        return std::nullopt;
    }
    if (std::strcmp(text, "quality") == 0) {
        return PlacementMode::Quality;
    }
    if (std::strcmp(text, "lowestImpact") == 0) {
        return PlacementMode::LowestImpact;
    }
    return std::nullopt;
}

} // namespace dk::gpu
