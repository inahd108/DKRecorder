#include "gpu/adapter_policy.h"
#include "gpu/adapter_selector.h"

#include <catch2/catch_test_macros.hpp>

#include <vector>

using namespace dk::gpu;

namespace {
constexpr uint64_t MB = 1ull << 20;
AdapterTraits intelUhd630() { return {vendor::Intel, 128 * MB, false, true}; }
AdapterTraits rtx2070() { return {vendor::Nvidia, 8192 * MB, false, false}; }
AdapterTraits warp() { return {vendor::Microsoft, 0, true, std::nullopt}; }
} // namespace

TEST_CASE("hybrid laptop: quality picks the dGPU, lowest impact picks the iGPU", "[gpu]") {
    // DXGI enumeration order on Optimus laptops usually lists the iGPU first.
    const std::vector<AdapterTraits> adapters{intelUhd630(), rtx2070(), warp()};
    CHECK(pickAdapter(adapters, PlacementMode::Quality) == 1u);
    CHECK(pickAdapter(adapters, PlacementMode::LowestImpact) == 0u);
}

TEST_CASE("desktop with only a dGPU uses it in both modes", "[gpu]") {
    const std::vector<AdapterTraits> adapters{rtx2070()};
    CHECK(pickAdapter(adapters, PlacementMode::Quality) == 0u);
    CHECK(pickAdapter(adapters, PlacementMode::LowestImpact) == 0u);
}

TEST_CASE("iGPU-only machine uses the iGPU in both modes", "[gpu]") {
    const std::vector<AdapterTraits> adapters{intelUhd630()};
    CHECK(pickAdapter(adapters, PlacementMode::Quality) == 0u);
    CHECK(pickAdapter(adapters, PlacementMode::LowestImpact) == 0u);
}

TEST_CASE("software adapters are never picked", "[gpu]") {
    const std::vector<AdapterTraits> adapters{warp()};
    CHECK_FALSE(pickAdapter(adapters, PlacementMode::Quality).has_value());
    CHECK_FALSE(pickAdapter(std::vector<AdapterTraits>{}, PlacementMode::Quality).has_value());
}

TEST_CASE("quality prefers the discrete GPU with the most VRAM", "[gpu]") {
    const std::vector<AdapterTraits> adapters{{vendor::Amd, 4096 * MB, false, false}, rtx2070()};
    CHECK(pickAdapter(adapters, PlacementMode::Quality) == 1u);
}

TEST_CASE("integrated detection uses UMA when known, else a VRAM heuristic", "[gpu]") {
    CHECK(isLikelyIntegrated({vendor::Intel, 128 * MB, false, true}));
    CHECK_FALSE(isLikelyIntegrated({vendor::Intel, 16384 * MB, false, false})); // Arc dGPU
    CHECK(isLikelyIntegrated({vendor::Amd, 512 * MB, false, std::nullopt}));     // APU, no D3D12
    CHECK_FALSE(isLikelyIntegrated({vendor::Nvidia, 512 * MB, false, std::nullopt}));
    CHECK_FALSE(isLikelyIntegrated(warp()));
}

TEST_CASE("placement mode round-trips through strings", "[gpu]") {
    CHECK(placementModeFromString(toString(PlacementMode::Quality)) == PlacementMode::Quality);
    CHECK(placementModeFromString(toString(PlacementMode::LowestImpact)) == PlacementMode::LowestImpact);
    CHECK_FALSE(placementModeFromString("turbo").has_value());
    CHECK_FALSE(placementModeFromString(nullptr).has_value());
}

TEST_CASE("LUIDs round-trip through their IPC string form", "[gpu]") {
    LUID luid{};
    luid.HighPart = 0x1;
    luid.LowPart = 0xDEADBEEF;
    const auto text = luidToString(luid);
    CHECK(text == "00000001:DEADBEEF");
    const auto parsed = luidFromString(text);
    REQUIRE(parsed.has_value());
    CHECK(parsed->HighPart == 1);
    CHECK(parsed->LowPart == 0xDEADBEEFu);

    CHECK_FALSE(luidFromString("nonsense").has_value());
    CHECK_FALSE(luidFromString("12:zz").has_value());
    CHECK_FALSE(luidFromString("12:34 ").has_value());
}
