#include "common/frame_pacer.h"

#include "common/clock.h"

#include <algorithm>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

namespace dk {

FramePacer::FramePacer(double fps) {
    timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer_) {
        // High-resolution timers need Windows 10 1803+. Fall back to a normal timer.
        timer_ = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
    }
    setFps(fps);
}

FramePacer::~FramePacer() {
    if (timer_) {
        CloseHandle(timer_);
    }
}

void FramePacer::setFps(double fps) {
    fps_ = std::clamp(fps, 1.0, 1000.0);
    periodTicks_ = static_cast<int64_t>(static_cast<double>(clock::frequency()) / fps_);
    nextDeadline_ = 0;
}

bool FramePacer::wait() {
    const int64_t now = clock::nowTicks();
    if (nextDeadline_ == 0) {
        nextDeadline_ = now + periodTicks_;
    }

    bool onTime = true;
    const int64_t remaining = nextDeadline_ - now;
    if (remaining > 0) {
        // Relative due time in 100 ns units (negative = relative).
        const int64_t hundredNs = clock::ticksToNs(remaining, clock::frequency()) / 100;
        LARGE_INTEGER due;
        due.QuadPart = -std::max<int64_t>(hundredNs, 1);
        if (timer_ && SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE)) {
            WaitForSingleObject(timer_, INFINITE);
        } else {
            Sleep(static_cast<DWORD>(hundredNs / 10'000));
        }
    } else {
        onTime = false;
    }

    nextDeadline_ += periodTicks_;
    const int64_t after = clock::nowTicks();
    if (nextDeadline_ < after) {
        // More than one frame behind: resync rather than presenting a burst of catch-up frames.
        nextDeadline_ = after + periodTicks_;
    }
    return onTime;
}

} // namespace dk
