#include "audio/audio_engine.h"

#include "capture/sources.h"
#include "common/clock.h"
#include "common/strings.h"
#include "output/encode_session.h"

#include <spdlog/spdlog.h>

#include <avrt.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <wrl/implements.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>

using Microsoft::WRL::ComPtr;

namespace dk::audio {

namespace {

// How far behind real time the mixer runs. Capture packets arrive up to ~30 ms after their timestamp
// (one device period plus scheduling); anything later than this is lost to the mix.
constexpr int64_t kLatencyFrames = kSampleRate * 60 / 1000;
constexpr int kMeterBlocks = 5; // 50 ms per "audio.levels" event

// Fader position (0..1) to linear gain. A cubic taper: the slider's middle sits around -18 dB, which
// tracks perceived loudness far better than a linear gain.
float taper(float position) {
    const float p = std::clamp(position, 0.0f, 1.0f);
    return p * p * p;
}

double toDb(double linear) { return linear > 1e-5 ? 20.0 * std::log10(linear) : -100.0; }
double round1(double v) { return std::round(v * 10.0) / 10.0; }

const char* stateName(WasapiCapture::State s) {
    switch (s) {
    case WasapiCapture::State::Running:
        return "running";
    case WasapiCapture::State::Unavailable:
        return "unavailable";
    default:
        return "starting";
    }
}

} // namespace

struct AudioEngine::Source {
    Source(std::string id_, std::string label, Flow flow, bool on) : id(std::move(id_)), baseLabel(std::move(label)), deviceFlow(flow) {
        enabled = on;
    }
    std::string id;
    std::string baseLabel;
    Flow deviceFlow;       // which device list "device" refers to
    std::wstring deviceId; // empty = system default (mutex_)
    std::atomic<bool> enabled{true};
    std::atomic<float> volume{1.0f};
    std::atomic<bool> muted{false};
    std::atomic<bool> active{false}; // enabled and has something to capture
    std::unique_ptr<WasapiCapture> capture; // mutex_

    std::mutex ringMutex; // capture thread writes, mixer reads
    TimelineRing ring;
    PacketPlacer placer;

    // Mixer thread only.
    std::vector<float> buffer = std::vector<float>(static_cast<size_t>(kTickFrames) * kChannels);
    float gain = 0.0f;
    float meterPeak = 0.0f;
    double meterSum = 0.0;
};

class AudioEngine::DeviceWatcher final
    : public Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
                                          IMMNotificationClient> {
public:
    explicit DeviceWatcher(std::atomic<bool>* flags) : flags_(flags) {}
    STDMETHOD(OnDefaultDeviceChanged)(EDataFlow flow, ERole role, LPCWSTR) override {
        if (role == eConsole) {
            flags_[flow == eCapture ? 0 : 1] = true;
        }
        return S_OK;
    }
    STDMETHOD(OnDeviceAdded)(LPCWSTR) override { return S_OK; }
    STDMETHOD(OnDeviceRemoved)(LPCWSTR) override { return S_OK; }
    STDMETHOD(OnDeviceStateChanged)(LPCWSTR, DWORD) override { return S_OK; }
    STDMETHOD(OnPropertyValueChanged)(LPCWSTR, const PROPERTYKEY) override { return S_OK; }

    ComPtr<IMMDeviceEnumerator> enumerator;

private:
    std::atomic<bool>* flags_;
};

AudioEngine::AudioEngine(EventSink sink) : sink_(std::move(sink)) {
    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    sources_.push_back(std::make_unique<Source>("desktop", "Desktop audio", Flow::Output, true));
    sources_.push_back(std::make_unique<Source>("app", "App audio", Flow::Output, false));
    sources_.push_back(std::make_unique<Source>("mic", "Microphone", Flow::Input, true));
    mix_.resize(static_cast<size_t>(kTickFrames) * kChannels);
}

AudioEngine::~AudioEngine() {
    stop();
    CloseHandle(stopEvent_);
}

int64_t AudioEngine::nowFrame() const noexcept { return frameOfHns(ticksToHns(clock::nowTicks())); }

AudioEngine::Source* AudioEngine::find(std::string_view id) {
    for (auto& s : sources_) {
        if (s->id == id) {
            return s.get();
        }
    }
    return nullptr;
}

void AudioEngine::start() {
    if (running()) {
        return;
    }
    originHns_ = ticksToHns(clock::nowTicks());
    {
        std::lock_guard lock(mutex_);
        captureActive_ = true;
        for (auto& s : sources_) {
            rebuildLocked(*s);
        }
    }
    auto watcher = Microsoft::WRL::Make<DeviceWatcher>(defaultChanged_);
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                   IID_PPV_ARGS(&watcher->enumerator))) &&
        SUCCEEDED(watcher->enumerator->RegisterEndpointNotificationCallback(watcher.Get()))) {
        watcher_ = watcher.Detach();
    }
    ResetEvent(stopEvent_);
    lastStateSignature_.clear();
    mixThread_ = std::thread([this] { mixLoop(); });
    spdlog::info("Audio engine started");
}

void AudioEngine::stop() {
    if (!running()) {
        return;
    }
    {
        std::lock_guard lock(recMutex_);
        attachments_.clear();
    }
    SetEvent(stopEvent_);
    mixThread_.join();
    if (watcher_) {
        watcher_->enumerator->UnregisterEndpointNotificationCallback(watcher_);
        watcher_->Release();
        watcher_ = nullptr;
    }
    std::lock_guard lock(mutex_);
    captureActive_ = false;
    for (auto& s : sources_) {
        s->capture.reset();
    }
    spdlog::info("Audio engine stopped");
}

CaptureTarget AudioEngine::targetLocked(const Source& s) const {
    CaptureTarget t;
    const bool appOn = sources_[1]->enabled && appPid_ != 0;
    if (s.id == "desktop") {
        if (appOn) {
            t.type = CaptureTarget::Type::ProcessExclude; // the app has its own track; don't record it twice
            t.pid = appPid_;
        } else {
            t.type = CaptureTarget::Type::OutputLoopback;
            t.deviceId = s.deviceId;
        }
    } else if (s.id == "app") {
        t.type = CaptureTarget::Type::ProcessInclude;
        t.pid = appPid_;
    } else {
        t.type = CaptureTarget::Type::Input;
        t.deviceId = s.deviceId;
    }
    return t;
}

void AudioEngine::rebuildLocked(Source& s) {
    s.capture.reset();
    const bool hasTarget = s.id != "app" || appPid_ != 0;
    s.active = s.enabled && hasTarget;
    if (!captureActive_ || !s.active) {
        return;
    }
    {
        std::lock_guard lock(s.ringMutex);
        s.placer.reset();
    }
    Source* src = &s;
    s.capture = std::make_unique<WasapiCapture>(targetLocked(s), [this, src](int64_t hns, const float* data, int frames) {
        const int64_t stamp = frameOfHns(hns);
        std::lock_guard lock(src->ringMutex);
        const auto p = src->placer.place(stamp, frames);
        if (p.adjust < 0) {
            src->ring.write(p.frame, data ? data + kChannels : nullptr, frames - 1);
        } else {
            src->ring.write(p.frame, data, frames);
            if (p.adjust > 0) { // repeat the last frame once
                src->ring.write(p.frame + frames, data ? data + static_cast<size_t>(frames - 1) * kChannels : nullptr, 1);
            }
        }
    });
}

std::string AudioEngine::labelLocked(const Source& s) const {
    if (s.id == "desktop" && sources_[1]->enabled && appPid_ != 0) {
        return "Other apps";
    }
    if (s.id == "app" && appPid_ != 0 && !appName_.empty()) {
        return "App audio (" + appName_ + ")";
    }
    return s.baseLabel;
}

nlohmann::json AudioEngine::stateLocked() const {
    nlohmann::json list = nlohmann::json::array();
    for (const auto& s : sources_) {
        nlohmann::json j{{"id", s->id},
                         {"label", labelLocked(*s)},
                         {"enabled", s->enabled.load()},
                         {"volume", s->volume.load()},
                         {"muted", s->muted.load()}};
        if (s->id != "app") {
            j["device"] = toUtf8(s->deviceId);
        }
        std::string state;
        std::string error;
        std::string deviceName;
        if (!s->enabled) {
            state = "off";
        } else if (s->id == "app" && appPid_ == 0) {
            state = "waiting";
            error = "Record a window or a game to capture its sound on its own track.";
        } else if (!captureActive_ || !s->capture) {
            state = "idle";
        } else {
            state = stateName(s->capture->state());
            error = s->capture->error();
            deviceName = s->capture->deviceName();
        }
        j["state"] = state;
        j["error"] = error;
        j["deviceName"] = deviceName;
        list.push_back(std::move(j));
    }
    return {{"running", captureActive_}, {"multitrack", multitrack_}, {"sources", std::move(list)}};
}

nlohmann::json AudioEngine::state() {
    std::lock_guard lock(mutex_);
    return stateLocked();
}

nlohmann::json AudioEngine::devices() {
    auto toJson = [](const std::vector<DeviceInfo>& list) {
        nlohmann::json a = nlohmann::json::array();
        for (const auto& d : list) {
            a.push_back({{"id", d.id}, {"name", d.name}, {"default", d.isDefault}});
        }
        return a;
    };
    return {{"inputs", toJson(enumerateDevices(Flow::Input))}, {"outputs", toJson(enumerateDevices(Flow::Output))}};
}

nlohmann::json AudioEngine::configure(const nlohmann::json& params) {
    std::lock_guard lock(mutex_);
    if (auto it = params.find("multitrack"); it != params.end()) {
        if (!it->is_boolean()) {
            throw std::invalid_argument("\"multitrack\" must be true or false");
        }
        multitrack_ = it->get<bool>();
    }
    if (auto it = params.find("source"); it != params.end()) {
        Source* s = it->is_string() ? find(it->get<std::string>()) : nullptr;
        if (!s) {
            throw std::invalid_argument("Unknown audio source");
        }
        if (auto v = params.find("volume"); v != params.end()) {
            if (!v->is_number() || v->get<double>() < 0.0 || v->get<double>() > 1.0) {
                throw std::invalid_argument("\"volume\" must be between 0 and 1");
            }
            s->volume = v->get<float>();
        }
        if (auto v = params.find("muted"); v != params.end()) {
            if (!v->is_boolean()) {
                throw std::invalid_argument("\"muted\" must be true or false");
            }
            s->muted = v->get<bool>();
        }
        bool rebuild = false;
        bool rebuildDesktop = false;
        if (auto v = params.find("enabled"); v != params.end()) {
            if (!v->is_boolean()) {
                throw std::invalid_argument("\"enabled\" must be true or false");
            }
            if (s->enabled != v->get<bool>()) {
                s->enabled = v->get<bool>();
                rebuild = true;
                rebuildDesktop = s->id == "app"; // desktop switches between "everything" and "other apps"
            }
        }
        if (auto v = params.find("device"); v != params.end()) {
            if (!v->is_string() || s->id == "app") {
                throw std::invalid_argument("\"device\" must be a device id (desktop and mic only)");
            }
            const std::wstring id = toWide(v->get<std::string>());
            if (id != s->deviceId) {
                s->deviceId = id;
                rebuild = true;
            }
        }
        if (rebuild) {
            rebuildLocked(*s);
        }
        if (rebuildDesktop) {
            rebuildLocked(*sources_[0]);
        }
    }
    return stateLocked();
}

void AudioEngine::setAppTarget(DWORD pid) {
    std::lock_guard lock(mutex_);
    if (pid == appPid_) {
        return;
    }
    appPid_ = pid;
    appName_ = pid ? capture::processNameForPid(pid) : std::string();
    if (sources_[1]->enabled) {
        spdlog::info("App audio follows {} (pid {})", appName_.empty() ? "nothing" : appName_, pid);
        rebuildLocked(*sources_[1]);
        rebuildLocked(*sources_[0]);
    }
}

std::vector<std::string> AudioEngine::prepareRecording(bool mixOnly) {
    std::lock_guard lock(mutex_);
    nextLayout_.clear();
    if (!captureActive_) {
        return {};
    }
    std::vector<std::string> names{"Mix"};
    if (multitrack_ && !mixOnly) {
        for (size_t i = 0; i < sources_.size(); ++i) {
            if (sources_[i]->active) {
                names.push_back(labelLocked(*sources_[i]));
                nextLayout_.push_back(i);
            }
        }
    }
    return names;
}

void AudioEngine::attachRecorder(output::EncodeSession* recorder, int64_t startTicks) {
    std::vector<size_t> layout;
    {
        std::lock_guard lock(mutex_);
        layout = nextLayout_;
    }
    std::lock_guard lock(recMutex_);
    if (!running() || !recorder || recorder->audioTrackCount() == 0) {
        return;
    }
    Attachment a;
    a.session = recorder;
    a.startFrame = frameOfHns(ticksToHns(startTicks));
    a.layout = std::move(layout);
    a.trackPtrs.assign(1 + a.layout.size(), nullptr);
    attachments_.push_back(std::move(a));
}

void AudioEngine::detachRecorder(output::EncodeSession* session, int64_t stopTicks) {
    int64_t stopFrame = 0;
    {
        std::lock_guard lock(recMutex_);
        auto it = std::find_if(attachments_.begin(), attachments_.end(),
                               [session](const Attachment& a) { return a.session == session; });
        if (it == attachments_.end()) {
            return;
        }
        stopFrame = it->stopFrame = frameOfHns(ticksToHns(stopTicks));
    }
    // Let the mixer reach the stop time so audio and video end together.
    const int64_t deadline = clock::nowTicks() + clock::frequency() * 3 / 10;
    while (running() && mixHead_.load() < stopFrame && clock::nowTicks() < deadline) {
        Sleep(5);
    }
    std::lock_guard lock(recMutex_);
    std::erase_if(attachments_, [session](const Attachment& a) { return a.session == session; });
}

void AudioEngine::mixLoop() {
    SetThreadDescription(GetCurrentThread(), L"dk-audio-mix");
    DWORD taskIndex = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer) {
        timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    }
    LARGE_INTEGER due;
    due.QuadPart = -100'000; // 10 ms
    SetWaitableTimer(timer, &due, 10, nullptr, nullptr, FALSE);

    int64_t head = nowFrame() - kLatencyFrames;
    mixHead_ = head;
    int64_t lastHousekeeping = clock::nowTicks();
    const HANDLE waits[2] = {stopEvent_, timer};
    while (WaitForMultipleObjects(2, waits, FALSE, 50) != WAIT_OBJECT_0) {
        const int64_t target = nowFrame() - kLatencyFrames;
        bool recording;
        {
            std::lock_guard lock(recMutex_);
            recording = !attachments_.empty();
        }
        if (!recording && target - head > kSampleRate * 2) {
            head = target - kTickFrames; // woke from sleep or a long stall: don't replay seconds of audio
        }
        while (head + kTickFrames <= target) {
            mixBlock(head);
            head += kTickFrames;
            mixHead_ = head;
        }
        if (clock::nowTicks() - lastHousekeeping > clock::frequency() / 2) {
            lastHousekeeping = clock::nowTicks();
            housekeeping();
        }
    }
    CloseHandle(timer);
    if (mmcss) {
        AvRevertMmThreadCharacteristics(mmcss);
    }
}

void AudioEngine::mixBlock(int64_t head) {
    std::fill(mix_.begin(), mix_.end(), 0.0f);
    constexpr size_t n = static_cast<size_t>(kTickFrames) * kChannels;
    for (auto& sp : sources_) {
        Source& s = *sp;
        {
            std::lock_guard lock(s.ringMutex);
            s.ring.read(head, s.buffer.data(), kTickFrames);
        }
        const float fader = taper(s.volume);
        const float target = (s.active && !s.muted) ? fader : 0.0f;
        // Ramp gain changes across the block: an instant jump clicks.
        float g = s.gain;
        const float step = (target - g) / kTickFrames;
        float peak = 0.0f;
        double sum = 0.0;
        for (size_t i = 0; i < n; i += 2) {
            g += step;
            for (size_t c = 0; c < 2; ++c) {
                const float x = s.buffer[i + c];
                const float metered = x * fader; // meters are post-fader, pre-mute
                peak = std::max(peak, std::abs(metered));
                sum += static_cast<double>(metered) * metered;
                const float y = x * g;
                s.buffer[i + c] = y;
                mix_[i + c] += y;
            }
        }
        s.gain = target;
        s.meterPeak = std::max(s.meterPeak, peak);
        s.meterSum += sum;
    }
    float peak = 0.0f;
    double sum = 0.0;
    for (float& v : mix_) {
        v = std::clamp(v, -1.0f, 1.0f);
        peak = std::max(peak, std::abs(v));
        sum += static_cast<double>(v) * v;
    }
    masterPeak_ = std::max(masterPeak_, peak);
    masterSum_ += sum;

    {
        std::lock_guard lock(recMutex_);
        for (auto& a : attachments_) {
            deliverLocked(a, head);
        }
    }
    if (++meterBlocks_ >= kMeterBlocks) {
        emitLevels();
        meterBlocks_ = 0;
    }
}

void AudioEngine::deliverLocked(Attachment& a, int64_t head) {
    int offset = 0;
    int count = kTickFrames;
    if (head < a.startFrame) {
        offset = static_cast<int>(std::min<int64_t>(a.startFrame - head, kTickFrames));
        count -= offset;
    }
    if (head + kTickFrames > a.stopFrame) {
        count = static_cast<int>(std::min<int64_t>(count, std::max<int64_t>(0, a.stopFrame - head - offset)));
    }
    if (count <= 0) {
        return;
    }
    const size_t skip = static_cast<size_t>(offset) * kChannels;
    a.trackPtrs[0] = mix_.data() + skip;
    for (size_t k = 0; k < a.layout.size(); ++k) {
        a.trackPtrs[k + 1] = sources_[a.layout[k]]->buffer.data() + skip;
    }
    a.session->writeAudio(head + offset - a.startFrame, a.trackPtrs.data(), a.trackPtrs.size(), count);
}

void AudioEngine::emitLevels() {
    const double samples = static_cast<double>(kTickFrames) * kChannels * kMeterBlocks;
    if (metersEnabled_ && sink_) {
        nlohmann::json list = nlohmann::json::array();
        for (auto& s : sources_) {
            if (s->active) {
                list.push_back({{"id", s->id},
                                {"peak", round1(toDb(s->meterPeak))},
                                {"rms", round1(toDb(std::sqrt(s->meterSum / samples)))}});
            }
        }
        sink_("audio.levels", {{"master", {{"peak", round1(toDb(masterPeak_))}, {"rms", round1(toDb(std::sqrt(masterSum_ / samples)))}}},
                               {"sources", std::move(list)}});
    }
    for (auto& s : sources_) {
        s->meterPeak = 0.0f;
        s->meterSum = 0.0;
    }
    masterPeak_ = 0.0f;
    masterSum_ = 0.0;
}

void AudioEngine::housekeeping() {
    // Never block the mixer behind a configuration change; try again next time.
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock.owns_lock()) {
        return;
    }
    for (int f = 0; f < 2; ++f) {
        if (defaultChanged_[f].exchange(false)) {
            const Flow flow = f == 0 ? Flow::Input : Flow::Output;
            for (auto& s : sources_) {
                if (s->capture && s->capture->target().followsDefault(flow)) {
                    spdlog::info("Default {} device changed; reopening {}", f == 0 ? "input" : "output", s->id);
                    s->capture->restart();
                }
            }
        }
    }
    // Tell the UI when a source starts, fails or switches device.
    auto state = stateLocked();
    std::string signature;
    for (const auto& s : state["sources"]) {
        signature += s["state"].get<std::string>() + '|' + s["deviceName"].get<std::string>() + '|' +
                     s["error"].get<std::string>() + ';';
    }
    if (signature != lastStateSignature_) {
        lastStateSignature_ = std::move(signature);
        lock.unlock();
        if (sink_) {
            sink_("audio.changed", state);
        }
    }
}

} // namespace dk::audio
