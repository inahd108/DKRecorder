#pragma once

#include "output/encode_session.h"
#include "output/mp4_writer.h"

#include <atomic>
#include <deque>
#include <filesystem>
#include <functional>
#include <limits>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace dk::output {

// A recording to disk, fed by an encode session that may have started long before (the replay buffer).
//
// The file opens on the first keyframe at or after the start time (the session forces one there), and all
// timestamps are shifted so the file starts at 0. Audio keeps the AAC packets around the start that the
// decoder needs to warm up, and the MP4's edit list hides them. While recording, the file is a
// fragmented, crash-safe `.part.mp4`; it becomes a regular MP4 after stop (remux, see video_pipeline).
class FileRecording final : public PacketSink {
public:
    struct Result {
        bool ok = false;
        std::string error;
        std::filesystem::path partPath;  // fragmented MP4 written while recording
        std::filesystem::path finalPath; // where the remuxed file goes
        uint64_t frames = 0;
        uint64_t dropped = 0; // filled in by the pipeline (session counters during this recording)
        uint64_t lagged = 0;
        uint64_t bytes = 0;
        double seconds = 0.0;
    };

    FileRecording(std::filesystem::path finalPath, encode::EncoderConfig config, std::vector<AudioStreamInfo> audio,
                  std::function<std::vector<uint8_t>()> headers);

    // Creates the .part.mp4 (fails fast without write permission). `startPts` is the session's 90 kHz pts
    // of the first frame that belongs to the recording.
    bool start(int64_t startPts, std::string& error);

    void onVideo(const VideoPacketPtr& packet) override;
    void onAudio(size_t track, const AudioPacketPtr& packet) override;

    // Packets at or after these session times are ignored (the recording stopped).
    void setStop(int64_t videoPts, int64_t audioFrame);
    Result finish(); // closes the file; call after the session no longer feeds this sink

    uint64_t frames() const noexcept { return frames_.load(); }
    uint64_t bytes() const noexcept { return bytes_.load(); }
    double seconds() const noexcept;
    const std::filesystem::path& finalPath() const noexcept { return finalPath_; }

private:
    void writeAudioLocked(size_t track, const encode::AudioPacket& packet);

    std::filesystem::path finalPath_;
    std::filesystem::path partPath_;
    encode::EncoderConfig config_;
    std::vector<AudioStreamInfo> audio_;
    std::function<std::vector<uint8_t>()> headers_;

    std::mutex mutex_;
    Mp4Writer writer_;
    bool failed_ = false;
    std::string error_;
    int64_t startPts_ = 0;
    int64_t baseVideo_ = -1; // session pts (90 kHz) of the file's first frame, once open
    int64_t baseAudio_ = 0;  // the same instant in 48 kHz samples
    int64_t stopVideo_ = std::numeric_limits<int64_t>::max();
    int64_t stopAudio_ = std::numeric_limits<int64_t>::max();
    std::deque<std::pair<size_t, AudioPacketPtr>> pendingAudio_; // until the first keyframe opens the file

    std::atomic<uint64_t> frames_{0};
    std::atomic<uint64_t> bytes_{0};
    int64_t startTicks_ = 0;
};

} // namespace dk::output
