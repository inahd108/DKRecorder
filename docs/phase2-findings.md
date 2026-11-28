# Phase 2 findings: audio (2026-11-27, reference laptop)

## What works

- **Sources:**
  - Desktop audio: loopback of any output device, following the Windows default unless one is chosen.
  - Microphone: any input device.
  - App audio: the captured window's or game's process tree, through WASAPI process loopback on
    Windows 10 2004+. It follows game mode as games come and go. While it's on, desktop audio switches to
    "every app except that one" ("Other apps"), so nothing is recorded twice.
- **Capture:** one event-driven WASAPI thread per source with MMCSS "Pro Audio". Windows converts every
  device to 48 kHz stereo float (`AUTOCONVERTPCM`), so there's no resampler in the engine.
- **Device handling:** a missing device, an unplugged headset or blocked microphone privacy settings
  show as a reason in the UI. The source retries every 3 s. When the Windows default device changes,
  sources that follow it reopen on the new one.
- **Mixer:** 10 ms blocks, 60 ms behind real time. Per-source fader (cubic taper), mute with ramped gain
  (no clicks), peak and RMS meters at 20 Hz.
- **Recording:** FFmpeg's native AAC encoder (LGPL, already shipped). Track 1 is the mix at 192 kb/s,
  then one 160 kb/s track per source, named in the file. Verified with ffprobe: four tracks, all
  starting at 0, audio and video durations equal to the millisecond.
- **UI:** a live mixer in all three layouts, with meters, faders, mute and on/off. Settings has
  separate tracks, app audio, and device lists. Choices are saved and restored on every engine connect.
- **Headless:** with the UI closed mid-recording (a test client that stopped reading), the engine kept
  recording for 49 s with 0 dropped frames.

## A/V sync: three bugs found by measuring

Tool: `bench/av-sync.ps1` (stressgame flash + beep, see bench/README.md). Offset = beep minus flash in
the recorded file; positive means audio is late.

| Step | Desktop audio | App audio |
|---|---|---|
| First working build | +43 ms | +43 ms |
| AAC edit list fixed | +47.5 ms | +51 ms |
| Loopback stamped by arrival time | **+10.2 ms**, spread 0, drift 0 | about +40 ms, no drift over 60 s |

1. **AAC priming had no edit list.** The fragmented MP4 header (`empty_moov`) is written before any
   timestamps exist, so the AAC encoder's 1024-sample delay ended up as real audio at the start of every
   track, 21.3 ms late. `delay_moov` writes the header at the first fragment instead. Every audio track
   now carries an edit list with media time 1024, and the remux keeps it. The cost: a crash in the first
   two seconds of a recording loses those two seconds.
2. **Loopback device timestamps run late.** To find out which side the offset came from, both programs
   logged on the same QPC clock. stressgame logged when the flash was displayed (DXGI frame statistics)
   and when the beep entered its audio buffer; the engine logged pts 0. Video landed 11–32 ms after the
   flash was on screen, which is normal (composition, then the next 60 Hz tick). Audio landed **78 ms
   after the beep was queued**: loopback packets carry the output device's playback-position time, not
   the mix time. Desktop and app audio are now stamped by arrival: each wake-up's packets are dated
   backwards from the moment they arrived. Microphones keep device timestamps, which mark the real
   capture time. Result: +10 ms, under one frame.
3. **A fast engine restart could leave no engine.** Windows releases a killed engine's single-instance
   mutex up to ~0.5 s after the process is reported gone, and a new engine that found it quietly exited.
   This would also have hit the UI's "Restart engine". A new engine now waits up to 3 s for an exiting
   one.

Reference points:

- **What you hear is later still.** The laptop's real microphone heard the beep 151 ms after the flash
  in the file, about 100 ms after loopback. That's the Realtek output processing, after the point any
  recorder can tap. Recordings follow what the game sent, not this speaker latency.
- **App audio arrives about 30 ms later than desktop audio** (88 vs 58 ms from queue to file).
  Windows' process loopback delivers later. Steady, so a fixed compensation is possible, but it should
  be measured on more machines first.
- **Drift:** none measurable. App audio stayed at 88.0–88.7 ms for 60 s. The 30-minute run
  (`-Seconds 1800`) is still to do: it beeps every second, so it needs a quiet moment.

Tolerance for context: viewers generally don't notice audio up to about 45 ms late (ITU-R BT.1359).

## Cost

- Engine with preview, meters and two sources: **CPU 0.5–0.6%**, RAM ~95 MB (the UI's status bar).
- AAC encoding of 4 tracks is a small fraction of one core. The mixer and encoders run on their own
  threads and never block video.

## Known items

- App audio's extra ~30 ms (above).
- The microphone is in use, and Windows shows its privacy indicator, whenever the UI is open with the mic
  on, because meters need live audio. OBS behaves the same way. With the UI closed, audio stops unless
  a recording is running.
- No noise suppression, gain or limiter yet (Phase 6 RNNoise is planned). The mix is hard-clipped at
  0 dBFS.
- The track layout is fixed when recording starts. Turning a source on mid-recording adds it to the
  mix only.
- A test client must keep reading: the engine disconnects clients whose send queue fills (meters
  stream at 20 Hz).
