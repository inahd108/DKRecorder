# Phase 4 findings: streaming and scenes

Measured on the reference laptop (i7-8750H, UHD 630 + RTX 2070), release build, capturing the
`stressgame` test window with QuickSync H.264. Run with `bench/stream-test.ps1` against a local FFmpeg
RTMP server.

## Streaming

| Check | Result |
|---|---|
| Time to live | 0.6 s from `stream.start` (encoder open + RTMP handshake on localhost) |
| What arrived | H.264 1920×1080 at 60 fps (1201 video packets in 20 s), AAC 48 kHz stereo, keyframe every 2 s |
| Server drops mid-stream | `reconnecting` ("Connection lost."), retries every 2 s, `live` again on the new server with fresh headers; frames during the outage are counted as dropped |
| Nothing listening | the error shows on the first failed attempt (5.6 s), `failed` after 4 attempts (about 27 s) |
| Recording + replay buffer + stream | separate encoder sessions fed from one capture; the stream's audio is the mix only |

**CBR padding never reaches the wire.** With a 6000 kb/s target, the encoder handed the muxer about
6 Mb/s on a nearly still test window, but the server received about 850 kb/s. QuickSync's CBR mode pads
easy frames with trailing zero bytes after the last NAL unit. Annex B allows that padding, and FFmpeg's
FLV muxer drops it when it converts to length-prefixed NAL units: no filler NAL units (type 12) arrived.
So the upload only carries real picture data. The engine's `stream.kbps` therefore counts bytes after
muxing (`avio_tell`), which matched the received file (2066 vs 2095 kb/s with the scene test).

**Socket errors needed their own text.** The C runtime doesn't know the socket `errno` values, so
FFmpeg reported a connect timeout as "Error number -138 occurred". The engine now maps timeouts,
refused or reset connections and unreachable networks to plain words.

**TLS without new dependencies.** RTMPS (Twitch and YouTube ingest) uses FFmpeg's Schannel backend,
which is Windows' own TLS. Turning on vcpkg's `network` feature added `--enable-schannel`; the build
stays LGPL with no OpenSSL.

## Scenes

| Check | Result |
|---|---|
| Render tick (CPU), capture only | 0.36 ms average |
| Render tick (CPU), capture + bar + text + logo | 0.39 ms average |
| Text | DirectWrite, rendered once per change with a soft shadow; Unicode verified (Ü ñ ï ö é ·) |
| Image alpha | premultiplied; a 60% logo over a white title bar blends as expected |
| Missing image | that layer is skipped with "The image file is missing"; the rest of the scene draws |

The capture-only scene never touches the compositor: frames go straight to the video processor as
before, so recording and clipping cost exactly what they did in phase 3. A composited frame is one
extra 1080p draw per tick plus one quad per layer, on the capture GPU. Ticks with no new capture frame
and no scene change reuse the last canvas.

**GPU cost** (`engine-load.ps1 -Game` with and without `-Scene`, replay buffer on, 20 s each):

| Engine share of the Intel GPU | Capture only | Capture + bar + text + logo |
|---|---|---|
| 3D (what games compete for) | 7.2% | 8.0% |
| Video processing (fixed function) | 0.0% | 12.9% |
| Video encode (VDENC, shown as "videodecode") | 28.6% | 30.0% |
| Engine CPU | 0.5% | 0.4% |

The compositor's draws add under one point on the 3D engine. The video-processing share is the
BGRA→NV12 conversion moving engines. From a composited 1920×1080 canvas it's a plain 1:1 conversion,
which the Intel driver runs on its fixed-function video engine. The plain capture needs scaling as well,
and that ran on the 3D engine. So a scene doesn't move load onto the engine that games use.

## Webcam

The camera is read with Media Foundation's source reader, decoding MJPEG and converting to BGRA on the
GPU through a DXGI device manager on the engine's device. It's only open while a visible layer shows it,
so the camera light is off otherwise. The mode chosen is the largest up to 1920×1080 at 30 fps or more
(unit-tested: on a typical camera that's 1080p30 MJPEG, not 1080p5 YUY2 or 4K). Listing cameras and the
missing-camera error were checked live. The physical camera wasn't switched on for testing: that check
is yours.

## Trimming

`bench/trim-test.ps1` asked for 7.3–15.0 s of a 20 s file with a keyframe every 2 s. It got a copy from
the 6.0 s keyframe, 9.00 s long, with its first video packet a keyframe at 0. Both AAC tracks were kept,
starting 14 ms in: that's where the first whole 21 ms AAC frame after the cut falls, so sync is kept.
The source file was untouched.

MP4 stores tracks in interleaved chunks, so audio just after the cut can come before the video keyframe
that decides where the cut is. The trimmer holds that audio until the keyframe arrives; otherwise a
trimmed clip could start with up to a chunk (about a second) of silence.

## UI testing

The Studio, Console and Focus layouts and the clip view were driven through Windows UI Automation, with
screenshots, against the published build:
- adding text and colour layers, and a scene;
- switching scenes;
- a real mouse drag on the preview;
- opening a recording, then closing it with Esc.

The first run found a crash on opening the Studio layout. XAML sets a slider's minimum while it loads,
which fires the value-changed handler before the other controls exist. The handlers now wait until the
layout is built. The drag test also showed that `SetCursorPos` doesn't produce the pointer-move input
WinUI needs during a drag; absolute `mouse_event` moves do, as a real mouse does.

## "Engine unavailable"

An engine froze with its pipe connection blocked: running, still filling the replay buffer, but not
accepting a client. A new engine can't start while one holds the single-instance lock, so the window
retried forever. A second DKRecorder window had the same symptom, since the engine serves one client.

The UI now does two things:
- **It's single-instance.** Opening DKRecorder again brings the open window to the front.
- **It replaces a frozen engine.** If an engine is running but doesn't accept within 10 s, the UI ends it
  and starts a fresh one, at most once per connect loop.

Tested: with an engine's only connection held open, the window was connected to a fresh engine 12.3 s
after launch, and a second launch handed off and exited. Why that engine froze is still unknown: a thread
snapshot was saved, but there's no debugger on this PC to read it. The UI also logs its own path and pid
first thing at launch, so the next report shows exactly what started.

## Open

- A real GPU check of the overlays during an actual game (the numbers above use the stress window).
- Why the engine's pipe got blocked (see above).
- Private memory after the pipeline stops rose from 96 MB to 123 MB once a scene with text and an
  image had loaded (DirectWrite, Direct2D and WIC stay loaded). The working set drops to 0 either way.
  Worth a look in the soak test.
- A 2-hour stream to a real service (Twitch, YouTube), including RTMPS.
