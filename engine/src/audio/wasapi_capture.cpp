#include "audio/wasapi_capture.h"

#include "audio/timeline.h"
#include "capture/sources.h"
#include "common/clock.h"
#include "common/strings.h"

#include <spdlog/spdlog.h>

#include <audioclient.h>
#include <avrt.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <wrl/implements.h>

#include <initguid.h> // PKEY_Device_FriendlyName (selectany, safe to define here)
#include <functiondiscoverykeys_devpkey.h>

using Microsoft::WRL::ComPtr;

namespace dk::audio {

namespace {

// Process loopback activation (audioclientactivationparams.h). The SDK header gates these behind a newer
// NTDDI than the engine targets, but the API ships in Windows 10 2004 (build 19041), our minimum.
enum DkLoopbackMode : int { kIncludeTree = 0, kExcludeTree = 1 };
struct DkProcessLoopbackParams {
    DWORD targetProcessId;
    DkLoopbackMode mode;
};
enum DkActivationType : int { kActivationDefault = 0, kActivationProcessLoopback = 1 };
struct DkActivationParams {
    DkActivationType type;
    DkProcessLoopbackParams processLoopback;
};
constexpr wchar_t kProcessLoopbackDevice[] = L"VAD\\Process_Loopback";

constexpr REFERENCE_TIME kBufferHns = 1'000'000; // 100 ms of device buffer
constexpr DWORD kRetryMs = 3000;

WAVEFORMATEXTENSIBLE floatStereo48k() {
    WAVEFORMATEXTENSIBLE f{};
    f.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    f.Format.nChannels = kChannels;
    f.Format.nSamplesPerSec = kSampleRate;
    f.Format.wBitsPerSample = 32;
    f.Format.nBlockAlign = kChannels * 4;
    f.Format.nAvgBytesPerSec = kSampleRate * f.Format.nBlockAlign;
    f.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    f.Samples.wValidBitsPerSample = 32;
    f.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    f.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
    return f;
}

WAVEFORMATEX pcm16Stereo48k() {
    WAVEFORMATEX f{};
    f.wFormatTag = WAVE_FORMAT_PCM;
    f.nChannels = kChannels;
    f.nSamplesPerSec = kSampleRate;
    f.wBitsPerSample = 16;
    f.nBlockAlign = kChannels * 2;
    f.nAvgBytesPerSec = kSampleRate * f.nBlockAlign;
    return f;
}

std::string friendlyName(IMMDevice* device) {
    ComPtr<IPropertyStore> props;
    PROPVARIANT value;
    PropVariantInit(&value);
    std::string name;
    if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &props)) &&
        SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &value)) && value.vt == VT_LPWSTR) {
        name = toUtf8(value.pwszVal);
    }
    PropVariantClear(&value);
    return name;
}

std::string deviceId(IMMDevice* device) {
    LPWSTR id = nullptr;
    std::string result;
    if (SUCCEEDED(device->GetId(&id))) {
        result = toUtf8(id);
        CoTaskMemFree(id);
    }
    return result;
}

// Completion handler for ActivateAudioInterfaceAsync. Agile (FtmBase): Windows calls it on its own thread.
class ActivationHandler final
    : public Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
                                          Microsoft::WRL::FtmBase, IActivateAudioInterfaceCompletionHandler> {
public:
    ActivationHandler() { done_ = CreateEventW(nullptr, TRUE, FALSE, nullptr); }
    ~ActivationHandler() override { CloseHandle(done_); }

    STDMETHOD(ActivateCompleted)(IActivateAudioInterfaceAsyncOperation* operation) override {
        HRESULT activateResult = E_FAIL;
        ComPtr<IUnknown> unknown;
        result_ = operation->GetActivateResult(&activateResult, &unknown);
        if (SUCCEEDED(result_)) {
            result_ = activateResult;
        }
        if (SUCCEEDED(result_)) {
            result_ = unknown.As(&client_);
        }
        SetEvent(done_);
        return S_OK;
    }

    HANDLE done() const noexcept { return done_; }
    HRESULT result() const noexcept { return result_; }
    ComPtr<IAudioClient> client() const { return client_; }

private:
    HANDLE done_ = nullptr;
    HRESULT result_ = E_FAIL;
    ComPtr<IAudioClient> client_;
};

} // namespace

int64_t ticksToHns(int64_t ticks) noexcept { return clock::ticksToNs(ticks, clock::frequency()) / 100; }

std::vector<DeviceInfo> enumerateDevices(Flow flow) {
    std::vector<DeviceInfo> devices;
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)))) {
        return devices;
    }
    const EDataFlow dataFlow = flow == Flow::Input ? eCapture : eRender;
    std::string defaultId;
    ComPtr<IMMDevice> defaultDevice;
    if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(dataFlow, eConsole, &defaultDevice))) {
        defaultId = deviceId(defaultDevice.Get());
    }
    ComPtr<IMMDeviceCollection> collection;
    UINT count = 0;
    if (FAILED(enumerator->EnumAudioEndpoints(dataFlow, DEVICE_STATE_ACTIVE, &collection)) ||
        FAILED(collection->GetCount(&count))) {
        return devices;
    }
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> device;
        if (SUCCEEDED(collection->Item(i, &device))) {
            DeviceInfo info;
            info.id = deviceId(device.Get());
            info.name = friendlyName(device.Get());
            info.isDefault = info.id == defaultId;
            devices.push_back(std::move(info));
        }
    }
    return devices;
}

struct WasapiCapture::Opened {
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> capture;
    bool int16 = false; // the client only accepted 16-bit PCM; converted here
};

WasapiCapture::WasapiCapture(CaptureTarget target, Sink sink) : target_(std::move(target)), sink_(std::move(sink)) {
    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    restartEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    thread_ = std::thread([this] { run(); });
}

WasapiCapture::~WasapiCapture() {
    SetEvent(stopEvent_);
    if (thread_.joinable()) {
        thread_.join();
    }
    CloseHandle(stopEvent_);
    CloseHandle(restartEvent_);
}

void WasapiCapture::restart() { SetEvent(restartEvent_); }

std::string WasapiCapture::deviceName() const {
    std::lock_guard lock(statusMutex_);
    return deviceName_;
}

std::string WasapiCapture::error() const {
    std::lock_guard lock(statusMutex_);
    return error_;
}

void WasapiCapture::setStatus(State state, std::string error, std::string name) {
    {
        std::lock_guard lock(statusMutex_);
        if (!error.empty() && error != error_) {
            spdlog::warn("Audio capture: {}", error);
        }
        error_ = std::move(error);
        if (!name.empty()) {
            deviceName_ = std::move(name);
        }
    }
    state_ = state;
}

bool WasapiCapture::open(Opened& opened, std::string& error) {
    using Type = CaptureTarget::Type;
    const bool isInput = target_.type == Type::Input;
    const bool isProcess = target_.type == Type::ProcessInclude || target_.type == Type::ProcessExclude;
    std::string name;
    HRESULT hr = S_OK;

    if (!isProcess) {
        ComPtr<IMMDeviceEnumerator> enumerator;
        ComPtr<IMMDevice> device;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)))) {
            error = "Windows audio isn't available.";
            return false;
        }
        if (target_.deviceId.empty()) {
            hr = enumerator->GetDefaultAudioEndpoint(isInput ? eCapture : eRender, eConsole, &device);
            if (FAILED(hr)) {
                error = isInput ? "No microphone is connected." : "No audio output device is connected.";
                return false;
            }
        } else {
            DWORD state = 0;
            hr = enumerator->GetDevice(target_.deviceId.c_str(), &device);
            if (FAILED(hr) || FAILED(device->GetState(&state)) || state != DEVICE_STATE_ACTIVE) {
                error = "The selected audio device isn't connected.";
                return false;
            }
        }
        name = friendlyName(device.Get());
        if (FAILED(hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &opened.client))) {
            error = "Could not open " + name + ".";
            return false;
        }
    } else {
        DkActivationParams params{};
        params.type = kActivationProcessLoopback;
        params.processLoopback.targetProcessId = target_.pid;
        params.processLoopback.mode = target_.type == Type::ProcessInclude ? kIncludeTree : kExcludeTree;
        PROPVARIANT activateParams;
        PropVariantInit(&activateParams);
        activateParams.vt = VT_BLOB;
        activateParams.blob.cbSize = sizeof(params);
        activateParams.blob.pBlobData = reinterpret_cast<BYTE*>(&params);

        auto handler = Microsoft::WRL::Make<ActivationHandler>();
        ComPtr<IActivateAudioInterfaceAsyncOperation> operation;
        hr = ActivateAudioInterfaceAsync(kProcessLoopbackDevice, __uuidof(IAudioClient), &activateParams,
                                         handler.Get(), &operation);
        if (SUCCEEDED(hr) && WaitForSingleObject(handler->done(), 5000) != WAIT_OBJECT_0) {
            hr = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        } else if (SUCCEEDED(hr)) {
            hr = handler->result();
        }
        if (FAILED(hr)) {
            error = "Per-app audio isn't available on this version of Windows (needs Windows 10 2004 or later).";
            spdlog::warn("Process loopback activation failed (hr=0x{:08X})", static_cast<unsigned>(hr));
            return false;
        }
        opened.client = handler->client();
        name = capture::processNameForPid(target_.pid);
        if (target_.type == Type::ProcessExclude) {
            name = "All apps except " + name;
        }
    }

    // Windows converts from the device's format (any rate, channel count or sample type) to ours.
    DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                  AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    if (!isInput) {
        flags |= AUDCLNT_STREAMFLAGS_LOOPBACK;
    }
    const auto format = floatStereo48k();
    hr = opened.client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, kBufferHns, 0, &format.Format, nullptr);
    if (FAILED(hr) && isProcess) {
        // The process loopback device accepts plain PCM on some builds only.
        const auto pcm = pcm16Stereo48k();
        hr = opened.client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, kBufferHns, 0, &pcm, nullptr);
        opened.int16 = SUCCEEDED(hr);
    }
    if (FAILED(hr)) {
        if (hr == E_ACCESSDENIED && isInput) {
            error = "Windows privacy settings block microphone access for desktop apps.";
        } else if (hr == AUDCLNT_E_DEVICE_IN_USE) {
            error = name + " is in exclusive use by another app.";
        } else {
            error = "Could not start " + name + ".";
            spdlog::warn("IAudioClient::Initialize failed for '{}' (hr=0x{:08X})", name, static_cast<unsigned>(hr));
        }
        return false;
    }
    if (FAILED(opened.client->GetService(IID_PPV_ARGS(&opened.capture)))) {
        error = "Could not start " + name + ".";
        return false;
    }
    setStatus(State::Starting, {}, name);
    return true;
}

void WasapiCapture::run() {
    SetThreadDescription(GetCurrentThread(), L"dk-audio-capture");
    const HRESULT coInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    DWORD taskIndex = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
    HANDLE audioEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    std::vector<float> converted;
    struct Packet {
        std::vector<float> data;
        int frames = 0;
        bool silent = false;
    };
    std::vector<Packet> pending;
    int64_t pendingFrames = 0;
    const bool deviceTiming = target_.type == CaptureTarget::Type::Input;

    bool stopping = false;
    while (!stopping) {
        Opened opened;
        std::string error;
        if (!open(opened, error)) {
            setStatus(State::Unavailable, error);
            const HANDLE waits[2] = {stopEvent_, restartEvent_};
            stopping = WaitForMultipleObjects(2, waits, FALSE, kRetryMs) == WAIT_OBJECT_0;
            continue;
        }
        opened.client->SetEventHandle(audioEvent);
        if (FAILED(opened.client->Start())) {
            setStatus(State::Unavailable, "Could not start audio capture.");
            const HANDLE waits[2] = {stopEvent_, restartEvent_};
            stopping = WaitForMultipleObjects(2, waits, FALSE, kRetryMs) == WAIT_OBJECT_0;
            continue;
        }
        setStatus(State::Running, {});

        bool reopen = false;
        while (!stopping && !reopen) {
            const HANDLE waits[3] = {audioEvent, stopEvent_, restartEvent_};
            // Loopback raises no events while nothing plays; the timeout keeps stop/restart responsive.
            const DWORD wait = WaitForMultipleObjects(3, waits, FALSE, 200);
            if (wait == WAIT_OBJECT_0 + 1) {
                stopping = true;
                break;
            }
            if (wait == WAIT_OBJECT_0 + 2) {
                reopen = true;
                break;
            }
            // Timing. A microphone's QPC timestamps mark when its samples were captured: exact, so they are
            // used as is. Loopback timestamps follow the output device's playback position instead, which
            // runs tens of milliseconds behind the mix (78 ms on the reference laptop, measured with
            // bench/av-sync.ps1), so desktop and app audio would land late against the video. For those,
            // the packets of each wake-up are stamped backwards from the moment they arrived, which is
            // right after Windows mixed them. The timeline's packet placer smooths out scheduling jitter.
            pending.clear();
            pendingFrames = 0;
            for (;;) {
                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD bufferFlags = 0;
                UINT64 devicePosition = 0;
                UINT64 qpcPosition = 0;
                const HRESULT hr =
                    opened.capture->GetBuffer(&data, &frames, &bufferFlags, &devicePosition, &qpcPosition);
                if (hr == AUDCLNT_S_BUFFER_EMPTY) {
                    break;
                }
                if (FAILED(hr)) {
                    setStatus(State::Unavailable, hr == AUDCLNT_E_DEVICE_INVALIDATED
                                                      ? "The audio device was disconnected."
                                                      : "Audio capture stopped unexpectedly.");
                    reopen = true;
                    break;
                }
                const float* samples = nullptr;
                if (!(bufferFlags & AUDCLNT_BUFFERFLAGS_SILENT) && frames > 0) {
                    if (opened.int16) {
                        converted.resize(static_cast<size_t>(frames) * kChannels);
                        const auto* pcm = reinterpret_cast<const int16_t*>(data);
                        for (size_t i = 0; i < converted.size(); ++i) {
                            converted[i] = pcm[i] / 32768.0f;
                        }
                        samples = converted.data();
                    } else {
                        samples = reinterpret_cast<const float*>(data);
                    }
                }
                if (frames > 0) {
                    if (deviceTiming) {
                        int64_t hns = static_cast<int64_t>(qpcPosition);
                        if (hns == 0 || (bufferFlags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR)) {
                            hns = ticksToHns(clock::nowTicks()) - static_cast<int64_t>(frames) * 10'000'000 / kSampleRate;
                        }
                        sink_(hns, samples, static_cast<int>(frames));
                    } else {
                        // Copy out; stamped once the whole backlog of this wake-up is known.
                        Packet p;
                        p.frames = static_cast<int>(frames);
                        p.silent = samples == nullptr;
                        if (samples) {
                            p.data.assign(samples, samples + static_cast<size_t>(frames) * kChannels);
                        }
                        pendingFrames += frames;
                        pending.push_back(std::move(p));
                    }
                }
                opened.capture->ReleaseBuffer(frames);
            }
            if (!pending.empty()) {
                // The last packet ended about now; earlier ones back to back before it.
                int64_t hns = ticksToHns(clock::nowTicks()) - pendingFrames * 10'000'000 / kSampleRate;
                for (const auto& p : pending) {
                    sink_(hns, p.silent ? nullptr : p.data.data(), p.frames);
                    hns += static_cast<int64_t>(p.frames) * 10'000'000 / kSampleRate;
                }
            }
        }
        opened.client->Stop();
        if (reopen && !stopping && state_ == State::Unavailable) {
            // Device gone: give Windows a moment to settle on a new default before reopening.
            stopping = WaitForSingleObject(stopEvent_, 500) == WAIT_OBJECT_0;
        }
    }

    CloseHandle(audioEvent);
    if (mmcss) {
        AvRevertMmThreadCharacteristics(mmcss);
    }
    if (SUCCEEDED(coInit)) {
        CoUninitialize();
    }
}

} // namespace dk::audio
