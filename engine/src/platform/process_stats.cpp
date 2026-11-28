#include "platform/process_stats.h"

#include "common/clock.h"

#include <windows.h>
#include <psapi.h>

namespace dk::platform {

namespace {
uint64_t processCpu100ns() {
    FILETIME creation, exit, kernel, user;
    if (!GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user)) {
        return 0;
    }
    auto toU64 = [](FILETIME ft) { return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime; };
    return toU64(kernel) + toU64(user);
}
} // namespace

ProcessStatsSampler::ProcessStatsSampler() {
    processors_ = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    if (processors_ == 0) {
        processors_ = 1;
    }
    lastCpu100ns_ = processCpu100ns();
    lastWallTicks_ = clock::nowTicks();
}

ProcessStatsSample ProcessStatsSampler::sample() {
    ProcessStatsSample s;

    const uint64_t cpu = processCpu100ns();
    const int64_t wall = clock::nowTicks();
    const double wall100ns = static_cast<double>(clock::ticksToNs(wall - lastWallTicks_, clock::frequency())) / 100.0;
    if (wall100ns > 0) {
        s.cpuPercent = 100.0 * static_cast<double>(cpu - lastCpu100ns_) / (wall100ns * processors_);
    }
    lastCpu100ns_ = cpu;
    lastWallTicks_ = wall;

    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
        s.workingSetMB = static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
        s.privateMB = static_cast<double>(pmc.PrivateUsage) / (1024.0 * 1024.0);
    }
    return s;
}

} // namespace dk::platform
