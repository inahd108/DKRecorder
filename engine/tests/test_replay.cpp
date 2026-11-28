#include "output/replay_buffer.h"

#include <catch2/catch_test_macros.hpp>

#include <memory>

using namespace dk;

namespace {

constexpr int64_t kFrame = 1500; // 60 fps in 90 kHz
constexpr int kGop = 120;        // keyframe every 2 s

// Feeds `seconds` of 60 fps video (keyframe every 2 s, 10 kB frames) and AAC packets to the buffer.
void feed(output::ReplayBuffer& buffer, int seconds, size_t tracks, size_t frameBytes = 10'000) {
    const int frames = seconds * 60;
    int64_t audioPts = -1024;
    for (int i = 0; i < frames; ++i) {
        auto v = std::make_shared<encode::EncodedPacket>();
        v->pts = i * kFrame;
        v->keyframe = i % kGop == 0;
        v->data.resize(frameBytes);
        buffer.onVideo(v);
        const int64_t videoIn48k = (i + 1) * 800;
        while (audioPts + 1024 <= videoIn48k) {
            for (size_t t = 0; t < tracks; ++t) {
                auto a = std::make_shared<encode::AudioPacket>();
                a->pts = audioPts;
                a->duration = 1024;
                a->data.resize(400);
                buffer.onAudio(t, a);
            }
            audioPts += 1024;
        }
    }
}

} // namespace

TEST_CASE("replay buffer keeps its length plus one keyframe interval", "[replay]") {
    output::ReplayBuffer buffer(30, 2);
    feed(buffer, 70, 2);
    // 30 s requested + 3 s margin; never less than 30.
    CHECK(buffer.bufferedSeconds() == 30.0);
    const auto clip = buffer.snapshot(30);
    REQUIRE_FALSE(clip.video.empty());
    CHECK(clip.video.front()->keyframe);
    CHECK(clip.seconds >= 30.0);
    CHECK(clip.seconds < 32.1); // at most one keyframe interval longer than asked
}

TEST_CASE("replay clip starts on the keyframe at or before the cutoff", "[replay]") {
    output::ReplayBuffer buffer(60, 1);
    feed(buffer, 40, 1);
    // Last frame: 40 s - 1 frame. Ask for 10 s: cutoff ~29.98 s, keyframe at 28 s.
    const auto clip = buffer.snapshot(10);
    REQUIRE_FALSE(clip.video.empty());
    CHECK(clip.baseVideo == 28 * 90000);
    // Audio starts with the warm-up packets just before the first frame (48 kHz).
    REQUIRE(clip.audio.size() == 1);
    REQUIRE_FALSE(clip.audio[0].empty());
    const int64_t base48 = 28 * 48000;
    CHECK(clip.audio[0].front()->pts > base48 - 2048);
    CHECK(clip.audio[0].front()->pts <= base48 - 1024);
}

TEST_CASE("replay clip of a short buffer starts at its first keyframe", "[replay]") {
    output::ReplayBuffer buffer(120, 1);
    feed(buffer, 9, 1);
    const auto clip = buffer.snapshot(120);
    REQUIRE_FALSE(clip.video.empty());
    CHECK(clip.baseVideo == 0);
    CHECK(clip.seconds > 8.9);
}

TEST_CASE("replay buffer respects its memory cap", "[replay]") {
    output::ReplayBuffer buffer(120, 1, 5'000'000); // 5 MB at 600 kB/s: about 8 s fit
    feed(buffer, 60, 1);
    CHECK(buffer.bytes() <= 5'000'000);
    CHECK(buffer.bufferedSeconds() < 9.0);
    const auto clip = buffer.snapshot(120);
    REQUIRE_FALSE(clip.video.empty());
    CHECK(clip.video.front()->keyframe);
}

TEST_CASE("an empty replay buffer has nothing to save", "[replay]") {
    output::ReplayBuffer buffer(30, 1);
    CHECK(buffer.snapshot(30).video.empty());
    CHECK(buffer.bufferedSeconds() == 0.0);
}
