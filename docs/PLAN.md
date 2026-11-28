# DKRecorder: build plan

## Context

You want a screen, game, audio and webcam recorder and streaming studio that can compete with OBS Studio, NVIDIA App (ShadowPlay), Medal and Streamlabs. It should cost less performance in-game than OBS and have a clean, professional UI. The project folder started empty, so this is a new project.

**Your machine is the reference test rig:**
- Windows 11 (build 26300), i7-8750H, 32 GB RAM.
- Hybrid laptop graphics: Intel UHD 630 with QuickSync, plus NVIDIA RTX 2070 (Turing NVENC: H.264 and HEVC, no AV1).
- Installed: git, Node, Python 3.10, .NET runtime (no SDK), FFmpeg 9 CLI.
- Missing: MSVC, CMake, vcpkg, .NET SDK.
- The only Windows SDK is 19041, which is too old for the newer capture APIs.

**Positioning (updated 2026-11-27):** a **general-purpose** screen, audio and webcam recorder and streaming studio, for tutorials, meetings, demos, any app, streams and games. Its edge is that it never makes your PC feel laggy. Gaming is one strength (game capture, clip buffer, game impact meter), not the whole identity. So capture modes are first-class from Phase 1: **Screen, Window, Region, Game**. Scenes ship with general presets (Tutorial, Meeting, Gameplay, Starting soon), and the UI uses a custom, professional design language instead of stock Windows controls (direction chosen from the UI-directions canvas).

**Scale, honestly:** OBS has more than ten years of work behind it. The strategy is to win quick-capture users first (screen recording, clips, meetings) with a recorder that's faster, lighter and nicer than the alternatives. Then we add the studio and streaming features that win over OBS streamers.

---

## 1. How we beat OBS (not just match it)

| Area | OBS today | DKRecorder |
|---|---|---|
| **App footprint while gaming** | A full Qt app stays open | A **headless engine** of about 30–60 MB runs the replay buffer and recording. The UI can be **fully closed** while you play, and the tray lives in the engine |
| **Laptop GPU use** | Encodes on the GPU you pick; display capture often shows a black screen on Optimus laptops | **iGPU encode mode**: capture, convert and encode on the Intel GPU with QuickSync, so the game's NVIDIA GPU is never touched. The wizard measures both modes and picks one |
| **Per-frame work** | Re-renders the canvas on every tick | **Pass-through path**: with a single full-screen source, the captured texture goes straight to color conversion and the encoder with no composite. Multi-source scenes only render **when a source has a new frame** |
| **Preview cost** | The preview renders inside the app | The preview goes straight to the screen through a composition swapchain, so the UI does **zero per-frame work**. It drops to 0 fps when hidden or closed |
| **Proof** | None | A built-in **game impact meter**, using the PresentMon ETW (Windows event tracing) data, shows how many fps the recorder costs |
| **Instant replay** | A replay buffer that's off by default, with settings scattered around | **Always-on clip buffer** that auto-starts when a game is focused. Saves on a hotkey or controller combo with a sound cue. Has a RAM or disk ring and a clip library with lossless trim |
| **Audio** | Per-app capture, set up manually | Game, voice chat, mic and music each on their own **multitrack** file track by default, and game audio follows the detected game |
| **Setup** | Manual tuning plus an auto-config wizard | One-minute wizard that benchmarks the encoders on your hardware |
| **Multistream and vertical** | WebRTC simulcast and partial canvas support, but no simple multi-platform multistream (needs a plugin) | Built in: one encode sent to many destinations, plus a 9:16 vertical canvas or export (later phases) |

**Honest parity:** NVENC is the same chip for everyone. WGC capture cost is about the same as OBS's WGC mode, and OBS's hook-based game capture can be marginally cheaper (we avoid hooks for anti-cheat safety, see section 4). HDR, per-app audio and hybrid MP4, OBS's default since 32.0, are things we match rather than beat.

NvFBC is NVIDIA's capture path and isn't available to third parties on GeForce. So against ShadowPlay the goal is to **match its game impact and beat it on features**.

## 2. Measurable targets (your laptop, PresentMon, against OBS with identical settings)

| Metric | Target |
|---|---|
| Average fps loss vs no recorder (1440p60 HEVC, clip buffer on) | ≤ 3%, and better than OBS |
| 1% lows loss | ≤ 5%, and better than OBS |
| Engine CPU while recording | < 2% |
| Dropped or lagged frames in a 30-minute run | 0 |
| Engine RAM, excluding the clip buffer | < 80 MB (UI closed) |
| Cold start | < 1.5 s |
| A/V drift over 30 minutes | < ±10 ms |
| Installer size | < 80 MB |

---

## 3. Tech stack

- **Engine `dkengine.exe` (C++20, headless process).** It handles all capture, mixing, encoding and outputs, plus the tray icon and hotkeys. C++ is the right language because every vendor SDK and sample is C/C++ (WGC, NVENC, AMF, oneVPL, WASAPI, Media Foundation), and the GPU debuggers (PIX, Nsight) work with it.
- **UI `DKRecorder.exe` (C# / .NET 10 LTS + WinUI 3, unpackaged).** It gets a native Windows 11 Fluent look with a Mica backdrop and a custom dark theme. XAML draws cleanly *over* a `SwapChainPanel`, so transform handles and menus can sit on top of the live preview.
- **Cross-process zero-copy preview.** The engine creates a DirectComposition surface handle, presents into it, and the UI attaches it with `ISwapChainPanelNative2::SetSwapChainHandle`. Windows does any cross-GPU copy, which matters on hybrid laptops.
- **IPC:**
  - Named pipe carrying JSON commands and events. The same protocol is later exposed over WebSocket for Stream Deck and remote control.
  - Shared memory for 30 Hz meters and stats.
- **Fallback:** if the week-1 spike shows cross-process preview misbehaving, the engine loads as a DLL inside the UI process. Nothing else changes.
- **Build:**
  - Engine: CMake + Ninja + MSVC, vcpkg manifest mode, and HLSL shaders compiled at build time.
  - UI: `dotnet build`, with the Windows App SDK from NuGet.
- **GPU API:** Direct3D 11. Every capture and encode SDK takes D3D11 textures natively.

Rejected:
- **Qt QML:** the UI would have to redraw every preview frame and be on the same GPU as the engine, and it carries LGPL relinking obligations.
- **Electron or Tauri:** the WebView takes 150–300 MB and runs its own GPU process, which competes with the game. This is Streamlabs' known weakness.

## 4. Architecture

```
 DKRecorder.exe (WinUI 3, closable)            dkengine.exe (C++, headless, tray)
 ┌──────────────────────────────┐  named pipe  ┌──────────────────────────────────────────────┐
 │ Studio · Clips · Settings    │◀───JSON─────▶│ EngineHost (commands/events) · Tray · Hotkeys │
 │ Wizard · Performance         │  shared mem  │ GameDetector · AdapterSelector · ImpactMeter  │
 │ SwapChainPanel ◀─ DComp surface handle ─────│ PreviewPresenter                              │
 └──────────────────────────────┘              │                                               │
                                               │ Capture ─▶ [pass-through | compositor] ─▶ NV12│
                                               │  WGC game/window/monitor, MF webcam,          │
                                               │  image/text/color      ─▶ Encoders            │
                                               │                           NVENC·QSV·AMF·MF    │
                                               │ Audio: WASAPI mic · loopback · per-process    │
                                               │  ─▶ QPC clock ─▶ resample ─▶ mixer ─▶ AAC/Opus│
                                               │ Outputs: Recorder · ClipBuffer · Stream       │
                                               └──────────────────────────────────────────────┘
```

**Video path (fully on the GPU):**
1. **Capture.** Windows.Graphics.Capture (WGC) captures games, windows and monitors. It uses a free-threaded frame pool with 2–3 buffers and releases frames immediately. It sets `IsBorderRequired=false`, an optional cursor, and `MinUpdateInterval` equal to the output fps (`DirtyRegionMode` is used where available). There's no DXGI Desktop Duplication; WGC monitor capture avoids the classic laptop black-screen problem.
2. **Path choice.** A single full-screen source takes the **pass-through** path. Otherwise the **compositor** draws each source as a quad with transform and crop, filters run as pixel shaders, and a frame is only re-rendered when an input changed.
3. **Convert.** One shader pass (or `ID3D11VideoProcessor`, whichever measures cheaper per vendor) scales and converts to NV12 or P010. It writes into a ring of textures the encoder has already registered.
4. **Encode.**
   - Encoders: NVENC through `nvEncodeAPI` in async mode, Intel QuickSync through oneVPL, AMD AMF, and the Media Foundation H.264/HEVC encoders as a universal fallback.
   - Outputs with matching settings share one encoder.
   - Device-lost (TDR) recovery rebuilds the pipeline without losing the clip buffer.
5. **Preview.** A separate tap presents to the composition swapchain at up to 60 fps. It runs only while the UI is visible.

**GPU placement (hybrid laptops):**
- `AdapterSelector` finds which GPU drives the captured monitor (`MonitorFromWindow` matched to the DXGI outputs). It finds which GPU the game renders on from the PDH "GPU Engine" counters, which give process ID plus adapter ID.
- It always picks adapters by ID, never "default".
- **Modes:**
  - *Quality*: NVENC on the dGPU.
  - *Lowest impact*: QuickSync on the iGPU, which also keeps the dGPU asleep on battery.
- The UI runs on the iGPU (a per-app GPU preference); webcam decode and background removal are kept off the game's GPU.

**Audio path:**
- WASAPI, event-driven, with one thread per device (MMCSS "Pro Audio").
- Sources: mic, device loopback, and per-process loopback (`AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK`, include or exclude a process tree).
- Everything runs on one QPC clock. A speexdsp resampler (BSD) corrects device drift.
- Mixer: 10 ms ticks at 48 kHz float.
- Filters: RNNoise, gate, compressor, limiter, gain and EQ.
- Meters: peak, RMS and LUFS.
- Encoders: Media Foundation AAC (FFmpeg native AAC as a fallback) and Opus, up to 6 tracks.

**Webcam:**
- Media Foundation Source Reader with a DXGI device manager, so MJPEG is decoded in hardware.
- Crop, chroma key, rounded mask and border.
- Later: background blur or removal through ONNX Runtime + DirectML with an Apache-2.0 model (license checked from the model card).

**Outputs:**
- **Record:** MKV or hybrid MP4 (crash-safe, remuxed on stop) through an LGPL build of libavformat. Multitrack, split by time or size.
- **Clip buffer:** a ring of encoded packets, keyframe-aligned with an IDR every 1 s. Default RAM ring is 2 minutes; an optional disk ring allows 10–30 minutes.
- **Stream:**
  - RTMP/RTMPS (Enhanced RTMP for HEVC) and SRT. WHIP comes later through libdatachannel; FFmpeg's WHIP muxer is still experimental.
  - Adaptive bitrate changes the encoder settings live with no IDR, plus a frame-drop policy.
  - Multistream: one encode sent to many destinations.

**Scheduling and power:**
- The video tick runs on a high-resolution waitable timer. Windows 11 ignores `timeBeginPeriod` from hidden processes, so we don't rely on it.
- Stages hand off through lock-free SPSC queues and fenced texture pools, with no allocation in hot paths.
- The engine opts out of EcoQoS (power throttling); the UI is allowed to be throttled while hidden.
- Raised GPU priority is **opt-in only**: it needs admin and trades game fps for recording smoothness.

**Anti-cheat safety:**
- No DLL injection, hooks or kernel drivers.
- The game process is opened only with limited query rights.
- Hotkeys use `RegisterHotKey` or Raw Input plus XInput/GameInput, never low-level keyboard hooks.
- There are no top-most overlay windows over fullscreen games, since they can stop the game presenting directly. Clips are confirmed with a sound cue, and a toast only when it won't affect presentation.
- WGC can't capture true exclusive-fullscreen (some older games) or windows that block capture. We detect black or stalled frames and guide the user to borderless.

## 5. UI design

- **Look:** Fluent and Mica, dark-first with a light theme, one accent color, flat surfaces, hairline borders, and red only for live and recording states. Inter or Segoe UI Variable, Fluent System Icons (MIT), and 8-pt spacing. Theme tokens live in `Themes/Tokens.xaml`.
- **Screens:**
  - **Studio**: preview with on-canvas handles, scenes, sources, mixer, Clip/Record/Go live, and a stats bar.
  - **Clips**: library grid with game tags, player, lossless trim, and export presets (Discord size limit, Shorts/TikTok 9:16 with facecam crop).
  - **Settings**: General, Video, Audio, Output, Stream, Hotkeys, Advanced.
  - **First-run wizard**: detects GPUs, runs a 5 s benchmark of each encoder, then chooses between Quality and Lowest impact.
  - **Performance**: game impact meter and per-stage latency.
  - Plus a tray menu.
- Keyboard-first, correct at high DPI, screen-reader friendly, and every string kept in resource files.

## 6. Project layout

```
DKRecorder/
  engine/                     # C++20, CMake + vcpkg
    CMakeLists.txt  CMakePresets.json  vcpkg.json
    src/ common/ gpu/ capture/ audio/ camera/ scene/ encode/ output/ platform/ ipc/ preview/
    shaders/                  # HLSL → embedded bytecode
    tests/                    # Catch2 unit + pipeline tests
  ui/DKRecorder.UI/           # C# WinUI 3: Views/, Controls/, Themes/, Services/EngineClient.cs
  protocol/                   # IPC message schema shared by both sides
  tools/stressgame/           # tiny uncapped D3D11 GPU-load app for reproducible benchmarks
  bench/                      # PresentMon scripts + markdown report generator
  installer/
```

First files to create:
- `engine/src/gpu/adapter_selector.cpp`
- `engine/src/capture/wgc_capture.cpp`
- `engine/src/preview/composition_preview.cpp`
- `engine/src/encode/nvenc_encoder.cpp`
- `engine/src/encode/qsv_encoder.cpp`
- `engine/src/output/recording_output.cpp`
- `ui/DKRecorder.UI/Controls/PreviewPanel.xaml`
- `ui/DKRecorder.UI/Views/StudioPage.xaml`

## 7. Dependencies and licensing

Every dependency stays **permissive, MPL or LGPL**, so you can still choose open source or commercial later:
- Windows App SDK and .NET (MIT), CommunityToolkit.Mvvm (MIT)
- An LGPL build of FFmpeg: libavformat and swresample as shared DLLs, built with `--disable-gpl --disable-nonfree`, with notices shipped
- nv-codec-headers, AMF and libvpl (MIT); spdlog, nlohmann-json and PresentMon (MIT); RNNoise and speexdsp (BSD); libsrt and libdatachannel (MPL-2.0); ONNX Runtime (MIT); Catch2 (BSL)
- **Avoid:**
  - x264 (GPL), so the software fallback is Media Foundation's encoder.
  - FDK-AAC.
  - Robust Video Matting (GPL-3).
  - NVIDIA Maxine/Broadcast SDK, unless its EULA fits.
  - Copying anything from OBS (GPL-2). We clean-room everything.
- Your installed FFmpeg CLI is a GPL "full" build. It's fine for test analysis, but we never ship it.
- H.264, HEVC and AAC patents are separate from code licenses. Get legal advice before any paid launch.

## 8. Roadmap (every phase ends in something you can run)

| Phase | Scope | Exit criteria |
|---|---|---|
| **0. Foundation and spikes** | Toolchain, repo, engine and UI skeletons, IPC. **Spike A**: engine-presented preview inside a WinUI `SwapChainPanel` with XAML overlaid. **Spike B**: `stressgame` + PresentMon harness, with OBS baseline numbers recorded | Spike A works, or the in-process fallback is chosen. Baseline table in `bench/` |
| **1. Video core** | AdapterSelector, WGC capture with **Screen, Window, Region (crop of a monitor) and Game** modes, cursor capture, pass-through path, NV12 shader, NVENC + QuickSync, MKV/hybrid-MP4 recording, live preview | 10-minute 1440p60 recording, 0 dropped frames, engine CPU < 2%, in both GPU modes |
| **1b. Display-GPU placement (from Phase 1 measurements)** | Intel QuickSync encoder (oneVPL or MF hardware MFT), AMF next. "Automatic" places capture *and* encode on the GPU that drives the captured monitor. See `docs/phase1-findings.md`: capturing on the non-display GPU cost 13–15% fps, while the display GPU cost 2.2% | Game fps loss ≤ 3% while recording on the reference laptop |
| **2. Audio** | WASAPI mic and loopback, per-process capture, mixer, meters, AAC, A/V sync, multitrack | Automated sync test within ±10 ms over 30 min, 4 separate tracks. *Status: built; desktop audio +10 ms with no drift over the short runs; the 30-min run is pending (`docs/phase2-findings.md`).* |
| **3. Clipper MVP (v0.1)** | Clip buffer with the UI closed, auto-start on game focus, hotkeys and controller combo, sound cue, game detection and per-game profiles, wizard, clips library with lossless trim, game impact meter, tray, MF fallback and AMF encoders, TDR recovery | **Benchmark report meets section 2 and beats OBS.** Clip flow at least as good as ShadowPlay. *Status: clip buffer with the UI closed, Alt+F10 hotkey, sound cue and the shared encoder are done (`docs/phase3-findings.md`); the rest is pending.* |
| **4. Studio and streaming basics** | Multi-source scenes, on-canvas transform, crop and snap, image, text, color and webcam sources, filters (chroma key, color, LUT, mask), transitions, undo/redo, RTMP(S)/Enhanced RTMP + SRT to one destination | Build a typical streamer layout without docs and stream it for 2 hours without problems. *Status: RTMP(S) streaming (its own CBR encoder, reconnect, backlog dropping) and GPU scenes with capture, image, text and colour layers are built and tested against a local server (`bench/stream-test.ps1`). The Studio layout edits scenes and layers, with webcam layers and dragging and resizing on the preview. Clip trimming (from Phase 3) is in the clip view. Crop, filters, transitions, undo and SRT are next; the 2-hour real-service stream and a live webcam check are pending.* |
| **5. Advanced streaming** | Multistream, adaptive bitrate, stream-health view, WHIP, browser source for alerts (CEF in a separate low-priority process, downloaded on demand) | Stable 2-hour stream to Twitch and YouTube at once |
| **6. Creator tools** | 9:16 canvas and export, RNNoise, webcam background removal, HEVC 10-bit/HDR, virtual camera (`MFCreateVirtualCamera`), disk clip ring | One-click Shorts export with facecam |
| **7. Ship** | Installer, auto-update, code signing (Azure Trusted Signing) and Defender submissions, crash reporting, OBS scene import, WebSocket API (Stream Deck), docs, localization | Public beta |

**Not planned for now:** plugin API, NDI, studio mode, social upload, AV1 (your GPU can't encode it, so it's added when test hardware is available), and hook-based game capture.

## 9. Verification

- **Unit tests (Catch2 / xUnit):**
  - Engine: transform math, ring buffers, QPC-to-media-time mapping, resampler drift, keyframe-aligned clip trimming, config round-trips.
  - UI: the IPC client.
- **Pipeline tests with ground truth:**
  - A test-pattern source draws a per-frame barcode and flashes together with an audio click every second.
  - We record it, then `ffprobe`/`ffmpeg` scripts check the exact frame count, that no frames are duplicated or missing (barcode decode), that the A/V offset is under 1 frame, and that the duration is correct.
  - These run under `ctest`.
- **Benchmark (`bench/run.ps1`):**
  - Runs `tools/stressgame` or a real game under PresentMon in four conditions: baseline, DKRecorder in Quality mode, DKRecorder in Lowest-impact mode, and OBS.
  - Each run takes several passes and reports average fps, 1% lows, GPU busy time, the present mode, and engine CPU, GPU and RAM.
- **Robustness:**
  - An 8-hour soak test with memory flat and no drift.
  - Unplug the webcam or mic mid-recording, sleep and resume, change resolution, and alt-tab out of fullscreen.
  - Force a TDR with `dxcap -forcetdr`.
  - Hybrid-laptop matrix: internal screen vs. HDMI, battery vs. plugged in, and a game running on the iGPU.
- **Manual UI pass:** each phase is checked in the running app at 100%, 150% and 200% scaling, in dark and light themes.

## 10. Top risks

1. **WGC gaps or game impact** (exclusive fullscreen, forcing the game out of direct presentation). Mitigation: a PresentMon check of present mode on about 20 popular games during Phase 1, and borderless guidance.
2. **"Better than OBS" can't be shown.** Mitigation: the harness and OBS baseline in Phase 0, and the structural wins (closed UI, pass-through path, iGPU mode, idle preview).
3. **Wrong-GPU bugs on hybrid laptops.** Mitigation: AdapterSelector plus the test matrix on your own machine.
4. **Cross-process preview or WinUI 3 rough edges.** Mitigation: Spike A in week 1, with the in-process DLL as a fallback.
5. **Encoder and driver fragility** (TDRs, the GeForce NVENC session limit, vendor quirks; AMF can't be tested on your hardware). Mitigation: capability probing, fallbacks, crash-safe containers, and AMD testers.
6. **A/V drift over long sessions or across device changes.** Mitigation: a single clock, resamplers and soak tests.
7. **Scope creep chasing OBS parity.** Mitigation: the hard MVP cut at Phase 3.
8. **Distribution** (SmartScreen and antivirus flags on a screen, audio and hotkey app). Mitigation: code signing and Defender submissions before any public build.

## 11. Dev environment setup (about 10 GB, done only with your OK)

Installed with `winget`:
- Visual Studio Build Tools 2022 or 2026, with the "Desktop development with C++" workload and **Windows 11 SDK 10.0.26100**. CMake and Ninja are included. Free for individuals and small teams.
- **.NET 10 SDK**, since only the runtime is installed now. The Windows App SDK comes from NuGet.
- **vcpkg**, as a git clone into `C:\dev\vcpkg`.
- **PresentMon**, plus optionally RenderDoc or PIX for GPU debugging.
- Optionally, OBS Studio for the baseline comparison, if it isn't installed already.

## 12. First steps after approval

1. Install the toolchain (section 11) and confirm both `cmake --preset debug` and `dotnet build` work.
2. Run `git init`, create the skeletons and IPC layer, then do Spike A (preview inside the WinUI window) and Spike B (benchmark harness plus OBS baseline).
3. Phase 1: the first WGC frame in the preview, then the first NVENC and QuickSync recordings on your laptop.
