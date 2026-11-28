#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

// The audio timeline: every source's samples are placed at absolute frame positions (48 kHz frames since
// the audio engine started), derived from the QPC timestamps WASAPI attaches to each packet. The mixer
// reads the same positions from every source, so sources stay in sync with each other and with video,
// which is timed from the same QPC clock.
namespace dk::audio {

constexpr int kSampleRate = 48000;
constexpr int kChannels = 2;
constexpr int kTickFrames = kSampleRate / 100; // the mixer's 10 ms block

// Interleaved stereo float frames addressed by absolute timeline frame. Frames that were never written,
// or have been overwritten by newer data, read as silence. Not thread-safe.
class TimelineRing {
public:
    explicit TimelineRing(int capacityFrames = kSampleRate * 2)
        : capacity_(capacityFrames), data_(static_cast<size_t>(capacityFrames) * kChannels, 0.0f) {}

    // `samples` may be null for silence. Writing past the end zero-fills the gap; writing behind it overwrites.
    void write(int64_t frame, const float* samples, int frames) {
        if (frames <= 0) {
            return;
        }
        if (!started_ || frame > writeEnd_ + capacity_ || frame + frames < writeEnd_ - capacity_) {
            started_ = true;
            validStart_ = frame;
            writeEnd_ = frame;
        }
        if (frame > writeEnd_) {
            copyIn(writeEnd_, nullptr, static_cast<int>(frame - writeEnd_));
            writeEnd_ = frame;
        }
        // Anything older than the ring holds is gone.
        const int64_t oldest = std::max(validStart_, writeEnd_ - capacity_);
        int skip = 0;
        if (frame < oldest) {
            skip = static_cast<int>(std::min<int64_t>(oldest - frame, frames));
        }
        const int count = frames - skip;
        if (count > 0) {
            copyIn(frame + skip, samples ? samples + static_cast<size_t>(skip) * kChannels : nullptr, count);
        }
        writeEnd_ = std::max(writeEnd_, frame + frames);
        validStart_ = std::max(validStart_, writeEnd_ - capacity_);
    }

    void read(int64_t frame, float* out, int frames) const {
        std::fill(out, out + static_cast<size_t>(frames) * kChannels, 0.0f);
        if (!started_) {
            return;
        }
        const int64_t from = std::max(frame, validStart_);
        const int64_t to = std::min(frame + frames, writeEnd_);
        for (int64_t f = from; f < to;) {
            const int64_t index = mod(f);
            const int64_t run = std::min<int64_t>(to - f, capacity_ - index);
            std::memcpy(out + static_cast<size_t>(f - frame) * kChannels, data_.data() + index * kChannels,
                        static_cast<size_t>(run) * kChannels * sizeof(float));
            f += run;
        }
    }

    bool started() const noexcept { return started_; }
    int64_t writeEnd() const noexcept { return writeEnd_; }

private:
    int64_t mod(int64_t frame) const noexcept {
        const int64_t m = frame % capacity_;
        return m < 0 ? m + capacity_ : m;
    }

    void copyIn(int64_t frame, const float* samples, int frames) {
        for (int done = 0; done < frames;) {
            const int64_t index = mod(frame + done);
            const int run = static_cast<int>(std::min<int64_t>(frames - done, capacity_ - index));
            float* dst = data_.data() + index * kChannels;
            if (samples) {
                std::memcpy(dst, samples + static_cast<size_t>(done) * kChannels,
                            static_cast<size_t>(run) * kChannels * sizeof(float));
            } else {
                std::fill(dst, dst + static_cast<size_t>(run) * kChannels, 0.0f);
            }
            done += run;
        }
    }

    int64_t capacity_;
    std::vector<float> data_;
    bool started_ = false;
    int64_t validStart_ = 0;
    int64_t writeEnd_ = 0;
};

// Decides where each device packet goes on the timeline.
//
// Packets are laid end to end while the device's timestamps agree with the sample count. Audio devices
// run on their own crystal, which drifts from QPC by up to ~100 ppm (0.36 s per hour). When the timestamps
// drift more than 2 ms from the continuous position, one sample is duplicated or dropped per packet until
// they agree again: at most 0.2% speed change, which is inaudible. A gap of more than 50 ms (nothing
// playing, a device glitch) resyncs to the timestamp and leaves silence.
class PacketPlacer {
public:
    static constexpr int kToleranceFrames = kSampleRate / 500; // 2 ms
    static constexpr int kResyncFrames = kSampleRate / 20;     // 50 ms

    struct Placement {
        int64_t frame = 0; // where the packet's first written frame goes
        int adjust = 0;    // +1: repeat the last frame once; -1: drop the first frame
        bool resynced = false;
    };

    Placement place(int64_t stampFrame, int frames) {
        Placement p;
        const int64_t error = stampFrame - expected_;
        if (!started_ || error > kResyncFrames || error < -kResyncFrames) {
            started_ = true;
            expected_ = stampFrame;
            p.resynced = true;
        } else if (error > kToleranceFrames) {
            p.adjust = 1;
        } else if (error < -kToleranceFrames && frames > 1) {
            p.adjust = -1;
        }
        p.frame = expected_;
        expected_ += frames + p.adjust;
        return p;
    }

    void reset() noexcept { started_ = false; }

private:
    bool started_ = false;
    int64_t expected_ = 0;
};

} // namespace dk::audio
