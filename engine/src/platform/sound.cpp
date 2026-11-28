#include "platform/sound.h"

#include <windows.h>
#include <mmsystem.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <vector>

namespace dk::platform {

namespace {

constexpr int kRate = 48000;

struct Tone {
    double hz;
    double seconds;
};

// A mono 16-bit WAV held in memory for PlaySound(SND_MEMORY). Each tone has 6 ms fades, so no clicks.
std::vector<uint8_t> makeWav(std::initializer_list<Tone> tones, double amplitude) {
    std::vector<int16_t> samples;
    for (const Tone& t : tones) {
        const int n = static_cast<int>(t.seconds * kRate);
        const int fade = kRate * 6 / 1000;
        for (int i = 0; i < n; ++i) {
            double env = 1.0;
            if (i < fade) {
                env = static_cast<double>(i) / fade;
            } else if (i > n - fade) {
                env = static_cast<double>(n - i) / fade;
            }
            const double s = amplitude * env * std::sin(2.0 * 3.14159265358979 * t.hz * i / kRate);
            samples.push_back(static_cast<int16_t>(s * 32767.0));
        }
    }
    const uint32_t dataBytes = static_cast<uint32_t>(samples.size() * sizeof(int16_t));
    std::vector<uint8_t> wav(44 + dataBytes);
    auto put32 = [&](size_t at, uint32_t v) { std::memcpy(&wav[at], &v, 4); };
    auto put16 = [&](size_t at, uint16_t v) { std::memcpy(&wav[at], &v, 2); };
    std::memcpy(&wav[0], "RIFF", 4);
    put32(4, 36 + dataBytes);
    std::memcpy(&wav[8], "WAVEfmt ", 8);
    put32(16, 16);
    put16(20, 1); // PCM
    put16(22, 1); // mono
    put32(24, kRate);
    put32(28, kRate * 2);
    put16(32, 2);
    put16(34, 16);
    std::memcpy(&wav[36], "data", 4);
    put32(40, dataBytes);
    std::memcpy(&wav[44], samples.data(), dataBytes);
    return wav;
}

void play(const std::vector<uint8_t>& wav) {
    // The buffer is static, so it outlives asynchronous playback.
    PlaySoundW(reinterpret_cast<LPCWSTR>(wav.data()), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

} // namespace

void playClipSaved() {
    static const auto wav = makeWav({{740.0, 0.07}, {1110.0, 0.12}}, 0.22);
    play(wav);
}

void playClipFailed() {
    static const auto wav = makeWav({{330.0, 0.18}}, 0.22);
    play(wav);
}

} // namespace dk::platform
