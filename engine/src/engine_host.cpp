#include "engine_host.h"

#include "capture/camera_capture.h"
#include "capture/sources.h"
#include "output/trim.h"
#include "common/clock.h"
#include "common/paths.h"
#include "common/strings.h"
#include "platform/process_stats.h"
#include "platform/sound.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <format>

namespace dk {

using gpu::operator==; // LUID comparison (LUID is a global SDK type, so ADL can't find it)

namespace {

uint32_t requireDimension(const nlohmann::json& params, const char* key) {
    auto it = params.find(key);
    if (it == params.end() || !it->is_number()) {
        throw ipc::RpcError(ipc::errc::InvalidParams, std::string("Missing numeric \"") + key + "\"");
    }
    const double v = it->get<double>();
    if (!(v >= 1.0 && v <= 16384.0)) {
        throw ipc::RpcError(ipc::errc::InvalidParams, std::string("\"") + key + "\" is out of range");
    }
    return static_cast<uint32_t>(std::lround(v));
}

float optionalScale(const nlohmann::json& params) {
    const double s = params.value("scale", 1.0);
    return (s >= 0.5 && s <= 8.0) ? static_cast<float>(s) : 1.0f;
}

std::tm localNow() {
    const std::time_t t = std::time(nullptr);
    std::tm local{};
    localtime_s(&local, &t);
    return local;
}

// The monitor whose pixels a capture request reads. Game mode can't know the game's monitor before it
// starts, so it assumes the primary display.
HMONITOR monitorForCapture(const video::CaptureRequest& request) {
    if (request.mode == video::CaptureMode::Window && request.window && IsWindow(request.window)) {
        return MonitorFromWindow(request.window, MONITOR_DEFAULTTOPRIMARY);
    }
    if ((request.mode == video::CaptureMode::Screen || request.mode == video::CaptureMode::Region) &&
        !request.monitorId.empty()) {
        if (auto m = capture::findMonitor(request.monitorId)) {
            return m->handle;
        }
    }
    const POINT origin{0, 0};
    return MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
}

} // namespace

EngineHost::EngineHost(Callbacks callbacks) : callbacks_(std::move(callbacks)) {
    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
}

EngineHost::~EngineHost() {
    stop();
    CloseHandle(stopEvent_);
}

bool EngineHost::start() {
    startTicks_ = clock::nowTicks();
    adapters_ = gpu::enumerateAdapters();
    if (adapters_.empty()) {
        spdlog::warn("No hardware GPU found; capture and encoding will be unavailable");
    }
    audio_ = std::make_unique<audio::AudioEngine>(
        [this](const std::string& name, const nlohmann::json& data) { emit(name, data); });
    pipeline_ = std::make_unique<video::VideoPipeline>(
        [this](const std::string& name, const nlohmann::json& data) { emit(name, data); });

    server_ = std::make_unique<ipc::PipeServer>(
        ipc::pipeNameForCurrentSession(), [this](std::string_view line) { onMessage(line); },
        [this](bool connected, DWORD pid) { onConnection(connected, pid); });
    if (!server_->start()) {
        spdlog::error("IPC server failed to start");
        return false;
    }

    ResetEvent(stopEvent_);
    statsThread_ = std::thread([this] { statsLoop(); });
    return true;
}

void EngineHost::stop() {
    if (stopEvent_) {
        SetEvent(stopEvent_);
    }
    if (statsThread_.joinable()) {
        statsThread_.join();
    }
    {
        std::lock_guard lock(jobsMutex_);
        for (auto& job : jobs_) {
            if (job.joinable()) {
                job.join(); // a trim in progress finishes (it never runs long: it copies, not encodes)
            }
        }
        jobs_.clear();
    }
    {
        // Pipeline first, while the server can still deliver its final events (e.g. record.saved).
        // This stops capture, finishes any recording and waits for remux jobs.
        std::lock_guard lock(pipelineMutex_);
        pipeline_.reset();
    }
    audio_.reset(); // after the pipeline: a recording detaches its audio while it finishes
    if (server_) {
        server_->stop();
        server_.reset();
    }
}

void EngineHost::emit(const std::string& name, const nlohmann::json& data) {
    if (server_) {
        server_->send(ipc::makeEvent(name, data));
    }
}

void EngineHost::onConnection(bool connected, DWORD clientPid) {
    std::lock_guard lock(pipelineMutex_);
    if (connected) {
        if (pipeline_) {
            pipeline_->setExcludedProcesses(excludedProcesses());
        }
        if (audio_) {
            audio_->start(); // live meters while the UI is open
            audio_->setMetersEnabled(true);
        }
        return;
    }
    // No UI, no preview. Unless a recording is running, release the GPU and the audio devices entirely.
    // (During shutdown the pipeline and audio engine are already gone.)
    if (pipeline_) {
        pipeline_->detachPreview();
        idlePipelineIfUnused();
        if (audio_) {
            audio_->setMetersEnabled(false);
            if (!pipeline_->recording() && !pipeline_->replayActive() && !pipeline_->streaming()) {
                audio_->stop();
            }
        }
    }
    spdlog::info("UI (pid {}) disconnected", clientPid);
}

std::vector<DWORD> EngineHost::excludedProcesses() const {
    std::vector<DWORD> pids{GetCurrentProcessId()};
    if (server_ && server_->clientProcessId() != 0) {
        pids.push_back(server_->clientProcessId());
    }
    return pids;
}

void EngineHost::onMessage(std::string_view line) {
    ipc::ParseFailure failure;
    auto request = ipc::parseRequest(line, failure);
    if (!request) {
        server_->send(ipc::makeError(failure.id, failure.code, failure.message));
        return;
    }

    try {
        nlohmann::json result = dispatch(*request);
        if (request->id) {
            server_->send(ipc::makeResult(*request->id, result));
        }
    } catch (const ipc::RpcError& e) {
        if (request->id) {
            server_->send(ipc::makeError(request->id, e.code, e.what()));
        }
    } catch (const std::exception& e) {
        spdlog::error("Handler for '{}' threw: {}", request->method, e.what());
        if (request->id) {
            server_->send(ipc::makeError(request->id, ipc::errc::Internal, "Internal engine error"));
        }
    }
}

nlohmann::json EngineHost::dispatch(const ipc::Request& request) {
    const auto& m = request.method;
    if (m == "engine.hello") {
        return handleHello();
    }
    if (m == "gpu.adapters") {
        return handleAdapters();
    }
    if (m == "preview.attach") {
        return handlePreviewAttach(request.params);
    }
    if (m == "preview.resize") {
        return handlePreviewResize(request.params);
    }
    if (m == "preview.detach") {
        return handlePreviewDetach();
    }
    if (m == "capture.sources") {
        return handleCaptureSources();
    }
    if (m == "capture.set") {
        return handleCaptureSet(request.params);
    }
    if (m == "record.start") {
        return handleRecordStart(request.params);
    }
    if (m == "record.stop") {
        return handleRecordStop();
    }
    if (m == "audio.devices") {
        return audio_->devices();
    }
    if (m == "audio.state") {
        return audio_->state();
    }
    if (m == "audio.set") {
        return handleAudioSet(request.params);
    }
    if (m == "replay.set") {
        return handleReplaySet(request.params);
    }
    if (m == "replay.save") {
        return handleReplaySave(request.params);
    }
    if (m == "replay.state") {
        std::lock_guard lock(pipelineMutex_);
        return replayStateLocked();
    }
    if (m == "stream.start") {
        return handleStreamStart(request.params);
    }
    if (m == "stream.stop") {
        return handleStreamStop();
    }
    if (m == "scene.set") {
        return handleSceneSet(request.params);
    }
    if (m == "clip.trim") {
        return handleClipTrim(request.params);
    }
    if (m == "capture.cursor") {
        const bool show = request.params.value("show", true);
        pipeline_->setCursor(show);
        return {{"show", show}};
    }
    if (m == "camera.devices") {
        nlohmann::json cameras = nlohmann::json::array();
        for (const auto& camera : capture::listCameras()) {
            cameras.push_back({{"id", camera.id}, {"name", camera.name}});
        }
        return {{"cameras", std::move(cameras)}};
    }
    if (m == "engine.shutdown") {
        if (callbacks_.requestShutdown) {
            callbacks_.requestShutdown();
        }
        return nlohmann::json::object();
    }
    throw ipc::RpcError(ipc::errc::MethodNotFound, "Unknown method: " + m);
}

nlohmann::json EngineHost::handleHello() {
    return {{"name", "dkengine"},
            {"version", DK_VERSION_STRING},
            {"protocol", ipc::kProtocolVersion},
            {"pid", GetCurrentProcessId()}};
}

nlohmann::json EngineHost::handleAdapters() {
    const auto* quality = gpu::pick(adapters_, gpu::PlacementMode::Quality);
    const auto* lowest = gpu::pick(adapters_, gpu::PlacementMode::LowestImpact);
    const POINT origin{0, 0};
    const auto* display = gpu::findAdapterForMonitor(adapters_, MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY));
    auto luidOrNull = [](const gpu::AdapterInfo* a) {
        return a ? nlohmann::json(gpu::luidToString(a->luid)) : nlohmann::json(nullptr);
    };
    return {{"adapters", adapters_},
            {"placement", gpu::toString(placement_)},
            {"recommended",
             {{"quality", luidOrNull(quality)}, {"lowestImpact", luidOrNull(lowest)}, {"display", luidOrNull(display)}}}};
}

const gpu::AdapterInfo* EngineHost::resolveAdapter(const nlohmann::json& params) {
    if (auto it = params.find("adapter"); it != params.end() && it->is_string()) {
        const auto luid = gpu::luidFromString(it->get<std::string>());
        const auto* adapter = luid ? gpu::findAdapterByLuid(adapters_, *luid) : nullptr;
        if (!adapter) {
            throw ipc::RpcError(ipc::errc::InvalidParams, "Unknown adapter LUID");
        }
        return adapter;
    }
    if (pipeline_ && pipeline_->running()) {
        if (const auto* current = gpu::findAdapterByLuid(adapters_, pipeline_->settings().adapter)) {
            return current;
        }
    }
    // Automatic: the GPU that scans out the captured monitor. DWM composites there, so frames never cross
    // GPUs. Measured on a hybrid laptop: 2.2% game fps cost there, versus 13-15% on the other GPU
    // (docs/phase1-findings.md).
    if (const auto* display = gpu::findAdapterForMonitor(adapters_, monitorForCapture(capture_))) {
        return display;
    }
    const auto* adapter = gpu::pick(adapters_, placement_);
    if (!adapter) {
        throw ipc::RpcError(ipc::errc::Unavailable, "No GPU available for capture");
    }
    return adapter;
}

void EngineHost::ensurePipeline(const gpu::AdapterInfo& adapter) {
    if (pipeline_->running() && pipeline_->settings().adapter == adapter.luid) {
        return;
    }
    if (pipeline_->recording() || pipeline_->streaming()) {
        throw ipc::RpcError(ipc::errc::Unavailable, "Stop recording and streaming before switching the capture GPU.");
    }
    video::VideoPipeline::Settings settings;
    settings.adapter = adapter.luid;
    settings.adapterName = adapter.name;
    settings.vendorId = adapter.vendorId;
    pipeline_->setExcludedProcesses(excludedProcesses());
    std::string error;
    pipeline_->setCapture(capture_, error);
    if (!pipeline_->start(settings, error)) {
        throw ipc::RpcError(ipc::errc::Unavailable, error);
    }
    if (replay_.enabled) {
        // A GPU switch restarts the pipeline; the replay buffer starts over on the new one.
        try {
            applyReplayLocked();
        } catch (const ipc::RpcError& e) {
            spdlog::warn("Replay buffer didn't restart: {}", e.what());
        }
    }
}

void EngineHost::idlePipelineIfUnused() {
    if (pipeline_ && pipeline_->running() && !pipeline_->recording() && !pipeline_->replayActive() &&
        !pipeline_->streaming() && !pipeline_->previewAttached()) {
        pipeline_->stop();
    }
}

bool EngineHost::audioNeededLocked() {
    return (server_ && server_->clientProcessId() != 0) ||
           (pipeline_ && (pipeline_->recording() || pipeline_->replayActive() || pipeline_->streaming()));
}

nlohmann::json EngineHost::handleStreamStart(const nlohmann::json& params) {
    const std::string server = params.value("server", std::string());
    const std::string key = params.value("key", std::string());
    if (!(server.starts_with("rtmp://") || server.starts_with("rtmps://"))) {
        throw ipc::RpcError(ipc::errc::InvalidParams, "The server address must start with rtmp:// or rtmps://");
    }
    if (key.empty()) {
        throw ipc::RpcError(ipc::errc::InvalidParams, "A stream key is needed.");
    }
    const int kbps = params.value("bitrate", 6000);
    if (kbps < 500 || kbps > 50'000) {
        throw ipc::RpcError(ipc::errc::InvalidParams, "\"bitrate\" must be 500 to 50000 kb/s");
    }

    std::lock_guard lock(pipelineMutex_);
    ensurePipeline(*resolveAdapter(params));
    audio_->start();
    audio_->setAppTarget(pipeline_->capturePid());
    video::VideoPipeline::StreamOptions options;
    options.server = server;
    options.key = key;
    options.kbps = static_cast<uint32_t>(kbps);
    options.audio = audio_.get();
    std::string error;
    if (!pipeline_->startStream(options, error)) {
        throw ipc::RpcError(ipc::errc::Unavailable, error);
    }
    return {{"state", "connecting"}, {"server", server}, {"bitrate", kbps}};
}

nlohmann::json EngineHost::handleStreamStop() {
    std::lock_guard lock(pipelineMutex_);
    if (!pipeline_->streaming()) {
        throw ipc::RpcError(ipc::errc::Unavailable, "Not live.");
    }
    pipeline_->stopStream();
    idlePipelineIfUnused();
    if (!audioNeededLocked()) {
        audio_->stop();
    }
    return {{"state", "ended"}};
}

nlohmann::json EngineHost::handleSceneSet(const nlohmann::json& params) {
    video::Scene scene;
    try {
        scene = video::parseScene(params);
    } catch (const std::invalid_argument& e) {
        throw ipc::RpcError(ipc::errc::InvalidParams, e.what());
    }
    std::lock_guard lock(pipelineMutex_);
    bool applied = false;
    const auto infos = pipeline_->setScene(scene, applied);
    // Not applied: no pipeline runs right now; the scene loads when one starts ("scene.loaded" then).
    return {{"applied", applied}, {"passThrough", scene.isPassThrough()}, {"layers", video::Compositor::toJson(infos)}};
}

nlohmann::json EngineHost::handleClipTrim(const nlohmann::json& params) {
    const std::filesystem::path input = toWide(params.value("path", std::string()));
    const double start = params.value("start", 0.0);
    const double end = params.value("end", 0.0);
    std::error_code ec;
    if (input.empty() || !std::filesystem::is_regular_file(input, ec)) {
        throw ipc::RpcError(ipc::errc::InvalidParams, "That recording doesn't exist any more.");
    }
    std::wstring ext = input.extension().wstring();
    std::transform(ext.begin(), ext.end(), ext.begin(), ::towlower);
    if (ext != L".mp4" && ext != L".mov" && ext != L".mkv") {
        throw ipc::RpcError(ipc::errc::InvalidParams, "Only MP4, MOV and MKV recordings can be trimmed.");
    }
    if (!(start >= 0.0) || !(end > start)) {
        throw ipc::RpcError(ipc::errc::InvalidParams, "The end must come after the start.");
    }
    const auto output = output::trimmedPath(input);
    std::lock_guard lock(jobsMutex_);
    jobs_.emplace_back([this, input, output, start, end] {
        SetThreadDescription(GetCurrentThread(), L"dk-trim");
        output::TrimResult result;
        std::string error;
        if (output::trimFile(input, output, start, end, result, error)) {
            emit("clip.trimmed", {{"source", toUtf8(input.wstring())},
                                  {"path", toUtf8(result.path.wstring())},
                                  {"start", result.start},
                                  {"end", result.end},
                                  {"seconds", result.seconds}});
        } else {
            emit("clip.failed", {{"source", toUtf8(input.wstring())}, {"error", error}});
        }
    });
    return {{"path", toUtf8(output.wstring())}};
}

void EngineHost::applyReplayLocked() {
    audio_->start();
    audio_->setAppTarget(pipeline_->capturePid());
    video::VideoPipeline::ReplayOptions options;
    options.seconds = replay_.seconds;
    options.codec = replay_.codec;
    options.quality = replay_.quality;
    options.audio = audio_.get();
    std::string error;
    if (!pipeline_->startReplay(options, error)) {
        throw ipc::RpcError(ipc::errc::Unavailable, error);
    }
}

nlohmann::json EngineHost::replayStateLocked() {
    return {{"enabled", replay_.enabled},
            {"active", pipeline_ && pipeline_->replayActive()},
            {"seconds", replay_.seconds},
            {"codec", encode::toString(replay_.codec)},
            {"quality", encode::toString(replay_.quality)},
            {"hotkey", hotkeyName_},
            {"hotkeyRegistered", hotkeyRegistered_}};
}

nlohmann::json EngineHost::handleReplaySet(const nlohmann::json& params) {
    std::lock_guard lock(pipelineMutex_);
    if (auto it = params.find("seconds"); it != params.end()) {
        if (!it->is_number_integer() || it->get<int>() < 10 || it->get<int>() > 1200) {
            throw ipc::RpcError(ipc::errc::InvalidParams, "\"seconds\" must be 10 to 1200");
        }
        replay_.seconds = it->get<int>();
    }
    if (auto it = params.find("codec"); it != params.end()) {
        const auto codec = it->is_string() ? encode::codecFromString(it->get<std::string>()) : std::nullopt;
        if (!codec) {
            throw ipc::RpcError(ipc::errc::InvalidParams, "Unknown codec");
        }
        replay_.codec = *codec;
    }
    if (auto it = params.find("quality"); it != params.end()) {
        const auto quality = it->is_string() ? encode::qualityFromString(it->get<std::string>()) : std::nullopt;
        if (!quality) {
            throw ipc::RpcError(ipc::errc::InvalidParams, "Unknown quality");
        }
        replay_.quality = *quality;
    }
    if (auto it = params.find("enabled"); it != params.end()) {
        if (!it->is_boolean()) {
            throw ipc::RpcError(ipc::errc::InvalidParams, "\"enabled\" must be true or false");
        }
        replay_.enabled = it->get<bool>();
    }

    if (replay_.enabled) {
        try {
            ensurePipeline(*resolveAdapter(params)); // also applies the replay buffer when it (re)starts
            applyReplayLocked();                     // no-op if already running with these settings
        } catch (const ipc::RpcError&) {
            replay_.enabled = false;
            throw;
        }
    } else if (pipeline_->replayActive()) {
        pipeline_->stopReplay();
        idlePipelineIfUnused();
        if (!audioNeededLocked()) {
            audio_->stop();
        }
    }
    return replayStateLocked();
}

nlohmann::json EngineHost::handleReplaySave(const nlohmann::json& params) {
    int seconds = 0;
    if (auto it = params.find("seconds"); it != params.end()) {
        if (!it->is_number_integer() || it->get<int>() < 0) {
            throw ipc::RpcError(ipc::errc::InvalidParams, "\"seconds\" must be a positive number");
        }
        seconds = it->get<int>();
    }
    std::lock_guard lock(pipelineMutex_);
    return saveClipLocked(seconds);
}

nlohmann::json EngineHost::saveClipLocked(int seconds) {
    if (!pipeline_->replayActive()) {
        platform::playClipFailed();
        throw ipc::RpcError(ipc::errc::Unavailable, "The replay buffer is off. Turn it on to save clips.");
    }
    const auto path = uniquePath(recordingsDirectory(), recordingFileName(localNow(), L"Clip"));
    double clipSeconds = 0.0;
    std::string error;
    if (!pipeline_->saveReplay(seconds, path, clipSeconds, error)) {
        platform::playClipFailed();
        throw ipc::RpcError(ipc::errc::Unavailable, error);
    }
    platform::playClipSaved();
    return {{"path", toUtf8(path.wstring())}, {"seconds", clipSeconds}};
}

void EngineHost::saveClipFromHotkey() {
    std::lock_guard lock(pipelineMutex_);
    if (!pipeline_) {
        return;
    }
    try {
        const auto clip = saveClipLocked(0);
        emit("replay.saving", clip);
    } catch (const ipc::RpcError& e) {
        spdlog::info("Save-clip hotkey: {}", e.what());
        emit("replay.failed", {{"error", e.what()}});
    }
}

void EngineHost::setHotkey(std::string name, bool registered) {
    std::lock_guard lock(pipelineMutex_);
    hotkeyName_ = std::move(name);
    hotkeyRegistered_ = registered;
}

nlohmann::json EngineHost::handlePreviewAttach(const nlohmann::json& params) {
    const DWORD clientPid = server_->clientProcessId();
    if (clientPid == 0) {
        throw ipc::RpcError(ipc::errc::Unavailable, "No connected client");
    }
    const uint32_t width = requireDimension(params, "width");
    const uint32_t height = requireDimension(params, "height");

    std::lock_guard lock(pipelineMutex_);
    const auto* adapter = resolveAdapter(params);
    ensurePipeline(*adapter);

    std::string error;
    HANDLE surface = pipeline_->attachPreview(width, height, optionalScale(params), error);
    if (!surface) {
        throw ipc::RpcError(ipc::errc::Unavailable, error);
    }

    // Duplicate the surface into the client. The PID comes from the pipe itself, not the request, so a
    // client can't direct handles into another process.
    HANDLE client = OpenProcess(PROCESS_DUP_HANDLE, FALSE, clientPid);
    if (!client) {
        pipeline_->detachPreview();
        throw ipc::RpcError(ipc::errc::Unavailable, "Cannot open UI process for handle duplication");
    }
    HANDLE remote = nullptr;
    const BOOL ok = DuplicateHandle(GetCurrentProcess(), surface, client, &remote, 0, FALSE, DUPLICATE_SAME_ACCESS);
    CloseHandle(client);
    if (!ok) {
        pipeline_->detachPreview();
        throw ipc::RpcError(ipc::errc::Unavailable, "DuplicateHandle failed");
    }
    spdlog::info("Preview attached for pid {} on '{}'", clientPid, adapter->name);
    return {{"handle", reinterpret_cast<uintptr_t>(remote)},
            {"adapter", gpu::luidToString(adapter->luid)},
            {"adapterName", adapter->name},
            {"width", width},
            {"height", height}};
}

nlohmann::json EngineHost::handlePreviewResize(const nlohmann::json& params) {
    const uint32_t w = requireDimension(params, "width");
    const uint32_t h = requireDimension(params, "height");
    std::lock_guard lock(pipelineMutex_);
    if (!pipeline_->previewAttached()) {
        throw ipc::RpcError(ipc::errc::Unavailable, "Preview is not attached");
    }
    pipeline_->resizePreview(w, h, optionalScale(params));
    return {{"width", w}, {"height", h}};
}

nlohmann::json EngineHost::handlePreviewDetach() {
    std::lock_guard lock(pipelineMutex_);
    pipeline_->detachPreview();
    idlePipelineIfUnused();
    return nlohmann::json::object();
}

nlohmann::json EngineHost::handleCaptureSources() {
    auto monitors = nlohmann::json::array();
    for (const auto& m : capture::enumerateMonitors()) {
        monitors.push_back(m);
    }
    auto windows = nlohmann::json::array();
    for (const auto& w : capture::enumerateWindows(excludedProcesses())) {
        windows.push_back(w);
    }
    return {{"monitors", std::move(monitors)}, {"windows", std::move(windows)}};
}

nlohmann::json EngineHost::handleCaptureSet(const nlohmann::json& params) {
    const auto mode = video::captureModeFromString(params.value("mode", std::string("screen")));
    if (!mode) {
        throw ipc::RpcError(ipc::errc::InvalidParams, "\"mode\" must be screen, window, region or game");
    }
    video::CaptureRequest request;
    request.mode = *mode;
    request.monitorId = params.value("monitor", std::string());
    if (auto it = params.find("window"); it != params.end() && it->is_number_unsigned()) {
        request.window = reinterpret_cast<HWND>(it->get<uintptr_t>());
    }
    if (auto it = params.find("region"); it != params.end() && it->is_object()) {
        const RECT r{it->value("x", 0), it->value("y", 0), it->value("x", 0) + it->value("width", 0),
                     it->value("y", 0) + it->value("height", 0)};
        request.region = r;
    }
    if (request.mode == video::CaptureMode::Window && !request.window) {
        throw ipc::RpcError(ipc::errc::InvalidParams, "Window capture needs a \"window\" id from capture.sources");
    }

    std::lock_guard lock(pipelineMutex_);
    capture_ = request;
    if (pipeline_->running()) {
        std::string error;
        if (!pipeline_->setCapture(request, error)) {
            throw ipc::RpcError(ipc::errc::Unavailable, error);
        }
        return pipeline_->captureInfo();
    }
    return {{"mode", video::toString(request.mode)}, {"state", "idle"}};
}

nlohmann::json EngineHost::handleRecordStart(const nlohmann::json& params) {
    const auto codec = encode::codecFromString(params.value("codec", std::string("h264")));
    const auto quality = encode::qualityFromString(params.value("quality", std::string("high")));
    if (!codec || !quality) {
        throw ipc::RpcError(ipc::errc::InvalidParams, "Unknown codec or quality");
    }

    std::lock_guard lock(pipelineMutex_);
    const auto* adapter = resolveAdapter(params);
    ensurePipeline(*adapter);

    audio_->start(); // no-op while the UI is connected
    audio_->setAppTarget(pipeline_->capturePid()); // so the file's track layout matches the capture
    video::VideoPipeline::RecordOptions options;
    options.path = uniquePath(recordingsDirectory(), recordingFileName(localNow()));
    options.codec = *codec;
    options.quality = *quality;
    options.audio = audio_.get();
    std::string error;
    if (!pipeline_->startRecording(options, error)) {
        throw ipc::RpcError(ipc::errc::Unavailable, error);
    }
    return {{"path", toUtf8(options.path.wstring())}, {"codec", encode::toString(*codec)},
            {"quality", encode::toString(*quality)}};
}

nlohmann::json EngineHost::handleRecordStop() {
    std::lock_guard lock(pipelineMutex_);
    if (!pipeline_->recording()) {
        throw ipc::RpcError(ipc::errc::Unavailable, "Not recording.");
    }
    auto summary = pipeline_->stopRecording();
    idlePipelineIfUnused();
    if (!audioNeededLocked()) {
        audio_->stop();
    }
    return summary;
}

nlohmann::json EngineHost::handleAudioSet(const nlohmann::json& params) {
    try {
        return audio_->configure(params);
    } catch (const std::invalid_argument& e) {
        throw ipc::RpcError(ipc::errc::InvalidParams, e.what());
    }
}

void EngineHost::statsLoop() {
    SetThreadDescription(GetCurrentThread(), L"dk-stats");
    platform::ProcessStatsSampler sampler;
    while (WaitForSingleObject(stopEvent_, 1000) == WAIT_TIMEOUT) {
        const auto s = sampler.sample();
        {
            // App audio follows whatever window or game the video captures, even with the UI closed.
            std::lock_guard lock(pipelineMutex_);
            if (pipeline_ && audio_) {
                audio_->setAppTarget(pipeline_->running() ? pipeline_->capturePid() : 0);
            }
        }
        if (!server_ || !server_->connected()) {
            continue;
        }
        nlohmann::json video = nullptr;
        double previewFps = 0.0;
        {
            std::lock_guard lock(pipelineMutex_);
            if (pipeline_ && pipeline_->running()) {
                video = pipeline_->stats();
                previewFps = video.value("previewFps", 0.0);
            }
        }
        emit("engine.stats", {{"cpu", s.cpuPercent},
                              {"workingSetMB", s.workingSetMB},
                              {"privateMB", s.privateMB},
                              {"previewFps", previewFps},
                              {"uptimeSec", clock::ticksToSeconds(clock::nowTicks() - startTicks_)},
                              {"video", video}});
    }
}

} // namespace dk
