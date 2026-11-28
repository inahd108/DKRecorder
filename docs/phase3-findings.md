# Phase 3 findings: the replay buffer (2026-11-27, reference laptop)

## How it works

- **One encode session, many outputs.** The recorder was split into an `EncodeSession` (NV12 slots,
  hardware encoder, AAC encoders) and the outputs it feeds: `FileRecording` and `ReplayBuffer`.
  - A recording started while the replay buffer runs adds itself to the same session. The session forces
    an IDR on the next frame (NVENC `FORCEIDR`, Media Foundation `AVEncVideoForceKeyFrame`), so the file
    starts right away, on a keyframe.
  - Packets are shared pointers: a frame that goes to both the buffer and a recording is stored once.
  - On Intel, a second encoder session would have cost ~130 MB more RAM (see phase 1).
- **Replay buffer.** A RAM ring of encoded packets: the chosen length plus 3 s, so a clip of the full
  length can always start on a keyframe (one every 2 s). It's capped at 768 MB; past that, the oldest
  packets go first.
- **Saving a clip:**
  - Snapshot the ring (shared pointers, so it's instant).
  - Write a regular faststart MP4 on a background thread, with no re-encode.
  - Shift timestamps so the clip starts at 0. Audio keeps the two AAC packets around the start that the
    decoder needs, and the edit list hides them.
- **Alt+F10**, registered with `RegisterHotKey` on the engine's main thread: no keyboard hook, so it's
  anti-cheat safe. It works with the UI closed and inside full-screen games. Two rising tones confirm a
  save; one low tone means nothing was saved (buffer off or still empty). No overlay window, so games
  stay in independent flip.
- **Lifecycle.** The buffer keeps capture, the encoder and audio running after the UI closes. The UI saves
  the on/off choice and the length (30 s, 1, 2 or 5 min), and restores them on every engine connect.

## Measurements (QuickSync, 1080p60, High)

| | Result |
|---|---|
| Buffer on → clip after 12 s | 12.3 s clip, every track present, all streams start at 0, first frame a keyframe |
| Recording 6 s while the buffer runs | One encode session in the log; the file starts on a forced keyframe at 0.000; 0 dropped |
| Second clip covering that recording | 21.5 s, as expected |
| Engine CPU with the buffer on | ~2% |
| Buffer memory | ~2.7 MB/s on a busy desktop at High (about 160 MB per minute); much less on calm content |

**A/V sync of clips and shared recordings** (`bench/av-sync.ps1 -Quiet -Shared`). The recording was made
while the buffer ran, then a clip was saved covering it, so both came from the same packets. For the
15 beeps the two files share, the per-beep offsets are identical to 0.1 ms (13 × 33.2 ms, then 2 × 16.6 ms).
The two values differ by exactly one video frame, which is the test app's flash phase. So the cutting and
timestamp shifting are exact. Absolute offsets vary from run to run (+10 to +36 ms) with the test app's
audio-period/vsync phase, as described in phase 2.

`-Quiet` is new: the beep plays at -50 dBFS (inaudible, still clear in loopback), and stressgame opens
behind other windows without taking focus. Window capture still sees a covered window, but not a
minimized one.

## Lag while clipping a game (2026-11-28)

**Report.** Clipping Fortnite felt laggy on the reference laptop (32 GB RAM).

**Not memory.** The engine used ~170 MB plus the replay buffer, a few hundred MB at most.

**The cause: the Intel GPU's 3D engine.** On a MUX-less laptop the RTX renders the game, but every frame
is handed to the Intel GPU, which composes the screen on its 3D engine. Measured with Windows'
per-process GPU counters (`bench/engine-load.ps1`, no admin rights), with the replay buffer capturing
moving content at 48 fps:

| Engine's share of the Intel GPU | Before | After |
|---|---|---|
| 3D engine (what screen composition needs) | **34.6%** | **6.8%** |
| 3D engine, UI open (preview) | 32.9% | 7.0% |
| Video encode block (dedicated hardware) | 19.8% | 27.8% |
| Engine CPU / private RAM | 1.0% / 167 MB | 0.8% / 152 MB |

On a static desktop the encoder alone was 22% of the 3D engine. With a preview only and no encoder, it
was 0.5%.

**Fixes:**
1. **QuickSync low-power mode (VDENC).** Intel's encoder MFT runs its motion search on the GPU's shader
   cores by default. `CODECAPI_AVEncLowPowerEncoder` keeps the whole encode in fixed-function hardware.
   This was the big one: 3D load 22% → 2% on a static desktop. Where it's unsupported, Intel falls back
   to favouring speed. `DK_MF_FULL_POWER=1` restores the old mode for A/B tests.
2. **Zero-copy capture.** The render thread reads WGC's surface directly instead of a full-frame copy per
   captured frame. A frame returns to the 3-buffer pool once an event query shows the GPU has finished
   reading it. A/V sync tests on a recording and a clip found every flash, with 0 drops.
3. **Preview pauses behind a full-screen app.** It cost ~11% of video processing even when nobody could
   see it. The game watcher already checks the foreground window every second.

**Not yet measured:** fps with a real full-screen game, before and after. That needs the screen
(PresentMon also needs admin). The game should get the Intel 3D engine back almost entirely.

## Known items

- **Not yet seen on screen in the UI.** The Save clip buttons, the Console strip, the Settings section
  and the status bar build and bind, but the test launch was closed before the click-through ran.
- The audio track layout is fixed when the encoder starts. A source switched on later is in the mix
  only, until the buffer restarts.
- Changing codec or quality restarts the buffer, empty (unless a recording is running; it keeps the
  encoder's settings until it stops).
- The save tone plays on the desktop, so the next clip's audio contains it, just after the moment saved.
- The clip audio ends ~150 ms before the video: the mixer runs 60 ms behind, plus AAC framing.
- Alt+F10 is also NVIDIA's instant-replay key. If NVIDIA's overlay owns it, registration fails and the UI
  says so. It registered fine on the reference laptop. A key picker is still to do.
