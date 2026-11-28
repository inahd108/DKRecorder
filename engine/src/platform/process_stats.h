#pragma once

#include <cstdint>

namespace dk::platform {

struct ProcessStatsSample {
    double cpuPercent = 0.0;     // share of the whole machine (all logical processors), 0-100
    double workingSetMB = 0.0;
    double privateMB = 0.0;
};

// Samples this process's CPU usage since the previous call, plus current memory. Not thread-safe:
// use one sampler per polling thread.
class ProcessStatsSampler {
public:
    ProcessStatsSampler();
    ProcessStatsSample sample();

private:
    uint64_t lastCpu100ns_ = 0;
    int64_t lastWallTicks_ = 0;
    unsigned processors_ = 1;
};

} // namespace dk::platform
