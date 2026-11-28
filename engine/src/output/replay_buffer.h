#pragma once

#include "output/encode_session.h"
#include "output/mp4_writer.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

namespace dk::output {

// The replay buffer: the last N seconds of the session's *encoded* packets, kept in RAM, so saving a clip
// is a copy, not a re-encode. Packets are shared with any recording, never duplicated.
//
// It holds a little more than N seconds (one keyframe interval), so a clip of the full length can always
// start on a keyframe. A memory cap protects small machines: past it, the oldest packets go first.
class ReplayBuffer final : public PacketSink {
public:
    ReplayBuffer(int seconds, size_t audioTracks, size_t maxBytes = size_t{768} << 20);

    void onVideo(const VideoPacketPtr& packet) override;
    void onAudio(size_t track, const AudioPacketPtr& packet) override;

    struct Snapshot {
        std::vector<VideoPacketPtr> video;              // starts on a keyframe
        std::vector<std::vector<AudioPacketPtr>> audio; // per track, from just before the first frame
        int64_t baseVideo = 0;                          // session pts of the first frame (90 kHz)
        double seconds = 0.0;
    };
    // The last `seconds` (or everything buffered, if less), starting on the keyframe at or just before.
    // Cheap: copies shared pointers, not packet data.
    Snapshot snapshot(int seconds) const;

    int seconds() const noexcept { return seconds_; }
    double bufferedSeconds() const;
    size_t bytes() const;

private:
    void trimLocked();

    const int seconds_;
    const size_t maxBytes_;
    mutable std::mutex mutex_;
    std::deque<VideoPacketPtr> video_;
    std::vector<std::deque<AudioPacketPtr>> audio_;
    size_t bytes_ = 0;
};

// Writes a snapshot as a regular MP4 (index at the front), timestamps starting at 0.
bool writeClip(const std::filesystem::path& path, const ReplayBuffer::Snapshot& clip, const encode::EncoderConfig& config,
               const std::vector<uint8_t>& headers, const std::vector<AudioStreamInfo>& audio, std::string& error);

} // namespace dk::output
