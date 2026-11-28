#include "video/video_pipeline.h"

#include "capture/game_detector.h"
#include "capture/sources.h"
#include "common/clock.h"
#include "common/frame_pacer.h"
#include "common/strings.h"
#include "audio/audio_engine.h"
#include "platform/memory_probe.h"
#include "video/geometry.h"
#include "video/video_processor.h"

#include <spdlog/spdlog.h>

#include <objbase.h>

#include <algorithm>

using Microsoft::WRL::ComPtr;

namespace dk::video {

std::optional<CaptureMode> captureModeFromString(std::string_view text) noexcept {
    if (text == "screen") {
        return CaptureMode::Screen;
    }
    if (text == "window") {
        return CaptureMode::Window;
    }
    if (text == "region") {
        return CaptureMode::Region;
    }
    if (text == "game") {
        return CaptureMode::Game;
    }
    return std::nullopt;
}

const char* toString(CaptureMode mode) noexcept {
    switch (mode) {
    case CaptureMode::Window:
        return "window";
    case CaptureMode::Region:
        return "region";
    case CaptureMode::Game:
        return "game";
    case CaptureMode::Screen:
    default:
        return "screen";
    }
}

VideoPipeline::VideoPipeline(EventSink sink) : sink_(std::move(sink)) {
    wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
}

VideoPipeline::~VideoPipeline() {
    stop();
    {
        std::lock_guard lock(finishersMutex_);
        for (auto& f : finishers_) {
            if (f.thread.joinable()) {
                f.thread.join();
            }
        }
    }
    CloseHandle(wake_);
}

bool VideoPipeline::start(const Settings& settings, std::string& error) {
    stop();
    settings_ = settings;
    if (!capture::WgcCapture::isSupported()) {
        error = "Screen capture isn't supported on this version of Windows.";
        return false;
    }
    const HRESULT hr = gpu::createD3D11Device(settings.adapter, gpu_);
    if (FAILED(hr)) {
        error = "Could not open the GPU for capture.";
        return false;
    }
    {
        ComPtr<IDXGIDevice> dxgiDevice;
        ComPtr<IDXGIAdapter> adapter;
        if (SUCCEEDED(gpu_.device.As(&dxgiDevice)) && SUCCEEDED(dxgiDevice->GetAdapter(&adapter))) {
            adapter.As(&adapter_);
        }
    }
    stop_ = false;
    deviceLost_ = false;
    lastStatsTicks_ = clock::nowTicks();
    {
        std::lock_guard lock(captureMutex_);
        std::string captureError;
        if (!applyCaptureLocked(captureError)) {
            spdlog::warn("Initial capture target failed: {}", captureError);
        }
    }
    {
        auto compositor = std::make_unique<Compositor>();
        std::string sceneError;
        if (compositor->init(gpu_.device.Get(), gpu_.context.Get(), settings.width, settings.height, sceneError)) {
            compositor->setCameraErrorSink([this](const std::string& device, const std::string& error) {
                if (sink_) {
                    sink_("camera.error", {{"device", device}, {"error", error}});
                }
            });
            const auto layers = compositor->setScene(scene_);
            compositor_ = std::move(compositor);
            if (sink_) {
                sink_("scene.loaded", {{"layers", Compositor::toJson(layers)}});
            }
        } else {
            spdlog::warn("Scene compositor unavailable, capture only: {}", sceneError);
        }
    }
    thread_ = std::thread([this] { renderLoop(); });
    gameThread_ = std::thread([this] { gameLoop(); });
    spdlog::info("Video pipeline started on '{}' at {}x{} @ {} fps", settings.adapterName, settings.width,
                 settings.height, settings.fps);
    logMemory("pipeline started");
    return true;
}

void VideoPipeline::logMemory(const char* stage, bool periodic) {
    const auto m = platform::sampleMemory(adapter_.Get());
    spdlog::log(periodic ? spdlog::level::debug : spdlog::level::info,
                "Memory [{}]: private {:.0f} MB, working set {:.0f} MB, GPU local {:.0f} MB, GPU non-local {:.0f} MB",
                stage, m.privateMB, m.workingSetMB, m.gpuLocalMB, m.gpuNonLocalMB);
}

void VideoPipeline::stop() {
    if (!thread_.joinable()) {
        return;
    }
    if (recording()) {
        stopRecording();
    }
    stopReplay();
    stopSession();
    stopStream();
    stop_ = true;
    SetEvent(wake_);
    thread_.join();
    if (gameThread_.joinable()) {
        gameThread_.join();
    }
    {
        std::lock_guard lock(previewMutex_);
        preview_.reset();
    }
    compositor_.reset();
    {
        std::lock_guard lock(captureMutex_);
        capture_.reset();
        targetName_.clear();
    }
    gpu_ = {};
    adapter_.Reset();
    spdlog::info("Video pipeline stopped");
    platform::releaseIdleMemory(nullptr);
    const auto m = platform::sampleMemory();
    spdlog::info("Memory [pipeline stopped]: private {:.0f} MB, working set {:.0f} MB", m.privateMB, m.workingSetMB);
}

void VideoPipeline::setExcludedProcesses(std::vector<DWORD> pids) {
    std::lock_guard lock(captureMutex_);
    excluded_ = std::move(pids);
}

bool VideoPipeline::setCapture(const CaptureRequest& request, std::string& error) {
    std::lock_guard lock(captureMutex_);
    request_ = request;
    if (!running()) {
        return true; // applied when the pipeline starts
    }
    return applyCaptureLocked(error);
}

bool VideoPipeline::applyCaptureLocked(std::string& error) {
    if (capture_) {
        capture_->stop();
    }
    capture_ = std::make_unique<capture::WgcCapture>();
    capture::WgcCapture::Options options;
    options.maxFps = settings_.fps;
    options.cursor = cursor_;
    targetPid_ = 0;

    switch (request_.mode) {
    case CaptureMode::Screen:
    case CaptureMode::Region: {
        auto monitor = request_.monitorId.empty() ? capture::primaryMonitor() : capture::findMonitor(request_.monitorId);
        if (!monitor) {
            error = "That display isn't connected.";
            capture_.reset();
            return false;
        }
        if (!capture_->startMonitor(gpu_.device.Get(), monitor->handle, options, error)) {
            capture_.reset();
            return false;
        }
        targetName_ = monitor->name;
        break;
    }
    case CaptureMode::Window: {
        if (!request_.window || !IsWindow(request_.window)) {
            error = "That window is no longer open.";
            capture_.reset();
            return false;
        }
        if (!capture_->startWindow(gpu_.device.Get(), request_.window, options, error)) {
            capture_.reset();
            return false;
        }
        wchar_t title[256]{};
        GetWindowTextW(request_.window, title, 256);
        targetName_ = toUtf8(title);
        GetWindowThreadProcessId(request_.window, &targetPid_);
        break;
    }
    case CaptureMode::Game: {
        // The game thread attaches to the fullscreen foreground app when one appears.
        capture_.reset();
        targetName_.clear();
        HWND game = capture::findFullscreenForegroundWindow(excluded_);
        if (game) {
            capture_ = std::make_unique<capture::WgcCapture>();
            if (capture_->startWindow(gpu_.device.Get(), game, options, error)) {
                GetWindowThreadProcessId(game, &targetPid_);
                targetName_ = capture::processNameForPid(targetPid_);
            } else {
                capture_.reset();
            }
        }
        error.clear();
        break;
    }
    }
    return true;
}

nlohmann::json VideoPipeline::captureInfo() {
    std::lock_guard lock(captureMutex_);
    std::string state = "idle";
    if (capture_ && !capture_->closed()) {
        state = "live";
    } else if (request_.mode == CaptureMode::Game) {
        state = "waiting";
    } else if (capture_) {
        state = "lost";
    }
    return {{"mode", toString(request_.mode)}, {"target", targetName_}, {"state", state}};
}

DWORD VideoPipeline::capturePid() {
    std::lock_guard lock(captureMutex_);
    return capture_ && !capture_->closed() ? targetPid_ : 0;
}

HANDLE VideoPipeline::attachPreview(uint32_t width, uint32_t height, float scale, std::string& error) {
    if (!running()) {
        error = "The video pipeline isn't running.";
        return nullptr;
    }
    auto presenter = std::make_unique<PreviewPresenter>();
    if (FAILED(presenter->create(gpu_.device.Get(), width, height, scale))) {
        error = "Could not create the preview surface.";
        return nullptr;
    }
    std::lock_guard lock(previewMutex_);
    preview_ = std::move(presenter);
    return preview_->surfaceHandle();
}

void VideoPipeline::resizePreview(uint32_t width, uint32_t height, float scale) {
    std::lock_guard lock(previewMutex_);
    if (preview_) {
        preview_->requestResize(width, height, scale);
    }
}

void VideoPipeline::detachPreview() {
    std::lock_guard lock(previewMutex_);
    preview_.reset();
}

bool VideoPipeline::previewAttached() {
    std::lock_guard lock(previewMutex_);
    return preview_ != nullptr;
}

bool VideoPipeline::ensureSession(encode::Codec codec, encode::Quality quality, audio::AudioEngine* audio,
                                  std::string& error) {
    if (!running()) {
        error = "The video pipeline isn't running.";
        return false;
    }
    {
        std::lock_guard lock(sessionMutex_);
        if (sessionStarting_) {
            error = "The encoder is starting; try again in a moment.";
            return false;
        }
        if (session_) {
            const auto& c = session_->config();
            if ((c.codec == codec && c.quality == quality) || recording_) {
                return true; // shared as it is (a recording in progress keeps its settings)
            }
        }
    }
    if (session_) {
        // Only the replay buffer uses it: restart with the new settings (the buffer starts over).
        spdlog::info("Restarting the encoder with new settings");
        stopSession();
    }
    {
        std::lock_guard lock(sessionMutex_);
        sessionStarting_ = true;
    }
    // Opening a hardware encoder can take hundreds of milliseconds. Do it without holding sessionMutex_,
    // so the render thread (preview) never stalls.
    struct ClearStarting {
        bool& flag;
        std::mutex& m;
        ~ClearStarting() {
            std::lock_guard lock(m);
            flag = false;
        }
    } clearStarting{sessionStarting_, sessionMutex_};

    auto session = std::make_unique<output::EncodeSession>();
    output::EncodeSession::Params params;
    params.encoder.width = settings_.width;
    params.encoder.height = settings_.height;
    params.encoder.fps = settings_.fps;
    params.encoder.codec = codec;
    params.encoder.quality = quality;
    params.vendorId = settings_.vendorId;
    if (audio) {
        params.audioTracks = audio->prepareRecording();
    }
    if (!session->start(gpu_.device.Get(), params, error)) {
        return false;
    }
    logMemory("encoder opened");
    output::EncodeSession* raw = session.get();
    int64_t startTicks = 0;
    {
        std::lock_guard lock(sessionMutex_);
        sessionStartTicks_ = startTicks = clock::nowTicks();
        lastSessionIndex_ = -1;
        session_ = std::move(session);
        sessionAudio_ = audio;
    }
    // Audio pts 0 is the same QPC instant as video pts 0. The session stays alive until stopSession(),
    // which detaches audio first.
    spdlog::info("Session clock: pts 0 = QPC {} (frequency {})", startTicks, clock::frequency());
    if (audio) {
        audio->attachRecorder(raw, startTicks);
    }
    return true;
}

void VideoPipeline::stopSession() {
    std::unique_ptr<output::EncodeSession> session;
    audio::AudioEngine* audio = nullptr;
    {
        std::lock_guard lock(sessionMutex_);
        session = std::move(session_);
        audio = sessionAudio_;
        sessionAudio_ = nullptr;
    }
    if (!session) {
        return;
    }
    if (audio) {
        audio->detachRecorder(session.get(), clock::nowTicks()); // waits ~70 ms for the mixer to get here
    }
    session->stop(); // sinks receive the last packets
    session.reset();
    // Hand the encoder's freed driver memory back to the system. On integrated GPUs it is system RAM.
    platform::releaseIdleMemory(gpu_.device.Get());
    logMemory("encoder closed");
}

bool VideoPipeline::startRecording(const RecordOptions& options, std::string& error) {
    {
        std::lock_guard lock(sessionMutex_);
        if (recording_) {
            error = "Already recording.";
            return false;
        }
    }
    std::error_code ec;
    std::filesystem::create_directories(options.path.parent_path(), ec);
    if (!ensureSession(options.codec, options.quality, options.audio, error)) {
        return false;
    }

    bool encoderUnused = false;
    {
        std::lock_guard lock(sessionMutex_);
        output::EncodeSession* session = session_.get();
        auto recording = std::make_shared<output::FileRecording>(
            options.path, session->config(), session->audioStreams(), [session] { return session->videoHeaders(); });
        // The recording starts with the next frame the render thread hands over, forced to be a keyframe.
        const int64_t startPts = (lastSessionIndex_ + 1) * session->frameDuration90k();
        if (recording->start(startPts, error)) {
            session->requestKeyframeAt(startPts);
            session->addSink(recording);
            recordingDroppedBase_ = session->dropped();
            recordingLaggedBase_ = session->lagged();
            recording_ = std::move(recording);
            return true;
        }
        encoderUnused = !replay_;
    }
    if (encoderUnused) {
        stopSession(); // it was opened just for this recording
    }
    return false;
}

nlohmann::json VideoPipeline::stopRecording() {
    std::shared_ptr<output::FileRecording> recording;
    output::EncodeSession* session = nullptr;
    bool shared = false;
    int64_t stopVideo = 0;
    int64_t stopAudio = 0;
    {
        std::lock_guard lock(sessionMutex_);
        recording = recording_;
        session = session_.get();
        if (!recording || !session) {
            return {{"recording", false}};
        }
        shared = replay_ != nullptr;
        // Frames the render thread has handed over so far belong to the recording; audio up to now.
        stopVideo = (lastSessionIndex_ + 1) * session->frameDuration90k();
        stopAudio = clock::ticksToNs(clock::nowTicks() - sessionStartTicks_, clock::frequency()) * 48 / 1'000'000;
    }
    recording->setStop(stopVideo, stopAudio);
    uint64_t dropped = session->dropped() - recordingDroppedBase_;
    uint64_t lagged = session->lagged() - recordingLaggedBase_;
    if (shared) {
        // The replay buffer keeps the encoder running: wait until it has delivered everything up to the
        // stop (the encoder's in-flight frames, and ~60 ms of audio mixing latency), then let go.
        const int64_t deadline = clock::nowTicks() + clock::frequency() / 2;
        while (clock::nowTicks() < deadline &&
               (session->lastVideoPts() < stopVideo - session->frameDuration90k() ||
                (session->audioStreams().size() && session->audioEnd() < stopAudio))) {
            Sleep(5);
        }
        session->removeSink(recording.get());
        std::lock_guard lock(sessionMutex_);
        recording_.reset();
    } else {
        {
            std::lock_guard lock(sessionMutex_);
            recording_.reset();
        }
        stopSession(); // flushes the encoder into the recording
    }

    auto result = recording->finish();
    result.dropped = dropped;
    result.lagged = lagged;
    spdlog::info("Recording stopped: {} frames, {} dropped, {} lagged, {:.1f} MB, {:.1f} s", result.frames,
                 result.dropped, result.lagged, result.bytes / 1048576.0, result.seconds);
    nlohmann::json summary{{"path", toUtf8(result.finalPath.wstring())},
                           {"frames", result.frames},
                           {"dropped", result.dropped},
                           {"lagged", result.lagged},
                           {"megabytes", result.bytes / 1048576.0},
                           {"seconds", result.seconds},
                           {"ok", result.ok},
                           {"error", result.error}};
    finishRecording(std::move(result));
    return summary;
}

bool VideoPipeline::startReplay(const ReplayOptions& options, std::string& error) {
    if (!ensureSession(options.codec, options.quality, options.audio, error)) {
        return false;
    }
    std::shared_ptr<output::ReplayBuffer> old;
    {
        std::lock_guard lock(sessionMutex_);
        if (replay_ && replay_->seconds() == options.seconds) {
            return true;
        }
        old = std::move(replay_);
        replay_ = std::make_shared<output::ReplayBuffer>(options.seconds, session_->audioTrackCount());
        session_->addSink(replay_);
        if (old) {
            session_->removeSink(old.get());
        }
    }
    spdlog::info("Replay buffer on: last {} s", options.seconds);
    return true;
}

void VideoPipeline::stopReplay() {
    std::shared_ptr<output::ReplayBuffer> replay;
    bool sessionUnused = false;
    {
        std::lock_guard lock(sessionMutex_);
        replay = std::move(replay_);
        if (!replay) {
            return;
        }
        if (session_) {
            session_->removeSink(replay.get());
        }
        sessionUnused = !recording_;
    }
    if (sessionUnused) {
        stopSession();
    }
    spdlog::info("Replay buffer off");
}

bool VideoPipeline::replayActive() {
    std::lock_guard lock(sessionMutex_);
    return replay_ != nullptr;
}

bool VideoPipeline::startStream(const StreamOptions& options, std::string& error) {
    if (!running()) {
        error = "The video pipeline isn't running.";
        return false;
    }
    {
        std::lock_guard lock(sessionMutex_);
        if (streamSession_ || streamStarting_) {
            error = "Already live.";
            return false;
        }
        streamStarting_ = true;
    }
    struct ClearStarting {
        bool& flag;
        std::mutex& m;
        ~ClearStarting() {
            std::lock_guard lock(m);
            flag = false;
        }
    } clearStarting{streamStarting_, sessionMutex_};

    auto session = std::make_unique<output::EncodeSession>();
    output::EncodeSession::Params params;
    params.encoder.width = settings_.width;
    params.encoder.height = settings_.height;
    params.encoder.fps = settings_.fps;
    params.encoder.codec = encode::Codec::H264; // what every ingest server accepts
    params.encoder.cbrKbps = options.kbps;
    params.vendorId = settings_.vendorId;
    if (options.audio) {
        params.audioTracks = options.audio->prepareRecording(/*mixOnly=*/true);
    }
    if (!session->start(gpu_.device.Get(), params, error)) {
        return false;
    }
    output::EncodeSession* raw = session.get();
    const output::AudioStreamInfo audio = raw->audioStreams().empty() ? output::AudioStreamInfo{} : raw->audioStreams()[0];
    auto stream = std::make_shared<output::StreamOutput>(
        options.server, options.key, raw->config(), audio, [raw] { return raw->videoHeaders(); },
        [raw] { raw->requestKeyframeAt(raw->lastVideoPts() + 1); },
        [this](const std::string& state, const std::string& why) {
            if (sink_) {
                sink_("stream.state", {{"state", state}, {"error", why}});
            }
        });
    raw->addSink(stream);
    int64_t startTicks = 0;
    {
        std::lock_guard lock(sessionMutex_);
        streamStartTicks_ = startTicks = clock::nowTicks();
        lastStreamIndex_ = -1;
        streamSession_ = std::move(session);
        streamAudio_ = options.audio;
        stream_ = stream;
    }
    if (options.audio) {
        options.audio->attachRecorder(raw, startTicks);
    }
    stream->start(); // connects on its own thread
    logMemory("stream encoder opened");
    return true;
}

void VideoPipeline::stopStream() {
    std::unique_ptr<output::EncodeSession> session;
    std::shared_ptr<output::StreamOutput> stream;
    audio::AudioEngine* audio = nullptr;
    {
        std::lock_guard lock(sessionMutex_);
        session = std::move(streamSession_);
        stream = std::move(stream_);
        audio = streamAudio_;
        streamAudio_ = nullptr;
    }
    if (!session) {
        return;
    }
    if (audio) {
        audio->detachRecorder(session.get(), clock::nowTicks());
    }
    session->stop(); // the last packets go into the stream's queue
    stream->stop();  // sends them and closes the connection
    session.reset();
    platform::releaseIdleMemory(gpu_.device.Get());
}

bool VideoPipeline::streaming() {
    std::lock_guard lock(sessionMutex_);
    return streamSession_ != nullptr;
}

void VideoPipeline::setCursor(bool show) {
    std::lock_guard lock(captureMutex_);
    cursor_ = show;
    if (capture_) {
        capture_->setCursor(show);
    }
}

std::vector<Compositor::LayerInfo> VideoPipeline::setScene(const Scene& scene, bool& applied) {
    scene_ = scene;
    applied = compositor_ != nullptr;
    if (!compositor_) {
        return {};
    }
    return compositor_->setScene(scene);
}

bool VideoPipeline::saveReplay(int seconds, const std::filesystem::path& path, double& clipSeconds,
                               std::string& error) {
    output::ReplayBuffer::Snapshot clip;
    encode::EncoderConfig config;
    std::vector<uint8_t> headers;
    std::vector<output::AudioStreamInfo> audio;
    {
        std::lock_guard lock(sessionMutex_);
        if (!replay_ || !session_) {
            error = "The replay buffer is off.";
            return false;
        }
        clip = replay_->snapshot(seconds > 0 ? seconds : replay_->seconds());
        config = session_->config();
        headers = session_->videoHeaders();
        audio = session_->audioStreams();
    }
    if (clip.video.empty()) {
        error = "The replay buffer is still filling. Try again in a moment.";
        return false;
    }
    clipSeconds = clip.seconds;
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    // The snapshot shares the buffer's packets, so writing it never blocks the buffer or the encoder.
    runInBackground([this, path, clip = std::move(clip), config, headers = std::move(headers), audio = std::move(audio)] {
        std::string writeError;
        if (output::writeClip(path, clip, config, headers, audio, writeError)) {
            spdlog::info("Clip saved: {} ({:.1f} s)", path.string(), clip.seconds);
            if (sink_) {
                sink_("replay.saved", {{"path", toUtf8(path.wstring())}, {"seconds", clip.seconds}});
            }
        } else {
            spdlog::error("Clip failed: {}", writeError);
            std::error_code removeError;
            std::filesystem::remove(path, removeError);
            if (sink_) {
                sink_("replay.failed", {{"error", writeError}});
            }
        }
    });
    return true;
}

void VideoPipeline::finishRecording(output::FileRecording::Result result) {
    // Remux to a regular (faststart) MP4 in the background, so stopping returns immediately.
    runInBackground([this, result = std::move(result)] { finalizeRecording(result); });
}

void VideoPipeline::runInBackground(std::function<void()> job) {
    std::lock_guard lock(finishersMutex_);
    std::erase_if(finishers_, [](Finisher& f) {
        if (!f.done->load()) {
            return false;
        }
        f.thread.join();
        return true;
    });
    auto done = std::make_shared<std::atomic<bool>>(false);
    std::thread thread([done, job = std::move(job)] {
        SetThreadDescription(GetCurrentThread(), L"dk-finalize");
        job();
        done->store(true);
    });
    finishers_.push_back(Finisher{std::move(thread), std::move(done)});
}

void VideoPipeline::finalizeRecording(const output::FileRecording::Result& result) {
    std::error_code ec;
    std::string error;
    if (result.frames == 0 || std::filesystem::file_size(result.partPath, ec) == 0) {
        std::filesystem::remove(result.partPath, ec);
        if (sink_) {
            sink_("record.failed", {{"error", result.error.empty() ? "Nothing was recorded." : result.error}});
        }
        return;
    }
    const auto partSize = std::filesystem::file_size(result.partPath, ec);
    const auto space = std::filesystem::space(result.partPath.parent_path(), ec);
    bool remuxed = false;
    if (!ec && space.available > partSize + (512ull << 20)) {
        remuxed = output::remuxToFaststart(result.partPath, result.finalPath, error);
    } else {
        error = "not enough free space to remux";
    }
    if (remuxed) {
        std::filesystem::remove(result.partPath, ec);
    } else {
        // The fragmented file plays everywhere modern; keep it under the final name.
        spdlog::warn("Keeping fragmented MP4 ({})", error);
        std::filesystem::remove(result.finalPath, ec);
        std::filesystem::rename(result.partPath, result.finalPath, ec);
    }
    spdlog::info("Recording saved: {}", result.finalPath.string());
    if (sink_) {
        sink_("record.saved", {{"path", toUtf8(result.finalPath.wstring())},
                               {"seconds", result.seconds},
                               {"frames", result.frames},
                               {"dropped", result.dropped}});
    }
}

bool VideoPipeline::recording() {
    std::lock_guard lock(sessionMutex_);
    return recording_ != nullptr;
}

nlohmann::json VideoPipeline::stats() {
    nlohmann::json j = captureInfo();
    {
        std::lock_guard lock(captureMutex_);
        const uint64_t frames = capture_ ? capture_->frameCount() : 0;
        const int64_t now = clock::nowTicks();
        const double dt = clock::ticksToSeconds(now - lastStatsTicks_);
        if (dt > 0.2) {
            captureFps_ = frames >= lastCaptureFrames_ ? (frames - lastCaptureFrames_) / dt : 0.0;
            lastCaptureFrames_ = frames;
            lastStatsTicks_ = now;
        }
        j["captureFps"] = captureFps_;
    }
    j["renderMs"] = renderMs_.load();
    j["deviceLost"] = deviceLost_.load();
    j["output"] = {{"width", settings_.width}, {"height", settings_.height}, {"fps", settings_.fps}};
    j["gpu"] = settings_.adapterName;
    j["scene"] = {{"layers", compositor_ ? compositor_->layerCount() : 1},
                  {"composited", compositor_ != nullptr && !compositor_->passThrough()}};
    {
        std::lock_guard lock(previewMutex_);
        j["previewFps"] = preview_ ? preview_->fps() : 0.0;
    }
    {
        std::lock_guard lock(sessionMutex_);
        if (recording_ && session_) {
            j["recording"] = {{"active", true},
                              {"seconds", recording_->seconds()},
                              {"frames", recording_->frames()},
                              {"dropped", session_->dropped() - recordingDroppedBase_},
                              {"lagged", session_->lagged() - recordingLaggedBase_},
                              {"megabytes", recording_->bytes() / 1048576.0},
                              {"encoder", session_->encoderName()},
                              {"path", toUtf8(recording_->finalPath().wstring())}};
        } else {
            j["recording"] = {{"active", false}};
        }
        if (replay_) {
            j["replay"] = {{"active", true},
                           {"length", replay_->seconds()},
                           {"buffered", replay_->bufferedSeconds()},
                           {"megabytes", replay_->bytes() / 1048576.0}};
        } else {
            j["replay"] = {{"active", false}};
        }
        if (stream_ && streamSession_) {
            const auto s = stream_->stats();
            j["stream"] = {{"active", true},
                           {"state", s.state},
                           {"error", s.error},
                           {"seconds", s.seconds},
                           {"kbps", s.kbps},
                           {"targetKbps", streamSession_->config().cbrKbps},
                           {"frames", s.frames},
                           {"dropped", s.dropped + streamSession_->dropped()},
                           {"reconnects", s.reconnects},
                           {"encoder", streamSession_->encoderName()}};
        } else {
            j["stream"] = {{"active", false}};
        }
    }
    return j;
}

void VideoPipeline::renderLoop() {
    SetThreadDescription(GetCurrentThread(), L"dk-render");
    VideoProcessor previewVp;
    VideoProcessor encodeVp;
    if (!previewVp.init(gpu_.device.Get(), gpu_.context.Get()) || !encodeVp.init(gpu_.device.Get(), gpu_.context.Get())) {
        deviceLost_ = true;
        return;
    }
    FramePacer pacer(settings_.fps);
    const RECT outputRect{0, 0, static_cast<LONG>(settings_.width), static_cast<LONG>(settings_.height)};
    int64_t windowStart = clock::nowTicks();
    double windowMaxMs = 0.0;
    double windowSumMs = 0.0;
    int windowTicks = 0;

    while (!stop_.load()) {
        pacer.wait();
        const int64_t t0 = clock::nowTicks();

        // The capture surface itself, borrowed for this tick (no copy). finish() below hands it back once
        // the GPU reads of this tick are queued.
        capture::WgcCapture::Lease frame;
        RECT srcRect{};
        {
            std::lock_guard lock(captureMutex_);
            if (capture_) {
                frame = capture_->lease();
            }
            if (frame) {
                const uint32_t srcW = frame.width();
                const uint32_t srcH = frame.height();
                srcRect = RECT{0, 0, static_cast<LONG>(srcW), static_cast<LONG>(srcH)};
                if (request_.mode == CaptureMode::Region && request_.region) {
                    const RECT& r = *request_.region;
                    const LONG w = static_cast<LONG>(srcW);
                    const LONG h = static_cast<LONG>(srcH);
                    srcRect = RECT{std::clamp<LONG>(r.left, 0, w), std::clamp<LONG>(r.top, 0, h),
                                   std::clamp<LONG>(r.right, 0, w), std::clamp<LONG>(r.bottom, 0, h)};
                    if (srcRect.right - srcRect.left < 16 || srcRect.bottom - srcRect.top < 16) {
                        srcRect = RECT{0, 0, static_cast<LONG>(srcW), static_cast<LONG>(srcH)};
                    }
                }
            }
        }
        ID3D11Texture2D* src = frame.texture();
        bool readFrame = false;   // GPU reads of the capture surface queued this tick
        bool srcIsCapture = true; // false once src is the scene canvas
        RECT encodeDst = src ? fitRect(rectWidth(srcRect), rectHeight(srcRect), settings_.width, settings_.height)
                             : outputRect;

        // A studio scene (more than the capture) is drawn into the canvas first, and the canvas becomes the
        // source for the encoders and the preview. Capture-only scenes skip this: pass-through.
        if (compositor_ && !compositor_->passThrough()) {
            bool wanted = false;
            {
                std::lock_guard lock(sessionMutex_);
                wanted = session_ || streamSession_;
            }
            if (!wanted) {
                std::lock_guard lock(previewMutex_);
                wanted = preview_ && !gameInFront_.load();
            }
            if (wanted) {
                bool readCapture = false;
                if (ID3D11Texture2D* canvas = compositor_->render(src, srcRect, frame.frameId(), readCapture)) {
                    readFrame = readCapture;
                    srcIsCapture = false;
                    src = canvas;
                    srcRect = outputRect;
                    encodeDst = outputRect;
                }
            }
        }

        // Feeds one encode session this tick's frame. Frame index from the wall clock: if this tick ran late,
        // the skipped slots become a longer frame duration (counted as lagged) instead of the video
        // drifting ahead of real time.
        auto feed = [&](output::EncodeSession& session, int64_t startTicks, int64_t& lastIndex) {
            const double elapsed = clock::ticksToSeconds(t0 - startTicks);
            int64_t index = static_cast<int64_t>(elapsed * settings_.fps + 0.5);
            if (index <= lastIndex) {
                index = lastIndex + 1;
            }
            if (lastIndex >= 0 && index > lastIndex + 1) {
                session.markLagged(static_cast<uint64_t>(index - lastIndex - 1));
            }
            lastIndex = index;
            int slot = -1;
            if (ID3D11Texture2D* nv12 = session.acquire(slot)) {
                readFrame = readFrame || srcIsCapture;
                encodeVp.blit(src, srcRect, nv12, encodeDst);
                session.submit(slot, index);
            } else {
                session.markDropped();
            }
        };
        {
            std::lock_guard lock(sessionMutex_);
            if (session_) {
                feed(*session_, sessionStartTicks_, lastSessionIndex_);
            }
            if (streamSession_) {
                feed(*streamSession_, streamStartTicks_, lastStreamIndex_);
            }
        }
        {
            std::lock_guard lock(previewMutex_);
            if (preview_ && !gameInFront_.load()) {
                readFrame = readFrame || srcIsCapture;
                if (!preview_->present(previewVp, src, srcRect) && !deviceLost_.exchange(true)) {
                    spdlog::error("GPU device lost (reason 0x{:08X})",
                                  static_cast<unsigned>(gpu_.device->GetDeviceRemovedReason()));
                    if (sink_) {
                        sink_("pipeline.error", {{"message", "The GPU stopped responding (driver reset)."}});
                    }
                }
            }
        }
        // Hand the capture surface back: after the GPU finishes this tick's reads, or now if there were none.
        frame.finish(readFrame ? gpu_.context.Get() : nullptr);
        const double ms = clock::ticksToSeconds(clock::nowTicks() - t0) * 1000.0;
        renderMs_ = ms;
        windowMaxMs = std::max(windowMaxMs, ms);
        windowSumMs += ms;
        ++windowTicks;
        if (clock::ticksToSeconds(t0 - windowStart) >= 5.0) {
            spdlog::debug("Render: avg {:.2f} ms, max {:.2f} ms over {} ticks", windowSumMs / windowTicks, windowMaxMs,
                          windowTicks);
            bool encoding = false;
            {
                std::lock_guard lock(sessionMutex_);
                encoding = session_ != nullptr;
            }
            logMemory(encoding ? "encoding" : "preview", true);
            windowStart = t0;
            windowMaxMs = windowSumMs = 0.0;
            windowTicks = 0;
        }
    }
}

void VideoPipeline::gameLoop() {
    SetThreadDescription(GetCurrentThread(), L"dk-gamewatch");
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED); // starts WGC sessions
    struct ComScope {
        HRESULT hr;
        ~ComScope() {
            if (SUCCEEDED(hr)) {
                CoUninitialize();
            }
        }
    } comScope{com};
    while (WaitForSingleObject(wake_, 1000) == WAIT_TIMEOUT && !stop_.load()) {
        std::lock_guard lock(captureMutex_);
        const bool lost = capture_ && capture_->closed();
        HWND game = capture::findFullscreenForegroundWindow(excluded_);
        // Nobody can see the preview behind a full-screen game: skip drawing it, and leave the GPU to the game.
        if (gameInFront_.exchange(game != nullptr) != (game != nullptr)) {
            spdlog::info(game ? "Full-screen app in front: preview paused" : "Preview resumed");
        }
        if (request_.mode == CaptureMode::Game) {
            const HWND current = capture_ ? capture_->window() : nullptr;
            if ((game && game != current) || lost) {
                std::string error;
                applyCaptureLocked(error);
                if (sink_) {
                    sink_("capture.changed", {{"mode", "game"}, {"target", targetName_}});
                }
            }
        } else if (lost && sink_) {
            sink_("capture.changed", {{"mode", toString(request_.mode)}, {"target", targetName_}, {"state", "lost"}});
            capture_.reset();
        }
    }
}

} // namespace dk::video
