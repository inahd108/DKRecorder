#pragma once

#include <cstdint>

#include <windows.h>

namespace dk {

// Paces a loop to a target rate on a high-resolution waitable timer. It doesn't rely on
// timeBeginPeriod, which Windows 11 ignores for hidden or minimized processes. Deadlines are absolute,
// so jitter doesn't accumulate. If the loop falls more than a frame behind, it resyncs instead of bursting.
class FramePacer {
public:
    explicit FramePacer(double fps);
    ~FramePacer();
    FramePacer(const FramePacer&) = delete;
    FramePacer& operator=(const FramePacer&) = delete;

    void setFps(double fps);
    double fps() const noexcept { return fps_; }

    // Blocks until the next deadline. Returns false if the deadline had already passed (late frame).
    bool wait();

private:
    HANDLE timer_ = nullptr;
    double fps_ = 60.0;
    int64_t periodTicks_ = 0;
    int64_t nextDeadline_ = 0;
};

} // namespace dk
