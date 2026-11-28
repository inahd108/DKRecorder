#pragma once

#include "audio/audio_engine.h"
#include "gpu/adapter_selector.h"
#include "ipc/pipe_server.h"
#include "ipc/protocol.h"
#include "video/video_pipeline.h"

#include <functional>
#include <memory>
#include <mutex>
#include <string_view>
#include <thread>
#include <vector>

#include <windows.h>

namespace dk {

// Owns the engine's long-lived subsystems and maps protocol methods onto them.
// Protocol handlers run on the IPC thread. The stats publisher runs on its own thread.
//
// The video pipeline only runs while it has work (a visible preview or a recording). When the UI closes
// and nothing is recording, it stops and releases the GPU.
class EngineHost {
public:
    struct Callbacks {
        std::function<void()> requestShutdown; // must be safe to call from any thread
    };

    explicit EngineHost(Callbacks callbacks);
    ~EngineHost();
    EngineHost(const EngineHost&) = delete;
    EngineHost& operator=(const EngineHost&) = delete;

    bool start();
    void stop();

    // Main thread: the global save-clip hotkey. Plays a sound either way; the UI, if open, gets an event.
    void saveClipFromHotkey();
    void setHotkey(std::string name, bool registered);

private:
    void onMessage(std::string_view line);
    void onConnection(bool connected, DWORD clientPid);
    nlohmann::json dispatch(const ipc::Request& request);

    nlohmann::json handleHello();
    nlohmann::json handleAdapters();
    nlohmann::json handlePreviewAttach(const nlohmann::json& params);
    nlohmann::json handlePreviewResize(const nlohmann::json& params);
    nlohmann::json handlePreviewDetach();
    nlohmann::json handleCaptureSources();
    nlohmann::json handleCaptureSet(const nlohmann::json& params);
    nlohmann::json handleRecordStart(const nlohmann::json& params);
    nlohmann::json handleRecordStop();
    nlohmann::json handleAudioSet(const nlohmann::json& params);
    nlohmann::json handleReplaySet(const nlohmann::json& params);
    nlohmann::json handleReplaySave(const nlohmann::json& params);
    nlohmann::json handleStreamStart(const nlohmann::json& params);
    nlohmann::json handleStreamStop();
    nlohmann::json handleSceneSet(const nlohmann::json& params);
    nlohmann::json handleClipTrim(const nlohmann::json& params);
    bool audioNeededLocked(); // a client is connected, or something records, buffers or streams

    // pipelineMutex_ held by callers.
    void applyReplayLocked();
    nlohmann::json replayStateLocked();
    nlohmann::json saveClipLocked(int seconds);

    // pipelineMutex_ held by callers.
    const gpu::AdapterInfo* resolveAdapter(const nlohmann::json& params);
    void ensurePipeline(const gpu::AdapterInfo& adapter);
    void idlePipelineIfUnused();
    std::vector<DWORD> excludedProcesses() const;

    void statsLoop();
    void emit(const std::string& name, const nlohmann::json& data);

    Callbacks callbacks_;
    std::unique_ptr<ipc::PipeServer> server_;
    std::vector<gpu::AdapterInfo> adapters_;
    gpu::PlacementMode placement_ = gpu::PlacementMode::Quality;
    int64_t startTicks_ = 0;

    // Runs while the UI is connected (meters) or a recording is running.
    std::unique_ptr<audio::AudioEngine> audio_;

    std::mutex pipelineMutex_;
    std::unique_ptr<video::VideoPipeline> pipeline_;
    video::CaptureRequest capture_;

    // The replay buffer as the UI asked for it. It survives pipeline restarts (a GPU switch) and keeps the
    // pipeline and audio running with the UI closed.
    struct ReplayConfig {
        bool enabled = false;
        int seconds = 120;
        encode::Codec codec = encode::Codec::H264;
        encode::Quality quality = encode::Quality::High;
    } replay_;
    std::string hotkeyName_ = "Alt+F10";
    bool hotkeyRegistered_ = false;

    std::thread statsThread_;
    std::mutex jobsMutex_;
    std::vector<std::thread> jobs_; // clip trims, joined on stop
    HANDLE stopEvent_ = nullptr;
};

} // namespace dk
