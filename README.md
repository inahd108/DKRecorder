# DKRecorder

A high-performance screen, audio and webcam recorder and streaming studio for Windows, for tutorials,
meetings, any app, streams and games. It's built to never make your PC feel laggy, and to cost less
in-game performance than OBS.

**Run it:** `.\scripts\publish.ps1`, then `dist\DKRecorder\DKRecorder.exe`. For a quick dev build, use
`.\scripts\build.ps1` (see below).

- **`dkengine.exe`** (C++20): the headless engine that does capture, encoding, the clip buffer,
  streaming, the tray icon and hotkeys. It keeps running while the UI is closed.
- **`DKRecorder.exe`** (C# / WinUI 3): the studio UI, with three switchable layouts, each with its own
  skin: **Studio** (dense pro workspace), **Focus** (minimal stage with a capture dock) and
  **Console** (capture-first with an inspector). Switch in Settings, the View menu, or Ctrl+Shift+L.
  All controls are custom-styled (`Themes/Controls.xaml`, `Themes/Skins/*.xaml`), not stock Fluent. The live preview is presented by the engine
  straight into the UI's `SwapChainPanel` via a DirectComposition surface handle, so the UI does no
  per-frame work.

See [docs/PLAN.md](docs/PLAN.md) for the full architecture and roadmap, and
[protocol/README.md](protocol/README.md) for the engine–UI protocol.

## Status

Phase 0 (foundation and spikes):

- [x] Engine skeleton: logging, EcoQoS opt-out, single instance, tray icon
- [x] GPU adapter discovery and placement policy (quality vs lowest-impact, hybrid-laptop aware)
- [x] Named-pipe IPC (NDJSON, current-user DACL) and the UI client with auto-launch and reconnect
- [x] Spike A: engine-presented, cross-process preview in WinUI with XAML overlays (verified on both GPUs)
- [x] Spike B: `stressgame` + PresentMon benchmark harness
- [ ] OBS baseline numbers recorded in `bench/results` (needs an elevated terminal)

Phase 1 (video core):

- [x] Windows Graphics Capture: Screen, Window (picker), Game (follows the full-screen app)
- [x] GPU pipeline: video-processor scaling and NV12 conversion, live preview of the real capture
- [x] Recording to crash-safe MP4 (FFmpeg, LGPL), remuxed to faststart on stop
- [x] NVENC (NVIDIA) and QuickSync (Intel, via Media Foundation; AMD uses the same path)
- [x] Automatic placement on the GPU that drives the display: 1.6–3% game fps cost on the reference laptop
- [x] No memory growth across recordings (Media Foundation encoder leak fixed, zero-copy encoder input)
- [ ] Region capture UI, recovering `.part.mp4` after a crash, lower recording memory on iGPUs (211 MB)

Phase 2 (audio):

- [x] Desktop audio, microphone, and per-app audio that follows the captured window or game
- [x] Mixer with faders, mute and live meters in all three layouts; device choice in Settings
- [x] AAC multitrack MP4: the mix plus one named track per source, with correct encoder-delay edit lists
- [x] A/V sync test (`bench/av-sync.ps1`): desktop audio +10 ms with no measurable drift
- [ ] The 30-minute drift run, app audio's extra ~30 ms of Windows latency, noise suppression

Phase 3 (clipper), in progress:

- [x] Replay buffer: "Save last 2 min" (30 s to 5 min) from any layout, or **Alt+F10** from anywhere, even
  in a full-screen game with the window closed. A tone confirms the save. Clips are copied, not re-encoded.
- [x] Recording and the replay buffer share one encoder (a recording starts on a forced keyframe)
- [x] Light on games: QuickSync low-power mode, zero-copy capture, and the preview pauses behind full-screen
  apps. The engine's share of the Intel GPU's 3D engine fell from 35% to 7% (`bench/engine-load.ps1`)
- [ ] Auto-start on game focus, controller combo, clip library with trim, per-game profiles, first-run wizard

Phase 4 (studio and streaming), in progress:

- [x] Go live on Twitch, YouTube or any RTMP(S) server: its own constant-bitrate H.264 encoder next to
  recording and the replay buffer. It reconnects by itself, drops video (never audio) when the upload falls
  behind, and keeps the stream key encrypted for your Windows account (`bench/stream-test.ps1`)
- [x] Scenes with layers: capture, webcam, images, text and colour blocks, each with a position, size and
  opacity, drawn on the GPU. A capture-only scene skips the compositor entirely (pass-through)
- [x] Studio layout: scenes list, sources list (add, show/hide, reorder, delete), an inspector, and
  layers you drag and resize right on the preview (snapping to edges and centre lines). Console and Focus
  switch scenes, add layers and turn the webcam on or off
- [x] Clip view: play any recording, drag the ends of the timeline (or press I/O), and save a trimmed copy.
  It's copied, not re-encoded, and the original is never touched (`bench/trim-test.ps1`)
- [ ] Crop, filters (chroma key, LUT), transitions, undo, SRT, multistream

Findings: [docs/phase0-findings.md](docs/phase0-findings.md), [docs/phase1-findings.md](docs/phase1-findings.md),
[docs/phase2-findings.md](docs/phase2-findings.md), [docs/phase3-findings.md](docs/phase3-findings.md),
[docs/phase4-findings.md](docs/phase4-findings.md).

## Hardware support

What matters is the **GPU** that drives your screen, not the CPU brand. AMD Ryzen and Intel Core CPUs work
the same way.

| GPU | Encoder | Status |
|---|---|---|
| NVIDIA GeForce / RTX | NVENC | Tested (RTX 2070) |
| Intel UHD / Iris Xe / Arc | Quick Sync Video via Media Foundation | Tested (UHD 630) |
| AMD Radeon, Ryzen APU graphics | AMD's Media Foundation encoder (same code as Quick Sync) | Supported, **not yet tested on AMD hardware** |

Windows 10 2004 or later is required (Windows Graphics Capture); Windows 11 is recommended, since
Windows 10 draws a yellow border around captured content and only Windows 11 can turn it off. Only Windows
11 has been tested so far. Windows N editions also need the Media Feature Pack for Intel and AMD encoding.

## Prerequisites

```powershell
winget install --id Microsoft.VisualStudio.BuildTools --override "--passive --wait --norestart --add Microsoft.VisualStudio.Workload.VCTools --add Microsoft.VisualStudio.Component.VC.CMake.Project --add Microsoft.VisualStudio.Component.Windows11SDK.26100 --includeRecommended"
winget install --id Microsoft.DotNet.SDK.10
winget install --id Intel.PresentMon.Console
git clone https://github.com/microsoft/vcpkg.git C:\dev\vcpkg; C:\dev\vcpkg\bootstrap-vcpkg.bat -disableMetrics
```

`scripts\build.ps1` uses `C:\dev\vcpkg` unless `VCPKG_ROOT` is set.

## Build and run

```powershell
.\scripts\build.ps1 -Test        # engine (debug) + unit tests + UI
.\ui\DKRecorder.UI\bin\x64\Debug\net10.0-windows10.0.26100.0\win-x64\DKRecorder.exe
```

The UI starts the engine if it isn't running. To watch engine logs live, start it yourself first:
`build\debug\engine\dkengine.exe --console`. Logs are in `%LOCALAPPDATA%\DKRecorder\logs`.

## Layout

```
engine/          C++ engine (dkcore library + dkengine.exe) and Catch2 tests
ui/              WinUI 3 shell
protocol/        engine <-> UI message catalog
tools/stressgame reproducible GPU-bound workload for benchmarks
bench/           PresentMon harness and report generator
scripts/         build helpers
docs/            plan and spike notes
```

## Licensing

The license is undecided. Dependencies are kept permissive, MPL or LGPL (FFmpeg as LGPL DLLs) so
either open source or commercial stays possible. No GPL components (x264, OBS code) are used.
