#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <windows.h>

namespace dk::audio {

enum class Flow { Input, Output };

struct DeviceInfo {
    std::string id; // IMMDevice id (UTF-8)
    std::string name;
    bool isDefault = false;
};

// Active endpoints of one direction. Call from a COM-initialized (MTA) thread.
std::vector<DeviceInfo> enumerateDevices(Flow flow);

struct CaptureTarget {
    enum class Type {
        Input,          // a microphone or line-in endpoint
        OutputLoopback, // everything an output device plays
        ProcessInclude, // one process tree's audio (Windows 10 2004+)
        ProcessExclude, // everything except one process tree
    };
    Type type = Type::Input;
    std::wstring deviceId; // Input/OutputLoopback: endpoint id, empty = the system default
    DWORD pid = 0;         // Process*: root of the process tree

    bool followsDefault(Flow flow) const noexcept {
        return deviceId.empty() && ((flow == Flow::Input && type == Type::Input) ||
                                    (flow == Flow::Output && type == Type::OutputLoopback));
    }
};

// Captures one source on its own thread (event-driven WASAPI, MMCSS "Pro Audio"). Windows converts every
// source to 48 kHz stereo float. If the device is missing, disconnected or blocked by privacy settings, the
// thread reports why and retries every few seconds, so plugging a headset back in just works.
class WasapiCapture {
public:
    // hns: QPC time of the packet's first frame, in 100 ns units. data: interleaved 48 kHz stereo float,
    // or null for a silent packet.
    using Sink = std::function<void(int64_t hns, const float* data, int frames)>;
    enum class State { Starting, Running, Unavailable };

    WasapiCapture(CaptureTarget target, Sink sink);
    ~WasapiCapture();
    WasapiCapture(const WasapiCapture&) = delete;
    WasapiCapture& operator=(const WasapiCapture&) = delete;

    const CaptureTarget& target() const noexcept { return target_; }
    void restart(); // reopen, e.g. after the default device changed

    State state() const noexcept { return state_.load(); }
    std::string deviceName() const;
    std::string error() const;

private:
    struct Opened;
    void run();
    bool open(Opened& opened, std::string& error);
    void setStatus(State state, std::string error, std::string name = {});

    CaptureTarget target_;
    Sink sink_;
    HANDLE stopEvent_ = nullptr;
    HANDLE restartEvent_ = nullptr;
    std::atomic<State> state_{State::Starting};
    mutable std::mutex statusMutex_;
    std::string deviceName_;
    std::string error_;
    std::thread thread_;
};

// Converts QPC ticks to the 100 ns units WASAPI timestamps use.
int64_t ticksToHns(int64_t ticks) noexcept;

} // namespace dk::audio
