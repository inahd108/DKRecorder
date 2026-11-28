#pragma once

#include "capture/wgc_capture.h"
#include "encode/video_encoder.h"
#include "gpu/d3d11_device.h"
#include "output/encode_session.h"
#include "output/file_recording.h"
#include "output/replay_buffer.h"
#include "output/stream_output.h"
#include "video/compositor.h"
#include "video/preview_presenter.h"
#include "video/scene.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <dxgi1_4.h>
#include <windows.h>

namespace dk::audio {
class AudioEngine;
}

namespace dk::video {

enum class CaptureMode { Screen, Window, Region, Game };

struct CaptureRequest {
    CaptureMode mode = CaptureMode::Screen;
    std::string monitorId;     // Screen/Region: \\.\DISPLAYn (empty = primary)
    HWND window = nullptr;     // Window
    std::optional<RECT> region; // Region: monitor-relative pixels
};

std::optional<CaptureMode> captureModeFromString(std::string_view text) noexcept;
const char* toString(CaptureMode mode) noexcept;

// The engine's video core on one GPU:
//
//   WGC capture -> latest frame texture (GPU copy)
//        |
//   render thread (paced to the output fps)
//        +-> preview presenter  (letterboxed BGRA, never blocks)
//        +-> recorder           (NV12 via the video processor -> NVENC -> MP4)
//
// Frames stay on the GPU from capture to encoder.
class VideoPipeline {
public:
    struct Settings {
        LUID adapter{};
        std::string adapterName;
        uint32_t vendorId = 0;
        uint32_t width = 1920;
        uint32_t height = 1080;
        uint32_t fps = 60;
    };
    using EventSink = std::function<void(const std::string& name, const nlohmann::json& data)>;

    explicit VideoPipeline(EventSink sink);
    ~VideoPipeline();
    VideoPipeline(const VideoPipeline&) = delete;
    VideoPipeline& operator=(const VideoPipeline&) = delete;

    bool start(const Settings& settings, std::string& error);
    void stop();
    bool running() const noexcept { return thread_.joinable(); }
    const Settings& settings() const noexcept { return settings_; }

    // Processes whose windows are never captured or detected as games (the engine, the UI).
    void setExcludedProcesses(std::vector<DWORD> pids);

    bool setCapture(const CaptureRequest& request, std::string& error);
    nlohmann::json captureInfo();
    // The process that owns the captured window or game (0 for screen capture, or nothing live).
    DWORD capturePid();

    HANDLE attachPreview(uint32_t width, uint32_t height, float scale, std::string& error);
    void resizePreview(uint32_t width, uint32_t height, float scale);
    void detachPreview();
    bool previewAttached();

    struct RecordOptions {
        std::filesystem::path path;
        encode::Codec codec = encode::Codec::H264;
        encode::Quality quality = encode::Quality::High;
        audio::AudioEngine* audio = nullptr; // records its tracks alongside the video when running
    };
    bool startRecording(const RecordOptions& options, std::string& error);
    nlohmann::json stopRecording();
    bool recording();

    // Replay buffer: keeps the last `seconds` of encoded video and audio in RAM. It shares the encoder
    // with recordings. Codec and quality come from whichever starts the encoder first.
    struct ReplayOptions {
        int seconds = 120;
        encode::Codec codec = encode::Codec::H264;
        encode::Quality quality = encode::Quality::High;
        audio::AudioEngine* audio = nullptr;
    };
    bool startReplay(const ReplayOptions& options, std::string& error);
    void stopReplay();
    bool replayActive();
    // Writes the last `seconds` (0 = all of it) to `path` in the background; "replay.saved" or
    // "replay.failed" follows. Returns the clip's length, or fails if nothing is buffered yet.
    bool saveReplay(int seconds, const std::filesystem::path& path, double& clipSeconds, std::string& error);

    // Live streaming over RTMP(S). Its own encoder session in constant-bitrate H.264 (what Twitch and
    // YouTube expect), fed from the same frames and audio as recordings and the replay buffer.
    struct StreamOptions {
        std::string server; // rtmp://host/app or rtmps://...
        std::string key;    // never logged
        uint32_t kbps = 6000;
        audio::AudioEngine* audio = nullptr;
    };
    bool startStream(const StreamOptions& options, std::string& error);
    void stopStream();
    bool streaming();

    // The studio scene drawn into recordings, the replay buffer, the stream and the preview. Kept across
    // pipeline restarts. Returns each layer's natural size and any load error; layers are only loaded
    // (and `applied` set) while the pipeline runs, otherwise when it next starts.
    // Not concurrent with start()/stop() (the host serializes them).
    std::vector<Compositor::LayerInfo> setScene(const Scene& scene, bool& applied);

    // Mouse pointer in the capture. Kept across pipeline restarts and capture target changes.
    void setCursor(bool show);

    nlohmann::json stats();

private:
    void renderLoop();
    void gameLoop();
    void logMemory(const char* stage, bool periodic = false);
    bool applyCaptureLocked(std::string& error); // captureMutex_ held
    // Starts the shared encode session if none runs. A running one with other settings is restarted when
    // nothing records into it; otherwise it's kept as it is.
    bool ensureSession(encode::Codec codec, encode::Quality quality, audio::AudioEngine* audio, std::string& error);
    void stopSession(); // detaches audio, flushes and closes the encoder
    void runInBackground(std::function<void()> job);
    void finishRecording(output::FileRecording::Result result);
    void finalizeRecording(const output::FileRecording::Result& result); // remux thread

    EventSink sink_;
    Settings settings_;
    gpu::D3D11Device gpu_;
    Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter_; // for per-process video memory accounting

    std::thread thread_;
    std::thread gameThread_;
    std::atomic<bool> stop_{false};
    HANDLE wake_ = nullptr; // wakes the game thread for shutdown

    std::mutex captureMutex_;
    CaptureRequest request_;
    std::unique_ptr<capture::WgcCapture> capture_;
    std::string targetName_;
    DWORD targetPid_ = 0; // captureMutex_
    std::vector<DWORD> excluded_;
    bool cursor_ = true; // captureMutex_

    std::mutex previewMutex_;
    std::unique_ptr<PreviewPresenter> preview_;

    // Created in start() before the render thread, destroyed in stop() after it: the render thread uses it
    // without a lock. Null if it couldn't initialize (then everything is pass-through).
    std::unique_ptr<Compositor> compositor_;
    Scene scene_ = Scene::captureOnly();

    // The encode session and its outputs. sessionMutex_ guards the pointers; the render thread holds it
    // while it feeds the session. Starting and stopping happen on the IPC thread, one at a time.
    std::mutex sessionMutex_;
    std::unique_ptr<output::EncodeSession> session_;
    bool sessionStarting_ = false;   // the encoder opens outside the lock
    int64_t sessionStartTicks_ = 0;  // frame times come from the wall clock, so video stays real-time
    int64_t lastSessionIndex_ = -1;  // even if a render tick runs late
    audio::AudioEngine* sessionAudio_ = nullptr;
    std::shared_ptr<output::FileRecording> recording_;
    uint64_t recordingDroppedBase_ = 0; // session counters when the recording started
    uint64_t recordingLaggedBase_ = 0;
    std::shared_ptr<output::ReplayBuffer> replay_;

    // The live stream's encoder and sender (sessionMutex_).
    std::unique_ptr<output::EncodeSession> streamSession_;
    std::shared_ptr<output::StreamOutput> stream_;
    bool streamStarting_ = false;
    int64_t streamStartTicks_ = 0;
    int64_t lastStreamIndex_ = -1;
    audio::AudioEngine* streamAudio_ = nullptr;

    // Background jobs (remuxing recordings, writing clips). Finished ones are joined and dropped as new
    // ones start.
    struct Finisher {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };
    std::mutex finishersMutex_;
    std::vector<Finisher> finishers_;

    std::atomic<bool> gameInFront_{false}; // a full-screen app is in the foreground: the preview pauses
    std::atomic<double> renderMs_{0.0};
    std::atomic<bool> deviceLost_{false};
    uint64_t lastCaptureFrames_ = 0;
    int64_t lastStatsTicks_ = 0;
    double captureFps_ = 0.0;
};

} // namespace dk::video
