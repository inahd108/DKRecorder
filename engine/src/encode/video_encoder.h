#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <d3d11.h>

namespace dk::encode {

enum class Codec { H264, HEVC };

// Constant-quality presets. "Max" is visually lossless, not mathematically lossless.
enum class Quality { Small, Balanced, High, Max };

struct EncoderConfig {
    uint32_t width = 1920;
    uint32_t height = 1080;
    uint32_t fps = 60;
    Codec codec = Codec::H264;
    Quality quality = Quality::High;
    // Streaming: constant bitrate in kb/s, which live services expect. 0 = the quality preset (recordings).
    uint32_t cbrKbps = 0;
};

struct EncodedPacket {
    std::vector<uint8_t> data; // Annex B
    int64_t pts = 0;           // 90 kHz
    bool keyframe = false;
};

// Hardware video encoder fed with NV12 D3D11 textures that live on the same device.
// Not thread-safe: open/register/encode/flush/close from one thread (the recorder's encode thread).
class VideoEncoder {
public:
    virtual ~VideoEncoder() = default;
    virtual const char* name() const noexcept = 0;
    virtual bool open(ID3D11Device* device, const EncoderConfig& config, std::string& error) = 0;
    virtual bool registerInput(ID3D11Texture2D* nv12) = 0;
    virtual bool encode(ID3D11Texture2D* nv12, int64_t pts, std::vector<EncodedPacket>& out) = 0;
    virtual bool flush(std::vector<EncodedPacket>& out) = 0;
    virtual std::vector<uint8_t> headers() = 0; // SPS/PPS (+VPS for HEVC), Annex B
    virtual void close() = 0;

    // Makes the next encoded frame an IDR with parameter sets, so a file can start on it (a recording
    // started while the replay buffer already runs the encoder).
    virtual void requestKeyframe() noexcept { keyframeRequested_ = true; }

protected:
    bool takeKeyframeRequest() noexcept { return keyframeRequested_.exchange(false); }

public:

    // Asynchronous encoders keep reading an input texture after encode() returns. They report each texture
    // through this callback once it may be overwritten. Synchronous encoders are done with the input when
    // encode() returns.
    using InputReleased = std::function<void(ID3D11Texture2D*)>;
    virtual bool retainsInputs() const noexcept { return false; }
    void setInputReleased(InputReleased callback) { inputReleased_ = std::move(callback); }

protected:
    void releaseInput(ID3D11Texture2D* texture) {
        if (inputReleased_) {
            inputReleased_(texture);
        }
    }

private:
    InputReleased inputReleased_;
    std::atomic<bool> keyframeRequested_{false};
};

std::unique_ptr<VideoEncoder> createNvencEncoder();

// Media Foundation hardware MFT for the device's own adapter: Intel Quick Sync Video on Intel GPUs, AMD's
// encoder on AMD GPUs.
std::unique_ptr<VideoEncoder> createMfEncoder();

// The best hardware encoder for a GPU vendor: NVENC on NVIDIA, the driver's Media Foundation encoder elsewhere.
std::unique_ptr<VideoEncoder> createEncoderForVendor(uint32_t vendorId);

std::optional<Codec> codecFromString(std::string_view text) noexcept;
std::optional<Quality> qualityFromString(std::string_view text) noexcept;
const char* toString(Codec codec) noexcept;
const char* toString(Quality quality) noexcept;

} // namespace dk::encode
