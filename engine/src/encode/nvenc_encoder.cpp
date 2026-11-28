// NVIDIA NVENC through the Video Codec SDK API (headers: nv-codec-headers, MIT). The runtime DLL ships
// with the NVIDIA driver, so nothing NVIDIA-licensed is redistributed.

#include "encode/video_encoder.h"

#include <spdlog/spdlog.h>

#include <ffnvcodec/nvEncodeAPI.h>

#include <cstring>
#include <unordered_map>

#include <windows.h>

namespace dk::encode {

namespace {

using CreateInstanceFn = NVENCSTATUS(NVENCAPI*)(NV_ENCODE_API_FUNCTION_LIST*);
using MaxVersionFn = NVENCSTATUS(NVENCAPI*)(uint32_t*);

// Constant-quality targets (lower = better) and bitrate ceilings for 1080p60, scaled by resolution.
struct QualityPlan {
    uint8_t cq;
    uint32_t maxKbps1080p60;
};
QualityPlan planFor(Quality q) {
    switch (q) {
    case Quality::Small:
        return {30, 8'000};
    case Quality::Balanced:
        return {26, 16'000};
    case Quality::Max:
        return {16, 80'000};
    case Quality::High:
    default:
        return {21, 35'000};
    }
}

class NvencEncoder final : public VideoEncoder {
public:
    ~NvencEncoder() override { close(); }

    const char* name() const noexcept override {
        return config_.codec == Codec::HEVC ? "NVENC HEVC" : "NVENC H.264";
    }

    bool open(ID3D11Device* device, const EncoderConfig& config, std::string& error) override {
        config_ = config;
        library_ = LoadLibraryExW(L"nvEncodeAPI64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!library_) {
            error = "NVIDIA encoder not found (nvEncodeAPI64.dll). Update the NVIDIA driver.";
            return false;
        }
        auto maxVersion = reinterpret_cast<MaxVersionFn>(GetProcAddress(library_, "NvEncodeAPIGetMaxSupportedVersion"));
        auto createInstance = reinterpret_cast<CreateInstanceFn>(GetProcAddress(library_, "NvEncodeAPICreateInstance"));
        if (!maxVersion || !createInstance) {
            error = "NVIDIA encoder entry points missing.";
            return false;
        }
        uint32_t driverVersion = 0;
        maxVersion(&driverVersion);
        const uint32_t required = (NVENCAPI_MAJOR_VERSION << 4) | NVENCAPI_MINOR_VERSION;
        if (driverVersion < required) {
            error = "The NVIDIA driver is too old for this encoder. Update the driver.";
            return false;
        }

        api_.version = NV_ENCODE_API_FUNCTION_LIST_VER;
        if (createInstance(&api_) != NV_ENC_SUCCESS) {
            error = "NvEncodeAPICreateInstance failed.";
            return false;
        }

        NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS session{};
        session.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
        session.device = device;
        session.deviceType = NV_ENC_DEVICE_TYPE_DIRECTX;
        session.apiVersion = NVENCAPI_VERSION;
        if (!ok(api_.nvEncOpenEncodeSessionEx(&session, &encoder_), "open session", error)) {
            encoder_ = nullptr;
            return false;
        }

        codecGuid_ = config.codec == Codec::HEVC ? NV_ENC_CODEC_HEVC_GUID : NV_ENC_CODEC_H264_GUID;
        const GUID preset = NV_ENC_PRESET_P5_GUID;
        const NV_ENC_TUNING_INFO tuning = NV_ENC_TUNING_INFO_HIGH_QUALITY;

        NV_ENC_PRESET_CONFIG presetConfig{};
        presetConfig.version = NV_ENC_PRESET_CONFIG_VER;
        presetConfig.presetCfg.version = NV_ENC_CONFIG_VER;
        if (!ok(api_.nvEncGetEncodePresetConfigEx(encoder_, codecGuid_, preset, tuning, &presetConfig), "preset", error)) {
            return false;
        }

        NV_ENC_CONFIG cfg = presetConfig.presetCfg;
        cfg.version = NV_ENC_CONFIG_VER;
        const uint32_t gop = config.fps * 2; // keyframe every 2 s: quick seeking, clip-friendly
        cfg.gopLength = gop;
        cfg.frameIntervalP = 1; // no B-frames: pts == dts, minimal latency

        const QualityPlan plan = planFor(config.quality);
        const double scale = (static_cast<double>(config.width) * config.height * config.fps) / (1920.0 * 1080.0 * 60.0);
        cfg.rcParams.rateControlMode = NV_ENC_PARAMS_RC_VBR;
        cfg.rcParams.targetQuality = plan.cq;
        cfg.rcParams.averageBitRate = 0;
        cfg.rcParams.maxBitRate = static_cast<uint32_t>(plan.maxKbps1080p60 * 1000.0 * (scale < 0.25 ? 0.25 : scale));
        cfg.rcParams.vbvBufferSize = cfg.rcParams.maxBitRate;
        cfg.rcParams.enableAQ = 1;
        if (config.cbrKbps) {
            // Live streaming: a steady bitrate with a one-second buffer, what ingest servers expect.
            cfg.rcParams.rateControlMode = NV_ENC_PARAMS_RC_CBR;
            cfg.rcParams.targetQuality = 0;
            cfg.rcParams.averageBitRate = config.cbrKbps * 1000;
            cfg.rcParams.maxBitRate = config.cbrKbps * 1000;
            cfg.rcParams.vbvBufferSize = config.cbrKbps * 1000;
        }

        if (config.codec == Codec::HEVC) {
            auto& hevc = cfg.encodeCodecConfig.hevcConfig;
            hevc.idrPeriod = gop;
            hevc.repeatSPSPPS = 1;
            hevc.chromaFormatIDC = 1;
            cfg.profileGUID = NV_ENC_HEVC_PROFILE_MAIN_GUID;
        } else {
            auto& h264 = cfg.encodeCodecConfig.h264Config;
            h264.idrPeriod = gop;
            h264.repeatSPSPPS = 1;
            h264.chromaFormatIDC = 1;
            cfg.profileGUID = NV_ENC_H264_PROFILE_HIGH_GUID;
        }

        NV_ENC_INITIALIZE_PARAMS init{};
        init.version = NV_ENC_INITIALIZE_PARAMS_VER;
        init.encodeGUID = codecGuid_;
        init.presetGUID = preset;
        init.tuningInfo = tuning;
        init.encodeWidth = config.width;
        init.encodeHeight = config.height;
        init.darWidth = config.width;
        init.darHeight = config.height;
        init.maxEncodeWidth = config.width;
        init.maxEncodeHeight = config.height;
        init.frameRateNum = config.fps;
        init.frameRateDen = 1;
        init.enablePTD = 1;
        init.encodeConfig = &cfg;
        if (!ok(api_.nvEncInitializeEncoder(encoder_, &init), "initialize", error)) {
            return false;
        }

        NV_ENC_CREATE_BITSTREAM_BUFFER bitstream{};
        bitstream.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
        if (!ok(api_.nvEncCreateBitstreamBuffer(encoder_, &bitstream), "bitstream buffer", error)) {
            return false;
        }
        bitstream_ = bitstream.bitstreamBuffer;
        if (config.cbrKbps) {
            spdlog::info("{} opened: {}x{} @ {} fps, CBR {} kb/s", name(), config.width, config.height, config.fps,
                         config.cbrKbps);
        } else {
            spdlog::info("{} opened: {}x{} @ {} fps, CQ {}, max {} kb/s", name(), config.width, config.height,
                         config.fps, plan.cq, cfg.rcParams.maxBitRate / 1000);
        }
        return true;
    }

    bool registerInput(ID3D11Texture2D* nv12) override {
        NV_ENC_REGISTER_RESOURCE reg{};
        reg.version = NV_ENC_REGISTER_RESOURCE_VER;
        reg.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_DIRECTX;
        reg.resourceToRegister = nv12;
        reg.width = config_.width;
        reg.height = config_.height;
        reg.bufferFormat = NV_ENC_BUFFER_FORMAT_NV12;
        reg.bufferUsage = NV_ENC_INPUT_IMAGE;
        std::string error;
        if (!ok(api_.nvEncRegisterResource(encoder_, &reg), "register input", error)) {
            return false;
        }
        registered_[nv12] = reg.registeredResource;
        return true;
    }

    bool encode(ID3D11Texture2D* nv12, int64_t pts, std::vector<EncodedPacket>& out) override {
        auto it = registered_.find(nv12);
        if (it == registered_.end()) {
            return false;
        }
        std::string error;
        NV_ENC_MAP_INPUT_RESOURCE map{};
        map.version = NV_ENC_MAP_INPUT_RESOURCE_VER;
        map.registeredResource = it->second;
        if (!ok(api_.nvEncMapInputResource(encoder_, &map), "map input", error)) {
            return false;
        }

        NV_ENC_PIC_PARAMS pic{};
        pic.version = NV_ENC_PIC_PARAMS_VER;
        pic.inputBuffer = map.mappedResource;
        pic.bufferFmt = map.mappedBufferFmt;
        pic.inputWidth = config_.width;
        pic.inputHeight = config_.height;
        pic.outputBitstream = bitstream_;
        pic.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
        pic.inputTimeStamp = static_cast<uint64_t>(pts);
        if (takeKeyframeRequest()) {
            pic.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
        }
        const NVENCSTATUS status = api_.nvEncEncodePicture(encoder_, &pic);
        bool result = status == NV_ENC_SUCCESS || status == NV_ENC_ERR_NEED_MORE_INPUT;
        if (status == NV_ENC_SUCCESS) {
            result = readBitstream(out);
        } else if (!result) {
            spdlog::error("nvEncEncodePicture failed ({})", static_cast<int>(status));
        }
        api_.nvEncUnmapInputResource(encoder_, map.mappedResource);
        return result;
    }

    bool flush(std::vector<EncodedPacket>& /*out*/) override {
        if (!encoder_) {
            return true;
        }
        // No B-frames, so nothing is held back. EOS lets the driver release internal state.
        NV_ENC_PIC_PARAMS eos{};
        eos.version = NV_ENC_PIC_PARAMS_VER;
        eos.encodePicFlags = NV_ENC_PIC_FLAG_EOS;
        api_.nvEncEncodePicture(encoder_, &eos);
        return true;
    }

    std::vector<uint8_t> headers() override {
        std::vector<uint8_t> buffer(1024);
        uint32_t size = 0;
        NV_ENC_SEQUENCE_PARAM_PAYLOAD payload{};
        payload.version = NV_ENC_SEQUENCE_PARAM_PAYLOAD_VER;
        payload.spsppsBuffer = buffer.data();
        payload.inBufferSize = static_cast<uint32_t>(buffer.size());
        payload.outSPSPPSPayloadSize = &size;
        if (api_.nvEncGetSequenceParams(encoder_, &payload) != NV_ENC_SUCCESS) {
            return {};
        }
        buffer.resize(size);
        return buffer;
    }

    void close() override {
        if (encoder_) {
            for (auto& [texture, handle] : registered_) {
                api_.nvEncUnregisterResource(encoder_, handle);
            }
            registered_.clear();
            if (bitstream_) {
                api_.nvEncDestroyBitstreamBuffer(encoder_, bitstream_);
                bitstream_ = nullptr;
            }
            api_.nvEncDestroyEncoder(encoder_);
            encoder_ = nullptr;
        }
        if (library_) {
            FreeLibrary(library_);
            library_ = nullptr;
        }
    }

private:
    bool readBitstream(std::vector<EncodedPacket>& out) {
        NV_ENC_LOCK_BITSTREAM lock{};
        lock.version = NV_ENC_LOCK_BITSTREAM_VER;
        lock.outputBitstream = bitstream_;
        if (api_.nvEncLockBitstream(encoder_, &lock) != NV_ENC_SUCCESS) {
            return false;
        }
        EncodedPacket packet;
        const auto* bytes = static_cast<const uint8_t*>(lock.bitstreamBufferPtr);
        packet.data.assign(bytes, bytes + lock.bitstreamSizeInBytes);
        packet.pts = static_cast<int64_t>(lock.outputTimeStamp);
        packet.keyframe = lock.pictureType == NV_ENC_PIC_TYPE_IDR || lock.pictureType == NV_ENC_PIC_TYPE_I;
        api_.nvEncUnlockBitstream(encoder_, bitstream_);
        out.push_back(std::move(packet));
        return true;
    }

    static bool ok(NVENCSTATUS status, const char* what, std::string& error) {
        if (status == NV_ENC_SUCCESS) {
            return true;
        }
        error = std::string("NVENC ") + what + " failed (status " + std::to_string(static_cast<int>(status)) + ")";
        spdlog::error("{}", error);
        return false;
    }

    EncoderConfig config_;
    HMODULE library_ = nullptr;
    NV_ENCODE_API_FUNCTION_LIST api_{};
    void* encoder_ = nullptr;
    GUID codecGuid_{};
    NV_ENC_OUTPUT_PTR bitstream_ = nullptr;
    std::unordered_map<ID3D11Texture2D*, NV_ENC_REGISTERED_PTR> registered_;
};

} // namespace

std::unique_ptr<VideoEncoder> createNvencEncoder() { return std::make_unique<NvencEncoder>(); }

std::unique_ptr<VideoEncoder> createEncoderForVendor(uint32_t vendorId) {
    // DK_FORCE_MF_ENCODER=1 routes NVIDIA through the generic Media Foundation path (NVIDIA ships an encoder
    // MFT too). That's how the AMD code path is exercised on machines without an AMD GPU.
    wchar_t force[8]{};
    const bool forceMf = GetEnvironmentVariableW(L"DK_FORCE_MF_ENCODER", force, 8) > 0 && force[0] == L'1';
    return vendorId == 0x10DE && !forceMf ? createNvencEncoder() : createMfEncoder();
}

std::optional<Codec> codecFromString(std::string_view text) noexcept {
    if (text == "h264") {
        return Codec::H264;
    }
    if (text == "hevc") {
        return Codec::HEVC;
    }
    return std::nullopt;
}

std::optional<Quality> qualityFromString(std::string_view text) noexcept {
    if (text == "small") {
        return Quality::Small;
    }
    if (text == "balanced") {
        return Quality::Balanced;
    }
    if (text == "high") {
        return Quality::High;
    }
    if (text == "max") {
        return Quality::Max;
    }
    return std::nullopt;
}

const char* toString(Codec codec) noexcept { return codec == Codec::HEVC ? "hevc" : "h264"; }

const char* toString(Quality quality) noexcept {
    switch (quality) {
    case Quality::Small:
        return "small";
    case Quality::Balanced:
        return "balanced";
    case Quality::Max:
        return "max";
    case Quality::High:
    default:
        return "high";
    }
}

} // namespace dk::encode
