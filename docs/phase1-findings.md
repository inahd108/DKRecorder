# Phase 1 findings (2026-11-27, reference laptop)

Machine: i7-8750H, Intel UHD 630 (drives the display) + RTX 2070 (MUX-less), 1920×1080 panel, Windows 11
build 26300. Debug engine build.

## What works

- **Capture** (Windows.Graphics.Capture): Screen, Window (picker) and Game. Game follows the full-screen
  foreground app and locked onto a borderless game about 1 s after launch, with no clicks. Capture runs
  at 58–60 fps, capped by `MinUpdateInterval`.
- **Preview** shows the real capture through the cross-process composition surface: 60 fps, never
  blocks the pipeline.
- **Recording**: NVENC H.264 (or HEVC), constant quality, written as a crash-safe fragmented MP4 and
  remuxed to a faststart MP4 in the background (about 50 ms for 13 s).
  - ffprobe: H.264 High, 1920×1080, 60/1, BT.709 limited range, exact frame count, keyframe first,
    16.67 ms frame spacing, decodes with zero errors.
  - **0 dropped frames** in every run, including while a game held the GPU at 99%.
- **Headless recording**: closing the UI doesn't stop a recording. It can be stopped later over the
  protocol.
- Engine CPU: ~0.5–1% while previewing and 1–2.6% while recording (debug build).

## The big finding: on hybrid laptops, capture on the display GPU

stressgame (borderless 1080p, load 1024, GPU-bound on the RTX 2070), average fps over 10 s:

| Run | Game fps | Cost |
|---|---|---|
| A: game alone | 116.9 | — |
| E: capture on NVIDIA, preview only | 101.9 | −12.8% |
| F: capture whole screen on NVIDIA + NVENC record, UI closed | 100.0 | −14.5% |
| B: capture game window on NVIDIA + record, preview open | 98.6 | −15.7% |
| C: same, UI closed | 99.2 | −15.1% |
| **D: capture on Intel (display GPU), preview only** | **114.3** | **−2.2%** |

- **Encoding is cheap.** NVENC plus the NV12 conversion add only about 2% (E vs C). The preview is
  nearly free (B vs C).
- **Capturing on the GPU that doesn't drive the display is expensive.** DWM composites on the Intel GPU,
  so every captured frame has to be copied back to the NVIDIA GPU over PCIe while the game is saturating
  it. Window vs. whole-screen capture makes no difference (F vs C).
- Capturing on the display GPU is already inside the ≤3% target (D).

## Phase 1b result: QuickSync on the display GPU (same day)

"Automatic" now places capture and encoding on the GPU that scans out the captured monitor. On this
laptop that's the Intel GPU, which records through Intel Quick Sync Video. That's the driver's Media
Foundation encoder MFT, picked with `MFTEnum2` + `MFT_ENUM_ADAPTER_LUID`, with D3D11 textures in and no
CPU copies.

| Run (same stressgame setup) | Game fps | Cost |
|---|---|---|
| A: game alone | 116.6 | — |
| G: QuickSync recording, preview open | 114.7 | **−1.6%** |
| H: QuickSync recording, UI closed | 113.1 | **−3.0%** |
| *before: NVIDIA capture + NVENC* | *~99* | *−15%* |

G and H differ by run-to-run noise (about ±1.5% with this title-sampling method).

- Files: H.264 High 1080p60, exact frame counts, 0 dropped, 0–1 lagged per run, clean decodes.
- Release engine while recording headless: **CPU 0.31%**.
- Memory: see "Phase 1c" below (a leak, now fixed).
- Timestamps now come from the wall clock (late render ticks are counted as "lagged" instead of making
  video run fast), and the encoder opens outside the render lock (no more 740 ms preview stall at start).
- Crash safety confirmed by accident: an engine killed mid-recording left a 366 s `.part.mp4` that plays
  to its last complete fragment. Next: offer to recover leftover `.part.mp4` files on startup.

## Phase 1c: memory leak fixed, AMD path hardened (same day)

**The leak.** Each QuickSync recording leaked about 75 MB of RAM and 27 MB of GPU memory. Private memory
went 101 → 220 → 294 → 368 → 442 MB over four recordings and never came back. The cause was that
asynchronous Media Foundation encoders hold a reference cycle with their own event queue. Without
`IMFShutdown::Shutdown()` and `IMFActivate::ShutdownObject()` the encoder, its driver session and our
D3D11 device were never freed. NVENC was not affected.

**Fixes:**
- The MF encoder shuts down properly (`IMFShutdown`, `ShutdownObject`, and resetting the DXGI device manager).
- Zero-copy input. The MFT now reads the recorder's NV12 frames directly instead of a second ring of 5
  copies. Each frame is handed back when its encoded output comes out (`VideoEncoder::retainsInputs`,
  `setInputReleased`). The recorder has 6 input frames.
- After a recording, the engine calls `IDXGIDevice3::Trim` and trims its working set, so the idle tray
  process returns its pages.
- The periodic memory log is now at debug level. Stage lines (encoder opened, recording ended, pipeline
  stopped) stay at info.

**After the fix** (release engine, `leak-test.ps1` / `mem-stages.ps1` in the session scratchpad, 1080p60):

| Stage (private MB) | Intel QuickSync | NVIDIA NVENC |
|---|---|---|
| Engine idle | 41 | 41 |
| Preview running | 76–82 | 91 |
| Recording | 211 | 168 |
| After recording 1 / 2 / 3 / 4 (preview on) | 163 / 137 / 161 / 141 | 101 / 169 / 168 |
| Everything stopped | 120–148 | 66–71 |

- **No growth across recordings** on either GPU. GPU memory holds at 60 MB on Intel instead of climbing.
- On Intel, about 80 MB stays after the first recording, even with the pipeline stopped. This is the
  Intel media driver's one-time state. It doesn't grow, and neither `HeapCompact` nor unloading the
  encoder DLL (`CoFreeUnusedLibrariesEx`) reclaims it meaningfully, so both experiments were reverted.
- Recording on the iGPU is still above the 80 MB target (211 MB). About 130 MB of that is the Intel
  encoder session itself (driver allocations, not our buffers). It's on the list for Phase 3 tuning.

**AMD.** The CPU vendor doesn't matter; the GPU does. Radeon cards and Ryzen APUs' Radeon graphics use
the same Media Foundation code as QuickSync, through AMD's driver MFT. That path is verified end to end
on Intel. Hardening for vendor differences:
- Keyframes are detected from the bitstream (IDR / IRAP NAL types), not only from `MFSampleExtension_CleanPoint`.
- `MF_E_NOTACCEPTING` from `ProcessInput` waits for the next `METransformNeedInput` and retries.
- If the first matching encoder fails to activate, the next one is tried, and the HRESULT is logged.
- Input frames are created with SRV binding where the GPU supports it, for MFTs that sample their input.
- A failed start no longer leaves an empty `.part.mp4`.

NVIDIA's own MFT can't stand in for AMD here. On this Optimus laptop `ActivateObject` returns
`E_UNEXPECTED` (0x8000FFFF), and Chromium skips NVIDIA's MFTs for similar reasons (crbug 1088650). That
doesn't affect users, because NVIDIA GPUs record through NVENC. **AMD hardware has not been tested yet**;
it needs a tester with a Radeon GPU or a Ryzen APU (`DK_FORCE_MF_ENCODER` is not needed there).

**Known item:** NVENC drops 3–6 frames when a recording starts within about a second of the pipeline
starting cold (the RTX waking from idle). Warm starts (preview running, as in the UI) drop none.

## Consequences for the plan

1. "Automatic" placement must pick **the adapter that scans out the captured monitor** for capture.
   On this laptop that's the Intel GPU, not the RTX. (`AdapterSelector::findAdapterForMonitor` already
   exists.)
2. The encoder must live on that same GPU, which makes **Intel QuickSync the top priority** (moved up
   from Phase 3). NVENC remains the right choice when the NVIDIA GPU drives the display: desktops,
   MUX-switched laptops, or an external monitor wired to the dGPU.
3. Benchmarks must always report which GPU captured, not just the encoder.

Method note: this A/B used the fps stressgame shows in its title, sampled every 500 ms, as a rough
tool that needs no admin rights. The PresentMon harness (`bench/`) is the authoritative measurement
and needs an elevated terminal.
