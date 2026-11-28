#pragma once

#include "encode/video_encoder.h"

#include <cstdint>
#include <span>
#include <vector>

// Helpers for H.264/HEVC Annex B byte streams (NAL units separated by 00 00 01 / 00 00 00 01).
namespace dk::encode {

// NAL unit payloads (start codes stripped), in stream order.
std::vector<std::span<const uint8_t>> splitNalUnits(std::span<const uint8_t> annexB);

// NAL unit type: H.264 = byte0 & 0x1F, HEVC = (byte0 >> 1) & 0x3F.
int nalType(std::span<const uint8_t> nal, Codec codec) noexcept;

// Parameter sets from a keyframe (H.264: SPS, PPS; HEVC: VPS, SPS, PPS), re-emitted with 4-byte start codes.
// This is the extradata the MP4 muxer needs. Empty if the packet carries none.
std::vector<uint8_t> extractParameterSets(std::span<const uint8_t> annexB, Codec codec);

// True if the access unit holds a random access picture (H.264 IDR; HEVC IRAP: BLA, IDR or CRA).
// For encoders that don't flag keyframes reliably in their sample metadata.
bool isRandomAccess(std::span<const uint8_t> annexB, Codec codec);

} // namespace dk::encode
