#include "output/replay_buffer.h"

#include "encode/annexb.h"

#include <spdlog/spdlog.h>

#include <algorithm>

namespace dk::output {

namespace {
constexpr int64_t kAacFrame = 1024;
constexpr int64_t kMarginSeconds = 3; // more than one keyframe interval (2 s)
int64_t toAudioFrames(int64_t pts90k) { return pts90k * 48000 / 90000; }
} // namespace

ReplayBuffer::ReplayBuffer(int seconds, size_t audioTracks, size_t maxBytes)
    : seconds_(std::max(5, seconds)), maxBytes_(maxBytes), audio_(audioTracks) {}

void ReplayBuffer::onVideo(const VideoPacketPtr& packet) {
    std::lock_guard lock(mutex_);
    video_.push_back(packet);
    bytes_ += packet->data.size();
    trimLocked();
}

void ReplayBuffer::onAudio(size_t track, const AudioPacketPtr& packet) {
    std::lock_guard lock(mutex_);
    if (track >= audio_.size()) {
        return;
    }
    audio_[track].push_back(packet);
    bytes_ += packet->data.size();
}

void ReplayBuffer::trimLocked() {
    if (video_.empty()) {
        return;
    }
    const int64_t keepFrom = video_.back()->pts - (seconds_ + kMarginSeconds) * 90000;
    while (!video_.empty() && (video_.front()->pts < keepFrom || bytes_ > maxBytes_)) {
        bytes_ -= video_.front()->data.size();
        video_.pop_front();
    }
    // Audio follows the oldest video still held (plus the warm-up packets a clip needs).
    const int64_t audioFrom = video_.empty() ? INT64_MAX : toAudioFrames(video_.front()->pts) - 2 * kAacFrame;
    for (auto& track : audio_) {
        while (!track.empty() && track.front()->pts < audioFrom) {
            bytes_ -= track.front()->data.size();
            track.pop_front();
        }
    }
}

ReplayBuffer::Snapshot ReplayBuffer::snapshot(int seconds) const {
    Snapshot s;
    std::lock_guard lock(mutex_);
    if (video_.empty()) {
        return s;
    }
    const int64_t cutoff = video_.back()->pts - static_cast<int64_t>(seconds) * 90000;
    // The last keyframe at or before the cutoff, so the clip is at least as long as asked for (by up to
    // one keyframe interval). If the buffer is shorter than that, its first keyframe.
    size_t first = video_.size();
    for (size_t i = 0; i < video_.size(); ++i) {
        if (!video_[i]->keyframe) {
            continue;
        }
        if (video_[i]->pts <= cutoff || first == video_.size()) {
            first = i;
        }
        if (video_[i]->pts > cutoff) {
            break;
        }
    }
    if (first == video_.size()) {
        return s; // no keyframe yet
    }
    s.baseVideo = video_[first]->pts;
    s.video.assign(video_.begin() + static_cast<std::ptrdiff_t>(first), video_.end());
    const int64_t audioBase = toAudioFrames(s.baseVideo);
    s.audio.resize(audio_.size());
    for (size_t t = 0; t < audio_.size(); ++t) {
        for (const auto& p : audio_[t]) {
            if (p->pts > audioBase - 2 * kAacFrame) {
                s.audio[t].push_back(p);
            }
        }
    }
    s.seconds = static_cast<double>(video_.back()->pts - s.baseVideo) / 90000.0;
    return s;
}

double ReplayBuffer::bufferedSeconds() const {
    std::lock_guard lock(mutex_);
    if (video_.size() < 2) {
        return 0.0;
    }
    return std::min<double>(seconds_, static_cast<double>(video_.back()->pts - video_.front()->pts) / 90000.0);
}

size_t ReplayBuffer::bytes() const {
    std::lock_guard lock(mutex_);
    return bytes_;
}

bool writeClip(const std::filesystem::path& path, const ReplayBuffer::Snapshot& clip, const encode::EncoderConfig& config,
               const std::vector<uint8_t>& headers, const std::vector<AudioStreamInfo>& audio, std::string& error) {
    if (clip.video.empty()) {
        error = "The replay buffer is still empty.";
        return false;
    }
    auto parameterSets = headers.empty() ? encode::extractParameterSets(clip.video.front()->data, config.codec) : headers;
    Mp4Writer writer;
    if (!writer.open(path, config.codec, config.width, config.height, config.fps, parameterSets, audio, error,
                     Mp4Writer::Mode::Faststart)) {
        return false;
    }
    // Interleave by time so the muxer doesn't buffer one track while waiting for another.
    const int64_t audioBase = toAudioFrames(clip.baseVideo);
    std::vector<size_t> next(clip.audio.size(), 0);
    for (const auto& v : clip.video) {
        const int64_t until = toAudioFrames(v->pts);
        for (size_t t = 0; t < clip.audio.size(); ++t) {
            while (next[t] < clip.audio[t].size() && clip.audio[t][next[t]]->pts <= until) {
                writer.writeAudio(t, *clip.audio[t][next[t]++], audioBase);
            }
        }
        writer.write(*v, clip.baseVideo);
    }
    for (size_t t = 0; t < clip.audio.size(); ++t) {
        const int64_t end = toAudioFrames(clip.video.back()->pts) + 2 * kAacFrame;
        while (next[t] < clip.audio[t].size() && clip.audio[t][next[t]]->pts < end) {
            writer.writeAudio(t, *clip.audio[t][next[t]++], audioBase);
        }
    }
    if (!writer.close()) {
        error = "Could not finish the clip file.";
        return false;
    }
    return true;
}

} // namespace dk::output
