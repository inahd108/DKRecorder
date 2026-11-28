#pragma once

#include "encode/aac_encoder.h"
#include "encode/video_encoder.h"
#include "output/mp4_writer.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <d3d11_1.h>
#include <wrl/client.h>

namespace dk::output {

using VideoPacketPtr = std::shared_ptr<const encode::EncodedPacket>;
using AudioPacketPtr = std::shared_ptr<const encode::AudioPacket>;

// Receives a session's encoded packets: a file being recorded, the replay buffer. Video arrives on the
// session's encode thread and audio on the audio mixer thread, one call at a time.
class PacketSink {
public:
    virtual ~PacketSink() = default;
    virtual void onVideo(const VideoPacketPtr& packet) = 0;
    virtual void onAudio(size_t track, const AudioPacketPtr& packet) = 0;
};

// One encoding of the program:
//
//   render thread:  acquire() -> video processor writes NV12 -> submit()
//   encode thread:  wait for the GPU fence -> hardware encoder -> sinks
//   audio thread:   writeAudio() -> one AAC encoder per track -> sinks
//
// Any number of sinks share it, so recording while the replay buffer runs costs no second encoder.
// Timestamps count from the session start (one QPC instant): video pts in 90 kHz, audio in 48 kHz samples.
//
// If the encoder falls behind and every input slot is busy, acquire() returns null and that frame is
// counted as dropped. The render thread never blocks on the encoder.
class EncodeSession {
public:
    struct Params {
        encode::EncoderConfig encoder;
        uint32_t vendorId = 0;                // NVENC on NVIDIA, the driver's Media Foundation encoder elsewhere
        std::vector<std::string> audioTracks; // AAC track names; the first is the mix. Empty = no audio.
    };

    EncodeSession() = default;
    ~EncodeSession();
    EncodeSession(const EncodeSession&) = delete;
    EncodeSession& operator=(const EncodeSession&) = delete;

    bool start(ID3D11Device1* device, const Params& params, std::string& error);
    // Drains queued frames and flushes the video encoder: sinks receive every remaining video packet.
    // Detach the audio engine first, then this flushes the AAC encoders too.
    void stop();

    // Render thread.
    ID3D11Texture2D* acquire(int& slot);
    void submit(int slot, int64_t frameIndex);
    void markDropped() noexcept { dropped_.fetch_add(1); }
    void markLagged(uint64_t count) noexcept { lagged_.fetch_add(count); }

    // The first frame with pts >= `pts` is encoded as an IDR, so a file can start right there.
    void requestKeyframeAt(int64_t pts) noexcept { keyframeAt_ = pts; }

    // Audio thread. `frame` is the 48 kHz position of the first sample from the session start; calls must
    // be contiguous. tracks[i] is interleaved stereo float for audio track i.
    void writeAudio(int64_t frame, const float* const* tracks, size_t trackCount, int frames);
    size_t audioTrackCount() const noexcept { return audioEncoders_.size(); }

    void addSink(std::shared_ptr<PacketSink> sink);
    void removeSink(const PacketSink* sink); // no call into the sink is in progress once this returns
    size_t sinkCount();

    const encode::EncoderConfig& config() const noexcept { return config_; }
    const char* encoderName() const noexcept { return encoder_ ? encoder_->name() : ""; }
    std::vector<uint8_t> videoHeaders(); // SPS/PPS (+VPS), Annex B; known after the first keyframe
    const std::vector<AudioStreamInfo>& audioStreams() const noexcept { return audioInfo_; }

    int64_t frameDuration90k() const noexcept { return 90000 / static_cast<int64_t>(config_.fps ? config_.fps : 60); }
    int64_t lastVideoPts() const noexcept { return lastVideoPts_.load(); } // -1 before the first packet
    int64_t audioEnd() const noexcept { return audioEnd_.load(); }       // 48 kHz end of encoded audio
    uint64_t frames() const noexcept { return frames_.load(); }
    uint64_t dropped() const noexcept { return dropped_.load(); }
    uint64_t lagged() const noexcept { return lagged_.load(); }
    bool failed() const noexcept { return failed_.load(); }

private:
    struct Slot {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        Microsoft::WRL::ComPtr<ID3D11Query> fence;
        bool busy = false;
    };
    struct Job {
        int slot;
        int64_t pts;
    };

    void encodeLoop();
    void releaseSlot(ID3D11Texture2D* texture); // any thread
    void emitVideo(encode::EncodedPacket&& packet);

    Microsoft::WRL::ComPtr<ID3D11Device1> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    std::unique_ptr<encode::VideoEncoder> encoder_;
    encode::EncoderConfig config_;

    std::vector<Slot> slots_;
    bool encoderRetainsInputs_ = false;
    std::mutex mutex_; // slots and the job queue
    std::condition_variable cv_;
    std::deque<Job> queue_;
    bool stopping_ = false;
    bool stopped_ = false; // stop() ran (it's idempotent)
    std::thread thread_;
    std::atomic<int64_t> keyframeAt_{std::numeric_limits<int64_t>::max()};

    std::mutex headersMutex_;
    std::vector<uint8_t> headers_;

    std::mutex audioMutex_; // AAC encoders (audio thread; stop() after the audio engine detached)
    std::vector<std::unique_ptr<encode::AacEncoder>> audioEncoders_;
    std::vector<AudioStreamInfo> audioInfo_;
    std::vector<encode::AudioPacket> audioScratch_;

    std::mutex sinkMutex_; // held while calling sinks, so removeSink() waits for calls in progress
    std::vector<std::shared_ptr<PacketSink>> sinks_;

    std::atomic<int64_t> lastVideoPts_{-1};
    std::atomic<int64_t> audioEnd_{0};
    std::atomic<uint64_t> frames_{0};
    std::atomic<uint64_t> dropped_{0};
    std::atomic<uint64_t> lagged_{0};
    std::atomic<bool> failed_{false};
};

} // namespace dk::output
