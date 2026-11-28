#include "encode/annexb.h"

#include <catch2/catch_test_macros.hpp>

#include <vector>

using namespace dk::encode;

namespace {
// H.264 keyframe access unit: AUD(9), SPS(7), PPS(8), IDR slice(5). Mixed 4- and 3-byte start codes.
const std::vector<uint8_t> kH264Keyframe = {
    0, 0, 0, 1, 0x09, 0xF0,                   // AUD
    0, 0, 0, 1, 0x67, 0x64, 0x00, 0x28, 0xAC, // SPS
    0, 0, 1, 0x68, 0xEE, 0x3C, 0x80,          // PPS (3-byte start code)
    0, 0, 0, 1, 0x65, 0x88, 0x84, 0x00,       // IDR slice
};
} // namespace

TEST_CASE("splits Annex B into NAL units with either start-code length", "[annexb]") {
    const auto nals = splitNalUnits(kH264Keyframe);
    REQUIRE(nals.size() == 4);
    CHECK(nalType(nals[0], Codec::H264) == 9);
    CHECK(nalType(nals[1], Codec::H264) == 7);
    CHECK(nalType(nals[2], Codec::H264) == 8);
    CHECK(nalType(nals[3], Codec::H264) == 5);
    CHECK(nals[1].size() == 5); // the next 4-byte start code's leading zero is not part of the SPS
}

TEST_CASE("extracts H.264 SPS and PPS as extradata", "[annexb]") {
    const auto ps = extractParameterSets(kH264Keyframe, Codec::H264);
    const std::vector<uint8_t> expected = {0, 0, 0, 1, 0x67, 0x64, 0x00, 0x28, 0xAC,
                                           0, 0, 0, 1, 0x68, 0xEE, 0x3C, 0x80};
    CHECK(ps == expected);
}

TEST_CASE("extracts HEVC VPS, SPS and PPS", "[annexb]") {
    // HEVC NAL header is 2 bytes: type in bits 1..6 of byte 0. VPS=32 (0x40), SPS=33 (0x42), PPS=34 (0x44),
    // IDR_W_RADL=19 (0x26).
    const std::vector<uint8_t> au = {0, 0, 0, 1, 0x40, 0x01, 0xAA, 0, 0, 0, 1, 0x42, 0x01, 0xBB,
                                     0, 0, 0, 1, 0x44, 0x01, 0xCC, 0, 0, 0, 1, 0x26, 0x01, 0xDD};
    const auto ps = extractParameterSets(au, Codec::HEVC);
    const std::vector<uint8_t> expected = {0, 0, 0, 1, 0x40, 0x01, 0xAA, 0, 0, 0, 1, 0x42, 0x01, 0xBB,
                                           0, 0, 0, 1, 0x44, 0x01, 0xCC};
    CHECK(ps == expected);
}

TEST_CASE("non-keyframes and garbage yield no parameter sets", "[annexb]") {
    const std::vector<uint8_t> pFrame = {0, 0, 0, 1, 0x41, 0x9A, 0x00};
    CHECK(extractParameterSets(pFrame, Codec::H264).empty());
    CHECK(splitNalUnits(std::vector<uint8_t>{1, 2, 3, 4}).empty());
    CHECK(splitNalUnits(std::vector<uint8_t>{}).empty());
}

TEST_CASE("detects random access pictures from the bitstream", "[annexb]") {
    CHECK(isRandomAccess(kH264Keyframe, Codec::H264));
    const std::vector<uint8_t> pFrame = {0, 0, 0, 1, 0x41, 0x9A, 0x00};
    CHECK_FALSE(isRandomAccess(pFrame, Codec::H264));
    // HEVC: IDR_W_RADL (19) and CRA (21) are random access; TRAIL_R (1, header 0x02) is not.
    CHECK(isRandomAccess(std::vector<uint8_t>{0, 0, 0, 1, 0x26, 0x01, 0xDD}, Codec::HEVC));
    CHECK(isRandomAccess(std::vector<uint8_t>{0, 0, 1, 0x2A, 0x01, 0xDD}, Codec::HEVC));
    CHECK_FALSE(isRandomAccess(std::vector<uint8_t>{0, 0, 0, 1, 0x02, 0x01, 0xDD}, Codec::HEVC));
}
