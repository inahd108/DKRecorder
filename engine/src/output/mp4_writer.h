#pragma once

#include "encode/aac_encoder.h"
#include "encode/video_encoder.h"

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

struct AVFormatContext;
struct AVStream;
struct AVPacket;

namespace dk::output {

struct AudioStreamInfo {
    std::string name; // track title shown by editors ("Mix", "Microphone", ...)
    int bitrate = 160'000;
    std::vector<uint8_t> extradata; // AAC AudioSpecificConfig
    int initialPadding = 0;         // encoder delay in samples
};

// Writes encoded video and AAC audio tracks into a *fragmented* MP4 through FFmpeg's libavformat (LGPL,
// linked as DLLs). Every video keyframe closes a fragment, so a crash or power loss only loses the last
// ~2 seconds. The file always plays. Thread-safe: video and audio arrive from different threads.
class Mp4Writer {
public:
    Mp4Writer() = default;
    ~Mp4Writer();
    Mp4Writer(const Mp4Writer&) = delete;
    Mp4Writer& operator=(const Mp4Writer&) = delete;

    // Fragmented: crash-safe, for recordings in progress. Faststart: a regular MP4 with the index at the
    // front, written in one go (saved clips).
    enum class Mode { Fragmented, Faststart };

    bool open(const std::filesystem::path& path, encode::Codec codec, uint32_t width, uint32_t height, uint32_t fps,
              const std::vector<uint8_t>& headers, const std::vector<AudioStreamInfo>& audio, std::string& error,
              Mode mode = Mode::Fragmented);
    // `shift` is subtracted from the packet's pts: files start at 0 even when the encoder started earlier.
    bool write(const encode::EncodedPacket& packet, int64_t shift90k = 0);                   // video, 90 kHz
    bool writeAudio(size_t track, const encode::AudioPacket& packet, int64_t shift48k = 0); // audio, 48 kHz
    bool close();
    bool isOpen() const;

private:
    bool writeLocked(AVPacket* packet);

    mutable std::mutex mutex_;
    AVFormatContext* context_ = nullptr;
    AVStream* stream_ = nullptr;
    std::vector<AVStream*> audioStreams_;
    AVPacket* packet_ = nullptr;
    int64_t frameDuration90k_ = 1500;
    bool headerWritten_ = false;
};

// Rewrites a fragmented MP4 as a regular MP4 with the index at the front (faststart), which every
// editor and player handles. Streams are copied; nothing is re-encoded.
bool remuxToFaststart(const std::filesystem::path& input, const std::filesystem::path& output, std::string& error);

} // namespace dk::output
