#pragma once

#include "audio/timeline.h"
#include "audio/wasapi_capture.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <windows.h>

namespace dk::output {
class EncodeSession;
}

namespace dk::audio {

// The engine's audio side:
//
//   capture threads (one per source, WASAPI)  ->  timeline rings (placed by QPC timestamp)
//   mixer thread (10 ms blocks, 60 ms behind real time)
//        +-> per-source fader and mute, level meters (20 Hz "audio.levels" events)
//        +-> recorder: track 1 = mix, then one track per source (optional)
//
// Sources: desktop audio (an output device's loopback, or "every app except the captured one" when app
// audio is on), app audio (the captured window's or game's process tree), and the microphone.
//
// Runs while the UI is connected (for meters) or a recording is running. Methods other than the
// recorder hooks are called from the IPC thread.
class AudioEngine {
public:
    using EventSink = std::function<void(const std::string& name, const nlohmann::json& data)>;

    explicit AudioEngine(EventSink sink);
    ~AudioEngine();
    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    void start();
    void stop();
    bool running() const noexcept { return mixThread_.joinable(); }
    void setMetersEnabled(bool enabled) noexcept { metersEnabled_ = enabled; }

    nlohmann::json devices();
    nlohmann::json state();
    // audio.set: {"multitrack": bool} and/or {"source": id, "enabled", "device", "volume" (0..1), "muted"}.
    // Throws std::invalid_argument for bad parameters.
    nlohmann::json configure(const nlohmann::json& params);
    // The process whose audio "app audio" records (the captured window's or game's). 0 = none.
    void setAppTarget(DWORD pid);

    // Encode sessions fed with audio: recordings and the replay buffer share one (every track), a live
    // stream has its own (the mix only). prepareRecording() fixes the track layout for the next attach and
    // returns the track names (empty when audio isn't running). attach/detach take QPC ticks: the session's
    // video pts 0, and the moment it stops. detach waits until the mixer has passed the stop time (~70 ms).
    std::vector<std::string> prepareRecording(bool mixOnly = false);
    void attachRecorder(output::EncodeSession* session, int64_t startTicks);
    void detachRecorder(output::EncodeSession* session, int64_t stopTicks);

private:
    struct Source;
    class DeviceWatcher;

    void mixLoop();
    void mixBlock(int64_t head);
    struct Attachment;
    void deliverLocked(Attachment& a, int64_t head);
    void emitLevels();
    void housekeeping();

    void rebuildLocked(Source& source); // mutex_ held
    CaptureTarget targetLocked(const Source& source) const;
    std::string labelLocked(const Source& source) const;
    nlohmann::json stateLocked() const;
    Source* find(std::string_view id);

    int64_t frameOfHns(int64_t hns) const noexcept { return (hns - originHns_) * kSampleRate / 10'000'000; }
    int64_t nowFrame() const noexcept;

    EventSink sink_;
    mutable std::mutex mutex_; // configuration, captures, app target
    std::vector<std::unique_ptr<Source>> sources_; // desktop, app, mic
    bool multitrack_ = true;
    bool captureActive_ = false; // between start() and stop()
    DWORD appPid_ = 0;
    std::string appName_;
    std::vector<size_t> nextLayout_; // source indices for the next recording's tracks 2..n

    int64_t originHns_ = 0;
    std::thread mixThread_;
    HANDLE stopEvent_ = nullptr;
    std::atomic<int64_t> mixHead_{0};
    std::atomic<bool> metersEnabled_{false};
    std::vector<float> mix_;
    float masterPeak_ = 0.0f;
    double masterSum_ = 0.0;
    int meterBlocks_ = 0;
    std::string lastStateSignature_;
    std::atomic<bool> defaultChanged_[2] = {false, false}; // Flow::Input, Flow::Output

    struct Attachment {
        output::EncodeSession* session = nullptr;
        int64_t startFrame = 0;
        int64_t stopFrame = std::numeric_limits<int64_t>::max();
        std::vector<size_t> layout; // source indices for tracks 2..n
        std::vector<const float*> trackPtrs;
    };
    std::mutex recMutex_;
    std::vector<Attachment> attachments_;

    DeviceWatcher* watcher_ = nullptr; // default-device notifications, registered while running
};

} // namespace dk::audio
