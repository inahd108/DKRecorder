#include "encode/annexb.h"

namespace dk::encode {

std::vector<std::span<const uint8_t>> splitNalUnits(std::span<const uint8_t> data) {
    std::vector<std::span<const uint8_t>> nals;
    const size_t n = data.size();
    // Offset just past each 3-byte start code.
    std::vector<size_t> starts;
    for (size_t i = 0; i + 2 < n; ++i) {
        if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) {
            starts.push_back(i + 3);
            i += 2;
        }
    }
    for (size_t k = 0; k < starts.size(); ++k) {
        size_t end = k + 1 < starts.size() ? starts[k + 1] - 3 : n;
        // A 4-byte start code (00 00 00 01) leaves a trailing zero on the previous NAL; trim it.
        while (end > starts[k] && data[end - 1] == 0) {
            --end;
        }
        if (end > starts[k]) {
            nals.push_back(data.subspan(starts[k], end - starts[k]));
        }
    }
    return nals;
}

int nalType(std::span<const uint8_t> nal, Codec codec) noexcept {
    if (nal.empty()) {
        return -1;
    }
    return codec == Codec::HEVC ? (nal[0] >> 1) & 0x3F : nal[0] & 0x1F;
}

std::vector<uint8_t> extractParameterSets(std::span<const uint8_t> annexB, Codec codec) {
    std::vector<uint8_t> out;
    for (auto nal : splitNalUnits(annexB)) {
        const int type = nalType(nal, codec);
        const bool parameterSet = codec == Codec::HEVC ? (type >= 32 && type <= 34) : (type == 7 || type == 8);
        if (parameterSet) {
            out.insert(out.end(), {0, 0, 0, 1});
            out.insert(out.end(), nal.begin(), nal.end());
        }
    }
    return out;
}

bool isRandomAccess(std::span<const uint8_t> annexB, Codec codec) {
    for (auto nal : splitNalUnits(annexB)) {
        const int type = nalType(nal, codec);
        if (codec == Codec::HEVC ? (type >= 16 && type <= 21) : type == 5) {
            return true;
        }
    }
    return false;
}

} // namespace dk::encode
