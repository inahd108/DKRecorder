#include "audio/timeline.h"
#include "encode/aac_encoder.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

using namespace dk::audio;

namespace {
std::vector<float> ramp(int frames, float start) {
    std::vector<float> v(static_cast<size_t>(frames) * kChannels);
    for (int i = 0; i < frames; ++i) {
        v[i * 2] = v[i * 2 + 1] = start + static_cast<float>(i);
    }
    return v;
}
} // namespace

TEST_CASE("timeline ring returns written frames and silence elsewhere", "[audio]") {
    TimelineRing ring(1000);
    const auto data = ramp(100, 1.0f);
    ring.write(500, data.data(), 100);

    std::vector<float> out(200 * kChannels);
    ring.read(450, out.data(), 200); // 50 before, 100 written, 50 after
    CHECK(out[0] == 0.0f);
    CHECK(out[49 * 2] == 0.0f);
    CHECK(out[50 * 2] == 1.0f);
    CHECK(out[149 * 2 + 1] == 100.0f);
    CHECK(out[150 * 2] == 0.0f);
}

TEST_CASE("timeline ring fills gaps with silence and wraps around", "[audio]") {
    TimelineRing ring(256);
    const auto a = ramp(100, 1.0f);
    ring.write(-50, a.data(), 100); // negative timeline positions are fine
    const auto b = ramp(100, 1000.0f);
    ring.write(120, b.data(), 100); // 70-frame gap, wraps the 256-frame ring

    std::vector<float> out(10 * kChannels);
    ring.read(60, out.data(), 10); // inside the gap
    for (float s : out) {
        CHECK(s == 0.0f);
    }
    ring.read(215, out.data(), 5);
    CHECK(out[0] == 1095.0f);
    CHECK(out[4 * 2] == 1099.0f);
    // The first block is older than the ring now holds (220 - 256 = -36): its start reads as silence.
    ring.read(-50, out.data(), 10);
    CHECK(out[0] == 0.0f);
}

TEST_CASE("timeline ring overwrite keeps the newest data", "[audio]") {
    TimelineRing ring(1000);
    const auto a = ramp(100, 1.0f);
    const auto b = ramp(10, 500.0f);
    ring.write(0, a.data(), 100);
    ring.write(20, b.data(), 10);
    std::vector<float> out(3 * kChannels);
    ring.read(19, out.data(), 3);
    CHECK(out[0] == 20.0f);
    CHECK(out[2] == 500.0f);
    CHECK(out[4] == 501.0f);
    CHECK(ring.writeEnd() == 100);
}

TEST_CASE("packet placer lays packets end to end despite timestamp jitter", "[audio]") {
    PacketPlacer placer;
    int64_t pos = 0;
    for (int i = 0; i < 100; ++i) {
        const int jitter = (i % 3) - 1; // +-1 frame of timestamp noise
        const auto p = placer.place(1000 + i * 480 + jitter, 480);
        if (i == 0) {
            CHECK(p.resynced);
            pos = p.frame;
        } else {
            CHECK_FALSE(p.resynced);
            CHECK(p.adjust == 0);
            CHECK(p.frame == pos);
        }
        pos += 480;
    }
}

TEST_CASE("packet placer absorbs clock drift one sample at a time", "[audio]") {
    // Device runs 200 ppm slow: each 480-frame packet really spans 480.096 frames of QPC time.
    PacketPlacer placer;
    double stamp = 0.0;
    int64_t written = 0;
    int adjustments = 0;
    for (int i = 0; i < 6000; ++i) { // 60 seconds
        const auto p = placer.place(static_cast<int64_t>(stamp), 480);
        written = p.frame + 480 + p.adjust;
        adjustments += p.adjust;
        CHECK_FALSE((i > 0 && p.resynced));
        stamp += 480.096;
    }
    // 60 s at 200 ppm = 576 frames of drift, absorbed by inserted samples; position error stays within 2 ms.
    CHECK(adjustments > 450);
    CHECK(std::llabs(written - static_cast<int64_t>(stamp)) <= PacketPlacer::kToleranceFrames + 2);
}

TEST_CASE("AAC encoder turns uneven blocks into continuous 1024-sample packets", "[audio]") {
    dk::encode::AacEncoder aac;
    std::string error;
    REQUIRE(aac.open(160'000, error));
    // AAC-LC, 48 kHz (index 3), stereo: AudioSpecificConfig starts 0x11 0x90 (FFmpeg may append the
    // backward-compatible "no SBR" sync extension).
    const auto asc = aac.extradata();
    REQUIRE(asc.size() >= 2);
    CHECK(asc[0] == 0x11);
    CHECK(asc[1] == 0x90);
    CHECK(aac.initialPadding() == 1024);

    std::vector<dk::encode::AudioPacket> packets;
    std::vector<float> block(480 * 2);
    int64_t pos = 960; // the recording's audio may start a little after video pts 0
    for (int b = 0; b < 100; ++b) { // 1 second in 10 ms blocks
        for (int i = 0; i < 480; ++i) {
            const float s = 0.25f * std::sin(2.0f * 3.14159265f * 440.0f * static_cast<float>(pos + i) / 48000.0f);
            block[i * 2] = block[i * 2 + 1] = s;
        }
        aac.encode(block.data(), 480, pos, packets);
        pos += 480;
    }
    aac.flush(packets);
    REQUIRE(packets.size() >= 47);
    CHECK(packets.front().pts == 960 - 1024); // pts includes the encoder delay
    for (size_t i = 1; i < packets.size(); ++i) {
        CHECK(packets[i].pts == packets[i - 1].pts + packets[i - 1].duration);
        CHECK_FALSE(packets[i].data.empty());
    }
}

TEST_CASE("packet placer resyncs across a gap", "[audio]") {
    PacketPlacer placer;
    placer.place(0, 480);
    placer.place(480, 480);
    const auto p = placer.place(480 * 2 + 48000, 480); // one second of nothing playing
    CHECK(p.resynced);
    CHECK(p.frame == 480 * 2 + 48000);
}
