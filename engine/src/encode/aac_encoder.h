#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct AVCodecContext;
struct AVFrame;
struct AVPacket;

namespace dk::encode {

struct AudioPacket {
    std::vector<uint8_t> data; // raw AAC access unit
    int64_t pts = 0;           // 48 kHz samples
    int64_t duration = 0;
};

// AAC-LC encoder (FFmpeg's native encoder, LGPL) for 48 kHz stereo float. Input must be continuous: the
// first encode() call sets the start time, later calls continue from where the previous one ended.
class AacEncoder {
public:
    AacEncoder() = default;
    ~AacEncoder();
    AacEncoder(const AacEncoder&) = delete;
    AacEncoder& operator=(const AacEncoder&) = delete;

    bool open(int bitrate, std::string& error);
    void encode(const float* interleaved, int frames, int64_t pts, std::vector<AudioPacket>& out);
    void flush(std::vector<AudioPacket>& out);

    std::vector<uint8_t> extradata() const; // AudioSpecificConfig for the MP4 esds box
    int initialPadding() const noexcept;    // encoder delay in samples (1024 for AAC)
    int bitrate() const noexcept { return bitrate_; }

private:
    void sendFrame(std::vector<AudioPacket>& out);
    void receive(std::vector<AudioPacket>& out);

    AVCodecContext* context_ = nullptr;
    AVFrame* frame_ = nullptr;
    AVPacket* packet_ = nullptr;
    std::vector<float> left_;
    std::vector<float> right_;
    int64_t nextPts_ = 0; // pts of left_[0]
    bool started_ = false;
    int bitrate_ = 0;
};

} // namespace dk::encode
