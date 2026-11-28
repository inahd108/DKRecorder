#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

// Pure GPU placement logic, kept free of DXGI so it can be unit-tested with synthetic adapter lists.
namespace dk::gpu {

namespace vendor {
constexpr uint32_t Nvidia = 0x10DE;
constexpr uint32_t Amd = 0x1002;
constexpr uint32_t Intel = 0x8086;
constexpr uint32_t Microsoft = 0x1414; // WARP / Basic Render Driver
} // namespace vendor

enum class PlacementMode {
    Quality,      // dedicated GPU, best encoder (NVENC / AMF)
    LowestImpact, // integrated GPU, so the game's GPU is never touched (QuickSync)
};

struct AdapterTraits {
    uint32_t vendorId = 0;
    uint64_t dedicatedVideoMemory = 0;
    bool isSoftware = false;
    std::optional<bool> uma; // D3D12 unified-memory flag when available, the reliable integrated signal
};

const char* vendorName(uint32_t vendorId) noexcept;

// True for integrated GPUs. Uses the D3D12 UMA flag when known, else a dedicated-memory heuristic.
bool isLikelyIntegrated(const AdapterTraits& traits) noexcept;

// Index of the adapter to run the capture/encode pipeline on, or nullopt if no hardware adapter exists.
std::optional<size_t> pickAdapter(std::span<const AdapterTraits> adapters, PlacementMode mode) noexcept;

const char* toString(PlacementMode mode) noexcept;
std::optional<PlacementMode> placementModeFromString(const char* text) noexcept;

} // namespace dk::gpu
