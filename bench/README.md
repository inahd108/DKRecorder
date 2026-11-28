# Benchmarks

This folder measures how much frame rate a recorder costs a game, so "better than OBS" is a number,
not a claim.

- `run.ps1` runs a game for several timed passes under PresentMon. It optionally samples the recorder
  process's CPU and RAM.
- `summarize.ps1` turns the captures into `results/report.md`, with fps deltas against the baseline.
- The default game is `tools/stressgame`. It's an uncapped, GPU-bound D3D11 renderer with a fixed
  per-pixel cost, so runs can be repeated without owning a particular game.

## Prerequisites

- PresentMon console: `winget install --id Intel.PresentMon.Console`
- An **elevated** terminal, or your account in the *Performance Log Users* group. PresentMon uses ETW.
- A release build: `.\scripts\build.ps1 -Config release`

## Protocol

Keep everything identical between conditions: game settings, resolution, power plan, plugged in, and
the same monitor. Close other apps.

```powershell
.\bench\run.ps1 -Condition baseline                                # nothing recording
.\bench\run.ps1 -Condition obs-nvenc -RecorderProcess obs64        # OBS recording first, settings below
.\bench\run.ps1 -Condition dk-quality -RecorderProcess dkengine    # Phase 1+
.\bench\run.ps1 -Condition dk-lowimpact -RecorderProcess dkengine  # Phase 1+
.\bench\summarize.ps1
```

OBS reference settings: Display Capture or Game Capture of the stressgame window, 1920x1080 at 60 fps,
NVIDIA NVENC HEVC, CQP 20, preset P5, replay buffer on, preview open.
DKRecorder runs use the same output resolution, fps, codec and quality.

To measure a real game, start it yourself:
`.\bench\run.ps1 -Condition baseline -ExternalGame -ProcessName game.exe`

## Engine load (no admin needed)

`engine-load.ps1` reports the engine's share of each GPU engine (3D, video processing, video
encode/decode, copy) from Windows' per-process GPU counters, plus engine CPU, RAM and capture rate. On a
hybrid laptop, the Intel **3D** column is the one games compete for: the Intel GPU composes every frame
the dedicated GPU renders.

```powershell
.\bench\engine-load.ps1 -Game              # replay buffer on, capturing a moving test window
.\bench\engine-load.ps1 -Game -Preview     # as if the UI were open
.\bench\engine-load.ps1 -Game -Engine .\dist\DKRecorder\dkengine.exe   # compare another build
```

## A/V sync

`av-sync.ps1` records `stressgame --sync`: black frames with a 50 ms white flash once a second, and a
quiet 1 kHz beep started on the same frame. It then measures, for each second, how far the beep sits from
the flash in the file:

```powershell
.\bench\av-sync.ps1                     # 30 s, window capture, app audio on its own track
.\bench\av-sync.ps1 -NoAppAudio         # the beep goes through desktop audio instead
.\bench\av-sync.ps1 -Seconds 1800       # the 30-minute drift check
.\bench\av-sync.ps1 -File <mp4>         # analyse an existing recording
.\bench\av-sync.ps1 -Quiet              # -50 dBFS beep, test window opens behind yours: run it while you work
.\bench\av-sync.ps1 -Quiet -Clip        # measure a replay-buffer clip
.\bench\av-sync.ps1 -Quiet -Shared      # record while the replay buffer runs, then also save a clip of it
```

Close DKRecorder first (the engine accepts one client), and keep the stressgame window visible: a
minimized window stops drawing, so there are no flashes to find. `stressgame` also writes
`%TEMP%\stressgame-sync.csv` with QPC times of each flash's present and display and each beep, and the
engine logs the QPC time of pts 0 ("Recording clock"). Together they show which side any offset comes
from (see docs/phase2-findings.md).

## Streaming and scenes

`stream-test.ps1` runs FFmpeg as a local RTMP server (`-listen 1`) and streams to it, then reports what
arrived. Nothing appears on screen: FFmpeg and the engine run without windows, and the quiet test window
opens behind yours. Received files go to `%TEMP%\dk-stream-test`.

```powershell
.\bench\stream-test.ps1                 # 20 s stream: states, upload rate, ffprobe of the received FLV
.\bench\stream-test.ps1 -Reconnect      # the server dies mid-stream and comes back 3 s later
.\bench\stream-test.ps1 -NoServer       # nothing listening: "connecting" with the error, then "failed"
.\bench\stream-test.ps1 -Scene          # streams a studio scene (capture, bar, text, logo), saves a PNG frame
```

It also prints the render-tick time from `engine.stats`, so scene compositing can be compared with the
plain capture. For the GPU side, `.\bench\engine-load.ps1 -Game -Scene` runs the engine-load check with
the same overlay scene.

## Trimming

`trim-test.ps1` has FFmpeg make a 20 s test MP4 (60 fps, a keyframe every 2 s, two AAC tracks) in
`%TEMP%\dk-trim-test`. The engine trims it with `clip.trim`, and ffprobe checks the copy: where it
starts, how long it is, and that every track is kept and in step.

```powershell
.\bench\trim-test.ps1                   # 7.3-15.0 s: expect a copy from the 6 s keyframe, 9 s long
.\bench\trim-test.ps1 -Start 0 -End 4
```

## Reading the report

- **Avg fps / 1% low**: the headline numbers. Targets: at most 3% avg loss and at most 5% 1%-low loss
  against baseline, and better than OBS on both.
- **GPU busy**: GPU time per frame. Recorder work that lands on the game's GPU shows up here.
- **Hybrid laptops**: on MUX-less machines every frame the dGPU renders is copied through the iGPU to
  reach the screen. On the reference laptop, an uncapped stressgame kept the UHD 630 about 74% busy with
  that copy alone. So compare `dk-lowimpact` (iGPU encode) against `dk-quality` here rather than assuming
  it wins.
- **Present mode**: should stay `Hardware: Independent Flip` (or `Hardware Composed: Independent Flip`)
  with a recorder running. If it drops to `Composed: Flip`, the capture method is forcing DWM
  composition, which adds latency.
