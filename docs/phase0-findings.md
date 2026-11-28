# Phase 0 findings (2026-11-26, reference laptop)

Machine: i7-8750H, Intel UHD 630 + RTX 2070 (MUX-less hybrid), Windows 11 build 26300, 125% scaling.
Debug builds.

## Spike A: cross-process preview works

- The engine presents into a DirectComposition surface (`DCompositionCreateSurfaceHandle` +
  `IDXGIFactoryMedia::CreateSwapChainForCompositionSurfaceHandle`). It duplicates the handle into the UI,
  which binds it with `ISwapChainPanelNative2::SetSwapChainHandle`. XAML overlays draw on top as intended.
- It works on **both** GPUs: on the RTX 2070, whose frames DWM copies to the Intel-driven display, and on
  the UHD 630. Switching GPUs at runtime re-attaches in under a second.
- `IDXGISwapChain2::SetMatrixTransform(1/scale)` works on surface-handle swapchains, so the
  physical-pixel buffer maps exactly at 125%.
- Gotcha: WinUI 3's `ISwapChainPanelNative2` IID is `88fd8248-10da-4810-bb4c-010dd27faea9`, not
  UWP's `D5A2F60C-…`. The UWP IID fails with E_NOINTERFACE. Source of truth:
  `microsoft.windowsappsdk.winui/<ver>/include/microsoft.ui.xaml.media.dxinterop.h`.
- Engine footprint with a 60 fps preview: about 0.4% CPU. Working set is about 65 MB with the preview on
  the RTX and about 36 MB on the UHD 630 (debug build, D3D12 UMA probe included).
- Closing the UI detaches the preview, and the engine keeps running. A third-party pipe client can drive
  the protocol, and `engine.shutdown` exits cleanly.

## Topology on this laptop

- The UHD 630 owns the only display output. The RTX 2070 has none (MUX-less).
- Uncapped rendering on the RTX (stressgame, 720p, load 64, ~1570 fps) kept the **UHD 630 about 74%
  busy** with the cross-adapter present copy. This is direct evidence that "Lowest impact" (QuickSync on
  the iGPU) competes with the display copy on MUX-less laptops. Phase 1 must benchmark both modes here
  instead of assuming the iGPU path wins.
- stressgame at load 1024 holds the RTX at 99% (about 263 fps at 720p), the right regime for recorder
  benchmarks.

## Spike B status

- The harness, stressgame and PresentMon 2.6 CLI flags are verified.
- **Not done:** recording the OBS baseline. PresentMon needs an elevated terminal or membership in
  *Performance Log Users*, so these runs have to be started by you.
