#pragma once

#include <dxgi1_4.h>

namespace dk::platform {

struct MemorySnapshot {
    double privateMB = 0.0;    // committed private memory of this process
    double workingSetMB = 0.0; // resident pages (includes shared DLL code)
    double gpuLocalMB = 0.0;   // DXGI "local" segment usage by this process (on iGPUs this is system RAM)
    double gpuNonLocalMB = 0.0;
};

// Process memory plus, when `adapter` is given, the video memory this process has allocated on it
// (IDXGIAdapter3::QueryVideoMemoryInfo). That includes surfaces the drivers allocate on our behalf,
// such as encoder reference frames.
MemorySnapshot sampleMemory(IDXGIAdapter3* adapter = nullptr);

// Hands back memory after heavy work (a recording) ends: asks the driver to free its temporary GPU
// allocations (IDXGIDevice3::Trim) and trims the working set. Safe to call any time.
void releaseIdleMemory(IUnknown* d3dDevice);

} // namespace dk::platform
