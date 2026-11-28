#pragma once

#include "output/encode_session.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct AVFormatContext;
struct AVStream;
struct AVPacket;

namespace dk::output {

// Live stream to an RTMP(S) server (Twitch, YouTube, or any custom ingest) through FFmpeg's FLV muxer.
//
// Packets come from an encode session in constant-bitrate mode. The session's threads only queue them;
// a network thread connects, sends, and reconnects, so a slow or dropped connection never stalls capture,
// recording or the replay buffer. If more than 3 seconds back up (the upload can't keep up), queued video
// is dropped up to the next keyframe and counted, and audio keeps flowing.
//
// The stream key is part of the URL given to start(); it is never logged.
class StreamOutput final : public PacketSink {
public:
    using StateSink = std::function<void(const std::string& state, const std::string& error)>;

    StreamOutput(std::string server, std::string key, encode::EncoderConfig config, AudioStreamInfo audio,
                 std::function<std::vector<uint8_t>()> headers, std::function<void()> requestKeyframe,
                 StateSink onState);
    ~StreamOutput() override;

    void start();
    void stop(); // sends what's queued (briefly), then closes

    void onVideo(const VideoPacketPtr& packet) override;
    void onAudio(size_t track, const AudioPacketPtr& packet) override; // track 0 (the mix) only

    struct Stats {
        std::string state; // connecting, live, reconnecting, ended, failed
        std::string error;
        double seconds = 0.0; // live time
        double kbps = 0.0;    // upload rate over the last ~2 s
        uint64_t frames = 0;
        uint64_t dropped = 0;
        int reconnects = 0;
    };
    Stats stats();

private:
    struct Item {
        VideoPacketPtr video;
        AudioPacketPtr audio;
    };

    void run();
    bool connect(std::string& error);
    void disconnect();
    bool send(const Item& item);
    void setState(const std::string& state, const std::string& error = {});
    void trimBacklogLocked();

    std::string server_; // rtmp(s)://host/app, logged
    std::string key_;    // appended to the URL, never logged
    encode::EncoderConfig config_;
    AudioStreamInfo audio_;
    std::function<std::vector<uint8_t>()> headers_;
    std::function<void()> requestKeyframe_;
    StateSink onState_;

    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<Item> queue_;
    bool stopping_ = false;
    bool waitForKeyframe_ = false; // video is dropped until the next keyframe (after a backlog or reconnect)
    std::thread thread_;
    // QPC deadline after which blocking network calls give up (set by stop()).
    std::atomic<int64_t> abortAt_{std::numeric_limits<int64_t>::max()};

    // Network thread.
    AVFormatContext* context_ = nullptr;
    AVStream* videoStream_ = nullptr;
    AVStream* audioStream_ = nullptr;
    AVPacket* packet_ = nullptr;
    int64_t baseVideo_ = -1; // session pts (90 kHz) of the connection's first keyframe
    int64_t baseAudio_ = 0;

    std::mutex statsMutex_;
    std::string state_ = "connecting";
    std::string error_;
    int64_t liveSinceTicks_ = 0;
    std::deque<std::pair<int64_t, uint64_t>> sent_; // (QPC ticks, bytes) for the upload rate
    // Bytes the muxer has written to the connection so far. Counted after muxing, not per packet: CBR
    // encoders (QuickSync) pad frames with trailing zero bytes that the FLV muxer drops, so packet sizes
    // overstate what actually goes over the wire.
    int64_t wirePos_ = 0;
    std::atomic<uint64_t> frames_{0};
    std::atomic<uint64_t> dropped_{0};
    std::atomic<int> reconnects_{0};
};

} // namespace dk::output
