// Hardware video encoder through Media Foundation: Intel Quick Sync Video on Intel GPUs, AMD's encoder on
// AMD GPUs (and NVIDIA's MFT, which is how the AMD path is tested on NVIDIA machines). Uses the encoder MFT
// installed by the GPU driver for the exact adapter we capture on (MFTEnum2 + MFT_ENUM_ADAPTER_LUID).
// D3D11 textures go in, so frames never leave GPU memory.
//
// Hardware MFTs are asynchronous: the MFT raises METransformNeedInput / METransformHaveOutput events,
// pumped here on the recorder's encode thread.
//
// Zero-copy input: the MFT reads the recorder's NV12 texture directly. It keeps reading after
// ProcessInput returns, so each texture is handed back (releaseInput) when its encoded frame comes out.
// One output per input, in order: B-frames are off.
//
// Lifetime: an async MFT and its event queue reference each other. Without IMFShutdown::Shutdown() and
// IMFActivate::ShutdownObject() the encoder, its driver session and our D3D11 device are never freed.
// That leaked ~75 MB per recording on Intel before this was fixed.

#include "common/strings.h"
#include "encode/annexb.h"
#include "encode/video_encoder.h"

#include <spdlog/spdlog.h>

#include <codecapi.h>
#include <d3d11.h>
#include <dxgi.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <strmif.h>
#include <wrl/client.h>

#include <deque>
#include <string>

using Microsoft::WRL::ComPtr;

namespace dk::encode {

namespace {

// Frames allowed inside the MFT at once. Low-latency mode normally keeps it at 1-2.
constexpr size_t kMaxInFlight = 3;

// Average/peak bitrates (kb/s) for 1080p60, scaled by resolution and frame rate. Hardware MFTs don't
// share a constant-quality mode, so peak-constrained VBR is the portable choice.
struct RatePlan {
    uint32_t meanKbps;
    uint32_t peakKbps;
};
RatePlan rateFor(Quality q) {
    switch (q) {
    case Quality::Small:
        return {6'000, 9'000};
    case Quality::Balanced:
        return {12'000, 18'000};
    case Quality::Max:
        return {45'000, 65'000};
    case Quality::High:
    default:
        return {22'000, 33'000};
    }
}

bool setCodecValue(ICodecAPI* api, const GUID& key, UINT32 value) {
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_UI4;
    v.ulVal = value;
    return SUCCEEDED(api->SetValue(&key, &v));
}

bool setCodecBool(ICodecAPI* api, const GUID& key, bool value) {
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_BOOL;
    v.boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
    return SUCCEEDED(api->SetValue(&key, &v));
}

class MfEncoder final : public VideoEncoder {
public:
    ~MfEncoder() override { close(); }

    const char* name() const noexcept override { return name_.c_str(); }
    bool retainsInputs() const noexcept override { return true; }

    bool open(ID3D11Device* device, const EncoderConfig& config, std::string& error) override {
        config_ = config;
        if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET))) {
            error = "Media Foundation is not available (Windows N edition without the Media Feature Pack?).";
            return false;
        }
        mfStarted_ = true;

        // The adapter this device lives on: we want *its* encoder, not another GPU's.
        ComPtr<IDXGIDevice> dxgiDevice;
        ComPtr<IDXGIAdapter> adapter;
        DXGI_ADAPTER_DESC desc{};
        if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgiDevice))) || FAILED(dxgiDevice->GetAdapter(&adapter)) ||
            FAILED(adapter->GetDesc(&desc))) {
            error = "Could not identify the encoder GPU.";
            return false;
        }

        const GUID subtype = config.codec == Codec::HEVC ? MFVideoFormat_HEVC : MFVideoFormat_H264;
        MFT_REGISTER_TYPE_INFO inputInfo{MFMediaType_Video, MFVideoFormat_NV12};
        MFT_REGISTER_TYPE_INFO outputInfo{MFMediaType_Video, subtype};
        ComPtr<IMFAttributes> filter;
        MFCreateAttributes(&filter, 1);
        filter->SetBlob(MFT_ENUM_ADAPTER_LUID, reinterpret_cast<const UINT8*>(&desc.AdapterLuid), sizeof(LUID));

        IMFActivate** activates = nullptr;
        UINT32 count = 0;
        HRESULT hr = MFTEnum2(MFT_CATEGORY_VIDEO_ENCODER, MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
                              &inputInfo, &outputInfo, filter.Get(), &activates, &count);
        if (FAILED(hr) || count == 0) {
            CoTaskMemFree(activates);
            error = std::string("This GPU has no hardware ") + (config.codec == Codec::HEVC ? "HEVC" : "H.264") +
                    " encoder. Update the graphics driver, or switch the capture GPU.";
            return false;
        }
        // Take the first encoder that starts. activate_ keeps a reference for ShutdownObject() in close().
        for (UINT32 i = 0; i < count && !mft_; ++i) {
            std::string candidate;
            LPWSTR friendly = nullptr;
            UINT32 friendlyLen = 0;
            if (SUCCEEDED(activates[i]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &friendly, &friendlyLen))) {
                candidate = toUtf8(friendly);
                CoTaskMemFree(friendly);
            }
            hr = activates[i]->ActivateObject(IID_PPV_ARGS(&mft_));
            if (SUCCEEDED(hr)) {
                activate_ = activates[i];
                mftName_ = std::move(candidate);
            } else {
                spdlog::warn("Encoder MFT '{}' failed to start (hr=0x{:08X})", candidate, static_cast<unsigned>(hr));
                activates[i]->ShutdownObject();
            }
        }
        for (UINT32 i = 0; i < count; ++i) {
            activates[i]->Release();
        }
        CoTaskMemFree(activates);
        if (!mft_) {
            error = "Could not start the hardware encoder.";
            return false;
        }

        const char* family = desc.VendorId == 0x8086   ? "QuickSync"
                              : desc.VendorId == 0x1002 ? "AMD"
                              : desc.VendorId == 0x10DE ? "NVIDIA MF"
                                                        : "Hardware";
        name_ = std::string(family) + (config.codec == Codec::HEVC ? " HEVC" : " H.264");

        // Hardware MFTs are async and must be unlocked before use.
        ComPtr<IMFAttributes> attributes;
        UINT32 isAsync = 0;
        if (FAILED(mft_->GetAttributes(&attributes)) || FAILED(attributes->GetUINT32(MF_TRANSFORM_ASYNC, &isAsync)) ||
            !isAsync) {
            error = "The encoder isn't an asynchronous hardware MFT.";
            return false;
        }
        attributes->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
        attributes->SetUINT32(MF_LOW_LATENCY, TRUE);
        if (FAILED(mft_.As(&events_))) {
            error = "The encoder has no event queue.";
            return false;
        }

        // Share our D3D11 device so the MFT reads our textures directly.
        if (FAILED(MFCreateDXGIDeviceManager(&resetToken_, &manager_)) ||
            FAILED(manager_->ResetDevice(device, resetToken_)) ||
            FAILED(mft_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, reinterpret_cast<ULONG_PTR>(manager_.Get())))) {
            error = "The encoder couldn't use the capture GPU's device.";
            return false;
        }

        // Intel's encoder runs its motion search on the GPU's shader cores by default: the cores Windows
        // composes the screen with, and on hybrid laptops every game frame passes through them. Measured on
        // a UHD 630: the encoder alone kept the 3D engine 22% busy. Low-power mode (VDENC) does the whole
        // encode in fixed-function hardware. Where it isn't supported, favour speed instead.
        // DK_MF_FULL_POWER=1 turns this off, for A/B tests.
        {
            ComPtr<ICodecAPI> api;
            char fullPower[4]{};
            const bool forceFull = GetEnvironmentVariableA("DK_MF_FULL_POWER", fullPower, sizeof(fullPower)) > 0 &&
                                   fullPower[0] == '1';
            if (!forceFull && SUCCEEDED(mft_.As(&api))) {
                lowPower_ = setCodecValue(api.Get(), CODECAPI_AVEncLowPowerEncoder, 1);
                // Only Intel borrows shader cores; AMD's encoder is dedicated hardware either way, and
                // favouring speed there would only cost quality.
                speedFirst_ = !lowPower_ && desc.VendorId == 0x8086 &&
                              setCodecValue(api.Get(), CODECAPI_AVEncCommonQualityVsSpeed, 0);
            }
        }

        const RatePlan plan = rateFor(config.quality);
        const double scale = (static_cast<double>(config.width) * config.height * config.fps) / (1920.0 * 1080.0 * 60.0);
        const bool cbr = config.cbrKbps != 0; // live streaming
        const UINT32 meanBps = cbr ? config.cbrKbps * 1000
                                   : static_cast<UINT32>(plan.meanKbps * 1000.0 * (scale < 0.25 ? 0.25 : scale));
        const UINT32 peakBps = cbr ? config.cbrKbps * 1000
                                   : static_cast<UINT32>(plan.peakKbps * 1000.0 * (scale < 0.25 ? 0.25 : scale));

        // Output type first (encoders require it before the input type).
        ComPtr<IMFMediaType> outType;
        MFCreateMediaType(&outType);
        outType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        outType->SetGUID(MF_MT_SUBTYPE, subtype);
        outType->SetUINT32(MF_MT_AVG_BITRATE, meanBps);
        MFSetAttributeSize(outType.Get(), MF_MT_FRAME_SIZE, config.width, config.height);
        MFSetAttributeRatio(outType.Get(), MF_MT_FRAME_RATE, config.fps, 1);
        MFSetAttributeRatio(outType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        outType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        outType->SetUINT32(MF_MT_MPEG2_PROFILE, config.codec == Codec::HEVC ? eAVEncH265VProfile_Main_420_8
                                                                              : eAVEncH264VProfile_High);
        if (FAILED(hr = mft_->SetOutputType(0, outType.Get(), 0))) {
            error = "The encoder rejected the output format.";
            spdlog::error("SetOutputType failed (hr=0x{:08X})", static_cast<unsigned>(hr));
            return false;
        }

        ComPtr<ICodecAPI> codecApi;
        if (SUCCEEDED(mft_.As(&codecApi))) {
            codecApi_ = codecApi;
            const bool rc = cbr ? setCodecValue(codecApi.Get(), CODECAPI_AVEncCommonRateControlMode,
                                                eAVEncCommonRateControlMode_CBR)
                                : setCodecValue(codecApi.Get(), CODECAPI_AVEncCommonRateControlMode,
                                                eAVEncCommonRateControlMode_PeakConstrainedVBR) ||
                                      setCodecValue(codecApi.Get(), CODECAPI_AVEncCommonRateControlMode,
                                                    eAVEncCommonRateControlMode_UnconstrainedVBR);
            if (cbr) {
                setCodecValue(codecApi.Get(), CODECAPI_AVEncCommonBufferSize, meanBps); // one second of buffer
            }
            setCodecValue(codecApi.Get(), CODECAPI_AVEncCommonMeanBitRate, meanBps);
            setCodecValue(codecApi.Get(), CODECAPI_AVEncCommonMaxBitRate, peakBps);
            setCodecValue(codecApi.Get(), CODECAPI_AVEncMPVGOPSize, config.fps * 2);
            setCodecValue(codecApi.Get(), CODECAPI_AVEncMPVDefaultBPictureCount, 0); // pts == dts, 1 in : 1 out
            setCodecBool(codecApi.Get(), CODECAPI_AVLowLatencyMode, true);
            if (!rc) {
                spdlog::warn("{}: {} rate control not supported; using the encoder default", mftName_,
                             cbr ? "CBR" : "VBR");
            }
        }

        ComPtr<IMFMediaType> inType;
        MFCreateMediaType(&inType);
        inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        inType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        MFSetAttributeSize(inType.Get(), MF_MT_FRAME_SIZE, config.width, config.height);
        MFSetAttributeRatio(inType.Get(), MF_MT_FRAME_RATE, config.fps, 1);
        MFSetAttributeRatio(inType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        inType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        if (FAILED(hr = mft_->SetInputType(0, inType.Get(), 0))) {
            error = "The encoder rejected NV12 input.";
            spdlog::error("SetInputType failed (hr=0x{:08X})", static_cast<unsigned>(hr));
            return false;
        }

        MFT_OUTPUT_STREAM_INFO info{};
        mft_->GetOutputStreamInfo(0, &info);
        providesSamples_ = (info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
        outputBufferSize_ = info.cbSize > 0 ? info.cbSize : config.width * config.height * 3 / 2;

        mft_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
        streaming_ = true;
        spdlog::info("{} opened via '{}': {}x{} @ {} fps, {} {} / {} kb/s, {}", name_, mftName_, config.width,
                     config.height, config.fps, cbr ? "CBR" : "VBR", meanBps / 1000, peakBps / 1000,
                     lowPower_ ? "low-power (fixed-function) mode" : speedFirst_ ? "speed-first mode" : "default mode");
        return true;
    }

    bool registerInput(ID3D11Texture2D*) override { return true; }

    bool encode(ID3D11Texture2D* nv12, int64_t pts, std::vector<EncodedPacket>& out) override {
        if (failed_) {
            releaseInput(nv12);
            return false;
        }
        while (inFlight_.size() >= kMaxInFlight || needInput_ == 0) {
            if (pump(true, out) == Pump::Error) {
                releaseInput(nv12);
                return false;
            }
        }

        ComPtr<IMFMediaBuffer> buffer;
        ComPtr<IMFSample> sample;
        if (FAILED(MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), nv12, 0, FALSE, &buffer)) ||
            FAILED(MFCreateSample(&sample))) {
            releaseInput(nv12);
            return fail("Could not wrap an encoder frame.");
        }
        ComPtr<IMF2DBuffer> buffer2d;
        DWORD length = 0;
        if (SUCCEEDED(buffer.As(&buffer2d)) && SUCCEEDED(buffer2d->GetContiguousLength(&length))) {
            buffer->SetCurrentLength(length);
        }
        sample->AddBuffer(buffer.Get());
        sample->SetSampleTime(pts * 1000 / 9); // 90 kHz -> 100 ns
        sample->SetSampleDuration(10'000'000 / config_.fps);
        if (takeKeyframeRequest() && codecApi_) {
            setCodecValue(codecApi_.Get(), CODECAPI_AVEncVideoForceKeyFrame, 1); // applies to the next input
        }

        HRESULT hr = mft_->ProcessInput(0, sample.Get(), 0);
        // Some MFTs raise NeedInput before they can actually take a frame. Wait for the next request.
        for (int retry = 0; hr == MF_E_NOTACCEPTING && retry < 8; ++retry) {
            needInput_ = 0;
            while (needInput_ == 0) {
                if (pump(true, out) == Pump::Error) {
                    releaseInput(nv12);
                    return false;
                }
            }
            hr = mft_->ProcessInput(0, sample.Get(), 0);
        }
        if (FAILED(hr)) {
            spdlog::error("{} ProcessInput failed (hr=0x{:08X})", name_, static_cast<unsigned>(hr));
            releaseInput(nv12);
            return fail("The hardware encoder rejected a frame.");
        }
        --needInput_;
        inFlight_.push_back(nv12);

        // Collect whatever is ready without waiting.
        while (pump(false, out) == Pump::Event) {
        }
        return !failed_;
    }

    bool flush(std::vector<EncodedPacket>& out) override {
        if (mft_ && streaming_ && !failed_) {
            mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
            mft_->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
            drained_ = false;
            int guard = 0;
            while (!drained_ && guard++ < 10'000) {
                if (pump(true, out) == Pump::Error) {
                    break;
                }
            }
        }
        releaseAllInputs();
        return true;
    }

    std::vector<uint8_t> headers() override { return headers_; }

    void close() override {
        if (mft_) {
            if (streaming_) {
                mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
                streaming_ = false;
            }
            mft_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, 0);
            // Break the MFT <-> event queue reference cycle. Without this the MFT, its driver session and
            // our D3D11 device leak on every recording.
            ComPtr<IMFShutdown> shutdown;
            if (SUCCEEDED(mft_.As(&shutdown))) {
                shutdown->Shutdown();
            }
        }
        releaseAllInputs();
        events_.Reset();
        codecApi_.Reset();
        mft_.Reset();
        if (activate_) {
            activate_->ShutdownObject();
            activate_.Reset();
        }
        if (manager_) {
            manager_->ResetDevice(nullptr, resetToken_);
            manager_.Reset();
        }
        if (mfStarted_) {
            MFShutdown();
            mfStarted_ = false;
        }
    }

private:
    enum class Pump { Event, Empty, Error };

    Pump pump(bool block, std::vector<EncodedPacket>& out) {
        ComPtr<IMFMediaEvent> event;
        const HRESULT hr = events_->GetEvent(block ? 0 : MF_EVENT_FLAG_NO_WAIT, &event);
        if (hr == MF_E_NO_EVENTS_AVAILABLE) {
            return Pump::Empty;
        }
        if (FAILED(hr)) {
            fail("The hardware encoder stopped responding.");
            return Pump::Error;
        }
        MediaEventType type = MEUnknown;
        event->GetType(&type);
        switch (type) {
        case METransformNeedInput:
            ++needInput_;
            break;
        case METransformHaveOutput:
            readOutput(out);
            break;
        case METransformDrainComplete:
            drained_ = true;
            break;
        default:
            break;
        }
        return failed_ ? Pump::Error : Pump::Event;
    }

    void readOutput(std::vector<EncodedPacket>& out) {
        MFT_OUTPUT_DATA_BUFFER output{};
        ComPtr<IMFSample> ownSample;
        if (!providesSamples_) {
            ComPtr<IMFMediaBuffer> buffer;
            MFCreateMemoryBuffer(outputBufferSize_, &buffer);
            MFCreateSample(&ownSample);
            ownSample->AddBuffer(buffer.Get());
            output.pSample = ownSample.Get();
        }
        DWORD status = 0;
        const HRESULT hr = mft_->ProcessOutput(0, 1, &output, &status);
        if (output.pEvents) {
            output.pEvents->Release();
        }
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            ComPtr<IMFMediaType> type;
            if (SUCCEEDED(mft_->GetOutputAvailableType(0, 0, &type))) {
                mft_->SetOutputType(0, type.Get(), 0);
            }
            return;
        }
        if (FAILED(hr) || !output.pSample) {
            spdlog::warn("{} ProcessOutput failed (hr=0x{:08X})", name_, static_cast<unsigned>(hr));
            return;
        }

        IMFSample* sample = output.pSample;
        ComPtr<IMFMediaBuffer> contiguous;
        EncodedPacket packet;
        if (SUCCEEDED(sample->ConvertToContiguousBuffer(&contiguous))) {
            BYTE* data = nullptr;
            DWORD length = 0;
            if (SUCCEEDED(contiguous->Lock(&data, nullptr, &length))) {
                packet.data.assign(data, data + length);
                contiguous->Unlock();
            }
        }
        LONGLONG time = 0;
        sample->GetSampleTime(&time);
        packet.pts = (time * 9 + 500) / 1000; // 100 ns -> 90 kHz
        // Not every vendor's MFT sets CleanPoint on keyframes; the bitstream is authoritative.
        UINT32 cleanPoint = 0;
        sample->GetUINT32(MFSampleExtension_CleanPoint, &cleanPoint);
        packet.keyframe = cleanPoint != 0 || isRandomAccess(packet.data, config_.codec);
        if (providesSamples_) {
            sample->Release();
        }

        // This output finishes the oldest input: its texture can be overwritten now.
        if (!inFlight_.empty()) {
            releaseInput(inFlight_.front());
            inFlight_.pop_front();
        }
        if (headers_.empty() && packet.keyframe) {
            headers_ = extractParameterSets(packet.data, config_.codec);
        }
        if (!packet.data.empty()) {
            out.push_back(std::move(packet));
        }
    }

    void releaseAllInputs() {
        while (!inFlight_.empty()) {
            releaseInput(inFlight_.front());
            inFlight_.pop_front();
        }
    }

    bool fail(const char* message) {
        if (!failed_) {
            spdlog::error("{}: {}", name_, message);
        }
        failed_ = true;
        return false;
    }

    EncoderConfig config_;
    std::string name_ = "Hardware encoder";
    std::string mftName_;
    ComPtr<IMFActivate> activate_;
    ComPtr<IMFTransform> mft_;
    ComPtr<ICodecAPI> codecApi_;
    ComPtr<IMFMediaEventGenerator> events_;
    ComPtr<IMFDXGIDeviceManager> manager_;
    UINT resetToken_ = 0;
    std::deque<ID3D11Texture2D*> inFlight_;
    int needInput_ = 0;
    bool providesSamples_ = true;
    DWORD outputBufferSize_ = 0;
    bool streaming_ = false;
    bool drained_ = false;
    bool failed_ = false;
    bool mfStarted_ = false;
    bool lowPower_ = false;
    bool speedFirst_ = false;
    std::vector<uint8_t> headers_;
};

} // namespace

std::unique_ptr<VideoEncoder> createMfEncoder() { return std::make_unique<MfEncoder>(); }

} // namespace dk::encode
