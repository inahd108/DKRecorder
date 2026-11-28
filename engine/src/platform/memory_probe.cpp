#include "platform/memory_probe.h"

#include <windows.h>
#include <psapi.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

namespace dk::platform {

MemorySnapshot sampleMemory(IDXGIAdapter3* adapter) {
    MemorySnapshot s;
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
        s.privateMB = static_cast<double>(pmc.PrivateUsage) / 1048576.0;
        s.workingSetMB = static_cast<double>(pmc.WorkingSetSize) / 1048576.0;
    }
    if (adapter) {
        DXGI_QUERY_VIDEO_MEMORY_INFO local{};
        DXGI_QUERY_VIDEO_MEMORY_INFO nonLocal{};
        if (SUCCEEDED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local))) {
            s.gpuLocalMB = static_cast<double>(local.CurrentUsage) / 1048576.0;
        }
        if (SUCCEEDED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &nonLocal))) {
            s.gpuNonLocalMB = static_cast<double>(nonLocal.CurrentUsage) / 1048576.0;
        }
    }
    return s;
}

void releaseIdleMemory(IUnknown* d3dDevice) {
    if (d3dDevice) {
        ComPtr<IDXGIDevice3> dxgi;
        if (SUCCEEDED(d3dDevice->QueryInterface(IID_PPV_ARGS(&dxgi)))) {
            dxgi->Trim();
        }
    }
    // Resident pages only. Committed memory is unchanged, so this never hides a leak from the private counter.
    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
}

} // namespace dk::platform
