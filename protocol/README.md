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

### `stream.start`
Params: `{server, key, bitrate?: 500..50000, adapter?}`. Goes live over RTMP or RTMPS: `server` is the
ingest address (`rtmp://` or `rtmps://`, for example `rtmps://live.twitch.tv:443/app`), and `key` is the
stream key, which is never logged or echoed. `bitrate` is the video bitrate in kb/s (default 6000).

The stream has its own encoder session: constant-bitrate H.264 with a keyframe every 2 s (what Twitch
and YouTube expect), with AAC audio (the mix only). It's fed the same frames and audio as recordings and
the replay buffer, so all three can run at once. Returns `{state: "connecting", server, bitrate}`
straight away; `stream.state` events follow.

If the upload falls more than 3 s behind, video is dropped up to the next keyframe and audio keeps
going. A lost connection is retried every 2 s for as long as the stream is on. A stream that never
connects gives up after 4 attempts (`failed`).

### `stream.stop`
Ends the stream: queued packets are sent, the FLV stream is closed properly, and the encoder stops.
Returns `{state: "ended"}`.

### `scene.set`
Params: `{items: [layer, ...]}`, bottom to top (up to 64). It sets the studio scene drawn into
recordings, the replay buffer, the stream and the preview. Each layer is:

| field | meaning |
|---|---|
| `id` | the client's id, echoed back |
| `kind` | `capture`, `image`, `text`, `color` or `camera` |
| `visible` | default true |
| `fit` | fill the canvas, aspect kept (default for a capture with no box) |
| `anchor` | `top-left` (default), `top`, `top-right`, `left`, `center`, `right`, `bottom-left`, `bottom`, `bottom-right` |
| `x`, `y` | offset in canvas pixels (1920×1080), counted inwards from the anchored edges |
| `w`, `h` | box size. 0 or absent = natural size (capture or image pixels; a colour block fills the canvas). Given one, the other follows the aspect ratio; given both, the content fits inside, aspect kept. Text: `w` is the wrap width. |
| `opacity` | 0..1 |
| `path` | image file (PNG, JPEG, BMP, GIF, WebP, TIFF...) |
| `text`, `font`, `size`, `bold`, `color` | text layer (`size` in canvas pixels; `color` `#RRGGBB` or `#AARRGGBB`) |
| `fill` | colour block colour |
| `device`, `mirror` | camera layer: an id from `camera.devices` (`""` = the first camera), and flip left-right |

A camera is on (its light lit) only while a visible layer shows it. Hiding or removing the layer turns it
off. The engine opens the largest mode up to 1920×1080 that runs at 30 fps or more, and decodes MJPEG on
the GPU. If the camera can't open, its layer reports why: blocked in Windows privacy settings, in use by
another app, or not connected.

A scene with just the capture, filling the canvas, costs nothing extra: frames go straight to the scaler
and encoder (pass-through). Any other scene is drawn on the GPU into a canvas first. Images are decoded
and text is rendered once, when the scene is set, and moving a layer reuses them. A frame is only redrawn
when the capture has a new frame or the scene changes.

Returns `{applied, passThrough, layers: [{id, width, height, error?}]}`: each layer's natural size, and
why it couldn't be loaded (a missing file, for example). That layer is skipped and the others still draw.
`applied` is false while no pipeline runs. The engine keeps the scene, loads it when the pipeline
starts, and sends `scene.loaded`. The scene lives until the engine exits; the UI sends it again on
every connect.

### `camera.devices`
Returns `{cameras: [{id, name}]}`, the video capture devices. Listing doesn't turn any camera on.

### `capture.cursor`
Params: `{show}`. Shows or hides the mouse pointer in the capture. It applies to the running capture at
once, and is kept across capture changes until the engine exits.

### `clip.trim`
Params: `{path, start, end}` in seconds. Saves `<name> (trimmed).mp4` next to the recording
(`(trimmed 2)` and so on if that's taken). The range is copied, not re-encoded, so there's no quality
loss. It starts on the video keyframe at or before `start` (at most 2 s early), and audio is cut at the
same instant. Every track is kept. The original is never changed: the copy is written to a `.part` file
and renamed at the end.

Returns `{path}` straight away. Then `clip.trimmed {source, path, start, end, seconds}` follows, with
the range actually copied, or `clip.failed {source, error}`.

## Events

### `engine.stats` (1 Hz while a client is connected)
`{cpu, workingSetMB, privateMB, previewFps, uptimeSec, video}`. `cpu` is the engine's share of the whole
machine, 0–100. `video` is `null` while the pipeline is idle (it only runs with a preview or a
recording); otherwise it's
`{mode, target, state, captureFps, renderMs, deviceLost, output: {width, height, fps}, gpu, previewFps, scene: {layers, composited}, recording: {active, seconds?, frames?, dropped?, megabytes?, encoder?, path?}, replay: {active, length?, buffered?, megabytes?}, stream: {active, state?, error?, seconds?, kbps?, targetKbps?, frames?, dropped?, reconnects?, encoder?}}`.
`stream.kbps` is what actually went over the connection in the last 2 s, counted after muxing. CBR
encoders pad easy frames, and the FLV muxer drops that padding, so it can be well under `targetKbps`
on a still screen.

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

### `stream.state`
`{state, error}` whenever the stream's state changes. The states are:

- `connecting`: the first connection attempt.
- `live`.
- `reconnecting`: the connection dropped, and the engine retries every 2 s.
- `failed`: the first connection never worked.
- `ended`.

`error` says what went wrong in readable words ("Couldn't connect to rtmp://... (timed out).") and
stays set across retries. It never contains the stream key.

### `scene.loaded`
`{layers: [{id, width, height, error?}]}`, sent when a pipeline start loads the scene (the same list as
`scene.set` returns).

### `camera.error`
`{device, error}`, sent when a webcam that was running stops: unplugged, or taken over by another app.

### `clip.trimmed` / `clip.failed`
Sent when a `clip.trim` finishes; see that method.
