# Engine protocol (v1)

`DKRecorder.exe` (UI) and `dkengine.exe` (engine) talk over a named pipe:

- **Pipe:** `\\.\pipe\dkrecorder-engine-<session id>`, one per Windows session. Its DACL allows only the
  current user and SYSTEM, and remote clients are rejected.
- **Framing:** UTF-8 JSON, one message per line (`\n`). Lines over 1 MiB are dropped.
- **Shape:** JSON-RPC 2.0 without the `jsonrpc` member.

| Kind | Example |
|---|---|
| Request | `{"id": 7, "method": "preview.attach", "params": {...}}` |
| Notification | a request without `id`; no response is sent |
| Result | `{"id": 7, "result": {...}}` |
| Error | `{"id": 7, "error": {"code": -32601, "message": "Unknown method: x"}}` |
| Event | `{"event": "engine.stats", "data": {...}}` (engine to UI, unsolicited) |

Error codes: `-32700` parse error, `-32600` invalid request, `-32601` method not found (the feature
isn't built yet), `-32602` invalid params, `-32603` internal, `-32001` unavailable right now.

## Methods

### `engine.hello`
Returns `{name, version, protocol, pid}`.

### `engine.shutdown`
Engine exits after replying. The UI's reconnect loop relaunches it.

### `gpu.adapters`
Returns `{adapters: [...], placement, recommended: {quality, lowestImpact}}`. Each adapter has
`{luid, name, vendor, vendorId, deviceId, dedicatedMB, sharedMB, integrated, outputs: [{name, x, y, width, height}]}`.
LUIDs are strings in the form `"HIGHPART:LOWPART"` (hex).

### `capture.sources`
Returns `{monitors: [{id, name, primary, width, height}], windows: [{id, title, process, width, height}]}`.
Window `id`s are window handles, valid for this session. The engine's and the UI's own windows are
excluded. Processes are only ever opened with limited query rights.

### `capture.set`
Params: `{mode: "screen"|"window"|"region"|"game", monitor?, window?, region?: {x, y, width, height}}`.

- `screen` captures a monitor (`monitor` is a `capture.sources` id; the default is the primary).
- `window` needs a `window` id.
- `game` follows whichever app runs full screen in the foreground, and re-targets automatically.
- `region` crops a monitor.

The request is remembered and applied whenever the pipeline runs. Returns `{mode, target, state}`.

### `record.start`
Params: `{codec?: "h264"|"hevc", quality?: "small"|"balanced"|"high"|"max", adapter?}`.
Starts the pipeline if needed and records the current capture to
`Videos\DKRecorder\Recording <date> <time>.mp4`. Returns `{path, codec, quality}`.

While recording, the file is a crash-safe fragmented MP4 (`*.part.mp4`). On stop it's remuxed into a
regular MP4 in the background, and `record.saved` follows.

Audio: track 1 is the mix (AAC-LC 48 kHz stereo, 192 kb/s). With `multitrack` on (the default), every
source that is on when the recording starts also gets its own track (160 kb/s), named after the source
("Desktop audio" or "Other apps", "App audio (game.exe)", "Microphone"). The layout is fixed for the
whole recording. Players use track 1; editors see every track by name.

### `record.stop`
Returns `{path, frames, dropped, megabytes, seconds, ok, error}` straight away; the remux happens in
the background.

### `preview.attach`
Params: `{width, height, scale?, adapter?}`. `adapter` selects the capture GPU, and the whole pipeline
moves to it (refused while recording). Width and height are in physical pixels; scale is the
panel's composition scale.

The engine creates a DirectComposition surface, starts presenting to it, and duplicates the surface
handle into the *calling* process. The PID comes from the pipe, never from params. It returns
`{handle, adapter, adapterName, width, height, fps}`.

The UI passes `handle` to `ISwapChainPanelNative2::SetSwapChainHandle` and owns it from then on (it
closes the handle when it's replaced). Each attach replaces the previous surface.

### `preview.resize`
Params: `{width, height, scale?}`. The engine applies it before the next frame.

### `preview.detach`
Stops the preview. This also happens automatically when the UI disconnects.

### `replay.set`
Params: `{enabled?, seconds?: 10..1200, codec?, quality?, adapter?}`. Turns the replay buffer on or off.
While it's on, the engine keeps the last `seconds` (default 120) of encoded video and audio in RAM. It
keeps running, along with capture and audio, after the UI closes. Returns `replay.state`.

The buffer and recordings share one encoder session: a recording started while the buffer runs forces
a keyframe and begins on it, so it costs no second encoder. Codec and quality come from whichever
started the encoder. Changing them while only the buffer runs restarts it, empty.

### `replay.save`
Params: `{seconds?}` (0 or absent = the whole buffer). Saves
`Videos\DKRecorder\Clip <date> <time>.mp4` in the background: a regular MP4 (index at the front), copied
from the buffer without re-encoding. The clip starts on the keyframe at or just before the requested
length, so it can be up to 2 s longer. Returns `{path, seconds}` straight away; `replay.saved` follows. A
short tone plays either way (two rising tones on success, one low tone if nothing could be saved).

The engine also registers **Alt+F10** as a global hotkey with `RegisterHotKey` (no keyboard hook). It
saves the whole buffer, works inside full-screen games and with the UI closed, and sends `replay.saving`
then `replay.saved`, or `replay.failed`.

### `replay.state`
Returns `{enabled, active, seconds, codec, quality, hotkey, hotkeyRegistered}`. `hotkeyRegistered` is
false when another app already owns Alt+F10. For live fill, see `engine.stats` → `video.replay`.

### `audio.devices`
Returns `{inputs: [{id, name, default}], outputs: [...]}`: the active endpoints, with Windows' default
for each direction marked.

### `audio.state`
Returns `{running, multitrack, sources: [...]}`. There are three sources, always in this order:

| id | What it records |
|---|---|
| `desktop` | Everything an output device plays (loopback). While `app` is on and a window or game is captured, it switches to "every app except that one", labelled "Other apps", so nothing is recorded twice. |
| `app` | The captured window's or game's process tree (Windows 10 2004+). Off by default. It follows the capture target, including game mode switching games. |
| `mic` | A microphone or line input. |

Each source is `{id, label, enabled, volume, muted, device?, deviceName, state, error}`. `device` is the
endpoint id, or `""` to follow the Windows default (desktop and mic only). `volume` is the fader position
0..1, with a cubic taper and 1 = unity gain. `state` is one of:

- `off`: not enabled.
- `idle`: audio isn't running.
- `starting`, `running`.
- `unavailable`: `error` says why, for example a disconnected device or microphone access blocked in
  Windows privacy settings. The engine retries every few seconds.
- `waiting`: app audio is on, but no window or game is being captured.

Audio runs while a client is connected (for meters) or a recording is running. When the default device
changes, sources that follow it reopen on the new one.

### `audio.set`
Params: `{multitrack?: bool}` and/or `{source: "desktop"|"app"|"mic", enabled?, device?, volume?, muted?}`.
Returns the new `audio.state`. Settings live in the engine until it exits; the UI saves them and sends
them again on every connect.

## Events

### `engine.stats` (1 Hz while a client is connected)
`{cpu, workingSetMB, privateMB, previewFps, uptimeSec, video}`. `cpu` is the engine's share of the whole
machine, 0–100. `video` is `null` while the pipeline is idle (it only runs with a preview or a
recording); otherwise it's
`{mode, target, state, captureFps, renderMs, deviceLost, output: {width, height, fps}, gpu, previewFps, recording: {active, seconds?, frames?, dropped?, megabytes?, encoder?, path?}, replay: {active, length?, buffered?, megabytes?}}`.

### `record.saved`
`{path, seconds, frames, dropped}`, sent when the final MP4 is ready.

### `capture.changed`
`{mode, target, state?}`, sent when game mode switches to a new game or a captured window closes
(`state: "lost"`).

### `pipeline.error`
`{message}`, for example after a GPU driver reset.

### `replay.saved` / `replay.saving` / `replay.failed`
`replay.saved {path, seconds}` once a clip's file is complete. `replay.saving {path, seconds}` when the
hotkey started a save. `replay.failed {error}`, for example when the hotkey is pressed with the buffer off.

### `audio.levels` (20 Hz while a client is connected)
`{master: {peak, rms}, sources: [{id, peak, rms}]}` in dBFS, -100 for silence, over the last 50 ms.
Source levels are post-fader and pre-mute, so a muted microphone still shows that it hears you. Only
sources that are on are listed. A client that stops reading is disconnected once its send queue fills,
so keep reading even when the meters aren't shown.

### `audio.changed`
The full `audio.state`, sent when a source starts, fails, recovers or switches device.

## Reserved (not implemented yet; returns -32601)
`stream.start`, `stream.stop`.
