using System.Collections.ObjectModel;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;
using CommunityToolkit.Mvvm.ComponentModel;
using Microsoft.UI.Dispatching;

namespace DKRecorder.Services;

/// <summary>A GPU as reported by the engine's gpu.adapters method.</summary>
public sealed record GpuAdapter(
    string Luid, string Name, string Vendor, long DedicatedMb, bool Integrated, int OutputCount,
    bool RecommendedForQuality, bool RecommendedForLowestImpact, bool DrivesDisplay)
{
    /// <summary>The hardware encoder the engine uses on this GPU.</summary>
    public string EncoderName => Vendor switch
    {
        "NVIDIA" => "NVENC",
        "Intel" => "QuickSync",
        "AMD" => "AMD encoder",
        _ => "hardware encoder",
    };

    public string Kind => Integrated ? "Integrated" : "Dedicated";

    public string Summary
    {
        get
        {
            var memory = Integrated ? "shared memory" : $"{DedicatedMb / 1024.0:0.#} GB";
            var displays = OutputCount switch
            {
                0 => "no displays attached",
                1 => "drives 1 display",
                _ => $"drives {OutputCount} displays",
            };
            return $"{Vendor} · {Kind} · {memory} · {displays}";
        }
    }

    public string Role => DrivesDisplay ? $"Automatic · {EncoderName}" : EncoderName;
}

/// <summary>
/// App-wide observable state, fed by the engine connection and the local machine. Every property change
/// happens on the UI thread. Values the engine can't produce yet stay at honest idle defaults.
/// </summary>
public sealed partial class AppState(EngineClient engine) : ObservableObject
{
    private DispatcherQueue? _dispatcher;
    private readonly CancellationTokenSource _lifetime = new();
    private bool _connectLoopRunning;

    private bool _isConnected;
    private string _engineStatusText = "Starting engine…";
    private string? _engineVersion;
    private int _enginePid;
    private double _cpuPercent;
    private double _workingSetMb;
    private double _previewFps;
    private string? _previewAdapterLuid;
    private string _previewAdapterName = "—";
    private string _captureMode = "Screen";
    private string _displayName = "Display 1";
    private string _displayDevice = "—";
    private string _displayResolution = "—";
    private string _displayAdapterName = "—";
    private string _qualityAdapterName = "—";
    private string _lowImpactAdapterName = "—";
    private string _diskFreeText = "—";
    private double _diskUsedPercent;
    private string _diskHoursText = "";
    private bool _isRecording;
    private double _recordingSeconds;
    private string _recordingDetailText = "";
    private string _encoderName = "—";
    private string _captureTargetText = "—";
    private string _captureState = "idle";
    private double _captureFps;
    private string _captureGpuText = "Automatic";

    public EngineClient Engine { get; } = engine;
    public AudioMixer Audio { get; } = new(engine);
    public SceneEditor Scene { get; } = new(engine);
    public ObservableCollection<GpuAdapter> Adapters { get; } = [];
    public ObservableCollection<RecordingItem> Recordings { get; } = [];

    public bool IsConnected { get => _isConnected; private set => SetProperty(ref _isConnected, value); }
    public string EngineStatusText { get => _engineStatusText; private set => SetProperty(ref _engineStatusText, value); }
    public string? EngineVersion { get => _engineVersion; private set => SetProperty(ref _engineVersion, value); }
    public int EnginePid { get => _enginePid; private set => SetProperty(ref _enginePid, value); }

    public double CpuPercent { get => _cpuPercent; private set { if (SetProperty(ref _cpuPercent, value)) { OnPropertyChanged(nameof(CpuText)); } } }
    public double WorkingSetMb { get => _workingSetMb; private set { if (SetProperty(ref _workingSetMb, value)) { OnPropertyChanged(nameof(RamText)); } } }
    public double PreviewFps { get => _previewFps; private set { if (SetProperty(ref _previewFps, value)) { OnPropertyChanged(nameof(PreviewFpsText)); } } }

    public string CpuText => IsConnected ? $"{CpuPercent:0.0}%" : "—";
    public string RamText => IsConnected ? $"{WorkingSetMb:0} MB" : "—";
    public string PreviewFpsText => PreviewFps > 0 ? $"{PreviewFps:0} fps" : "off";

    /// <summary>LUID of the GPU the preview runs on, or null to let the engine choose.</summary>
    public string? PreviewAdapterLuid
    {
        get => _previewAdapterLuid;
        set
        {
            if (SetProperty(ref _previewAdapterLuid, value))
            {
                UiSettings.Current.PreviewAdapter = value;
                UiSettings.Save();
            }
        }
    }

    public string PreviewAdapterName { get => _previewAdapterName; set => SetProperty(ref _previewAdapterName, value); }

    /// <summary>Screen, Window, Region or Game. UI selection until capture lands in Phase 1.</summary>
    public string CaptureMode { get => _captureMode; set => SetProperty(ref _captureMode, value); }

    public string DisplayName { get => _displayName; private set => SetProperty(ref _displayName, value); }
    public string DisplayDevice { get => _displayDevice; private set => SetProperty(ref _displayDevice, value); }
    public string DisplayResolution { get => _displayResolution; private set => SetProperty(ref _displayResolution, value); }
    public string DisplayAdapterName { get => _displayAdapterName; private set => SetProperty(ref _displayAdapterName, value); }
    public string QualityAdapterName { get => _qualityAdapterName; private set => SetProperty(ref _qualityAdapterName, value); }
    public string LowImpactAdapterName { get => _lowImpactAdapterName; private set => SetProperty(ref _lowImpactAdapterName, value); }

    public bool IsRecording { get => _isRecording; private set => SetProperty(ref _isRecording, value); }

    public double RecordingSeconds
    {
        get => _recordingSeconds;
        private set
        {
            if (SetProperty(ref _recordingSeconds, value))
            {
                OnPropertyChanged(nameof(RecordingTimeText));
                OnPropertyChanged(nameof(RecordingTimecodeText));
            }
        }
    }

    /// <summary>HH:MM:SS of the current recording (00:00:00 when idle).</summary>
    public string RecordingTimeText => TimeSpan.FromSeconds(Math.Floor(RecordingSeconds)).ToString(@"hh\:mm\:ss");

    /// <summary>HH:MM:SS:FF timecode at 60 fps, for the Studio layout.</summary>
    public string RecordingTimecodeText
    {
        get
        {
            var whole = Math.Floor(RecordingSeconds);
            var frames = (int)((RecordingSeconds - whole) * 60);
            return $"{TimeSpan.FromSeconds(whole):hh\\:mm\\:ss}:{frames:00}";
        }
    }

    public string RecordingDetailText { get => _recordingDetailText; private set => SetProperty(ref _recordingDetailText, value); }

    /// <summary>The GPU the pipeline actually runs on, with its encoder, e.g. "Intel UHD Graphics 630 · QuickSync".</summary>
    public string CaptureGpuText { get => _captureGpuText; private set => SetProperty(ref _captureGpuText, value); }
    public string EncoderName { get => _encoderName; private set => SetProperty(ref _encoderName, value); }

    /// <summary>What's being captured: "Display 1", a window title, or a game's executable.</summary>
    public string CaptureTargetText { get => _captureTargetText; private set => SetProperty(ref _captureTargetText, value); }

    /// <summary>idle, live, waiting (game mode, no game yet) or lost (window closed).</summary>
    public string CaptureState { get => _captureState; private set => SetProperty(ref _captureState, value); }

    public double CaptureFps { get => _captureFps; private set { if (SetProperty(ref _captureFps, value)) { OnPropertyChanged(nameof(CaptureFpsText)); } } }
    public string CaptureFpsText => CaptureState == "live" ? $"{CaptureFps:0} fps" : "—";

    public string DiskFreeText { get => _diskFreeText; private set => SetProperty(ref _diskFreeText, value); }
    public double DiskUsedPercent { get => _diskUsedPercent; private set => SetProperty(ref _diskUsedPercent, value); }
    public string DiskHoursText { get => _diskHoursText; private set => SetProperty(ref _diskHoursText, value); }

    /// <summary>Restores saved preferences. Call before any view is created.</summary>
    public void LoadPreferences()
    {
        _previewAdapterLuid = UiSettings.Current.PreviewAdapter;
        _captureMode = UiSettings.Current.CaptureMode;
        Scene.Load();
    }

    /// <summary>Call once from the UI thread after the main window exists.</summary>
    public void Start()
    {
        _dispatcher = DispatcherQueue.GetForCurrentThread();
        Engine.ConnectionChanged += connected => OnUi(() => OnConnectionChanged(connected));
        Engine.EventReceived += (name, data) => OnUi(() => OnEngineEvent(name, data));
        RefreshLibrary();
        _ = ConnectLoopAsync();
    }

    public void RefreshLibrary()
    {
        Recordings.Clear();
        foreach (var item in Library.Scan())
        {
            Recordings.Add(item);
        }

        var (free, total) = Library.DriveSpace();
        if (total > 0)
        {
            DiskFreeText = $"{Library.FriendlySize(free)} free";
            DiskUsedPercent = 100.0 * (total - free) / total;
            // 1080p60 at a typical 12 Mb/s high-quality hardware-encode bitrate.
            var hours = free * 8.0 / 12e6 / 3600.0;
            DiskHoursText = hours >= 1
                ? $"About {hours:0} h of 1080p60 left"
                : $"About {hours * 60:0} min of 1080p60 left";
        }
    }

    /// <summary>Asks the engine to exit. The connect loop then relaunches a fresh one.</summary>
    public async Task RestartEngineAsync()
    {
        try
        {
            await Engine.InvokeAsync("engine.shutdown");
        }
        catch (Exception ex) when (ex is IOException or TimeoutException or InvalidOperationException)
        {
            // Already gone. The reconnect loop takes it from here.
        }
    }

    private async Task ConnectLoopAsync()
    {
        if (_connectLoopRunning)
        {
            return;
        }
        _connectLoopRunning = true;
        try
        {
            var attempt = 0;
            var restartedStuckEngine = false; // at most once per connect loop, so a crash-looping engine isn't killed forever
            while (!_lifetime.IsCancellationRequested && !Engine.IsConnected)
            {
                try
                {
                    EngineStatusText = attempt == 0 ? "Starting engine…" : "Reconnecting…";
                    await Engine.ConnectAsync(launchIfMissing: true, _lifetime.Token);
                    return; // ConnectionChanged(true) handles the rest
                }
                catch (FileNotFoundException ex)
                {
                    EngineStatusText = "Engine not found";
                    AppLog.Error(ex.Message);
                    return; // retrying won't help until the engine is built
                }
                catch (TimeoutException ex) when (!restartedStuckEngine && EngineLocator.EndUnresponsive() > 0)
                {
                    // An engine was running but never answered (frozen). Ended; the next attempt starts a fresh one.
                    restartedStuckEngine = true;
                    EngineStatusText = "Restarting engine…";
                    AppLog.Warn($"Engine connect failed ({ex.Message}); restarted the engine");
                    continue;
                }
                catch (Exception ex) when (ex is TimeoutException or IOException or System.ComponentModel.Win32Exception)
                {
                    EngineStatusText = "Engine unavailable";
                    AppLog.Warn($"Engine connect failed: {ex.Message}");
                }
                attempt++;
                await Task.Delay(TimeSpan.FromSeconds(Math.Min(2 * attempt, 10)), _lifetime.Token);
            }
        }
        catch (OperationCanceledException)
        {
        }
        finally
        {
            _connectLoopRunning = false;
        }
    }

    private async void OnConnectionChanged(bool connected)
    {
        IsConnected = connected;
        OnPropertyChanged(nameof(CpuText));
        OnPropertyChanged(nameof(RamText));
        if (!connected)
        {
            PreviewFps = 0;
            ReplayActive = false;
            StreamState = "idle";
            Audio.OnDisconnected();
            _ = ConnectLoopAsync();
            return;
        }

        try
        {
            var hello = await Engine.InvokeAsync("engine.hello");
            EngineVersion = hello.GetProperty("version").GetString();
            EnginePid = hello.GetProperty("pid").GetInt32();
            EngineStatusText = "Ready";
            await RefreshAdaptersAsync();
            await RestoreCaptureModeAsync();
            await Audio.RestoreAsync();
            await Engine.InvokeAsync("capture.cursor", new JsonObject { ["show"] = UiSettings.Current.ShowCursor });
            await Scene.RestoreAsync();
            await RestoreReplayAsync();
        }
        catch (Exception ex)
        {
            // Top-level async void handler: never let a bad response crash the app.
            EngineStatusText = "Engine error";
            AppLog.Error($"Engine handshake failed: {ex}");
        }
    }

    public async Task RefreshAdaptersAsync()
    {
        var result = await Engine.InvokeAsync("gpu.adapters");
        var recommended = result.GetProperty("recommended");
        string? Luid(string key) =>
            recommended.GetProperty(key).ValueKind == JsonValueKind.String ? recommended.GetProperty(key).GetString() : null;
        var quality = Luid("quality");
        var lowest = Luid("lowestImpact");
        var display = recommended.TryGetProperty("display", out var d) && d.ValueKind == JsonValueKind.String
            ? d.GetString() : null;

        Adapters.Clear();
        foreach (var a in result.GetProperty("adapters").EnumerateArray())
        {
            var luid = a.GetProperty("luid").GetString()!;
            var name = CleanGpuName(a.GetProperty("name").GetString());
            Adapters.Add(new GpuAdapter(
                luid, name, a.GetProperty("vendor").GetString() ?? "", a.GetProperty("dedicatedMB").GetInt64(),
                a.GetProperty("integrated").GetBoolean(), a.GetProperty("outputs").GetArrayLength(),
                luid == quality, luid == lowest, luid == display));

            // The primary display is the output at the desktop origin.
            foreach (var o in a.GetProperty("outputs").EnumerateArray())
            {
                if (o.GetProperty("x").GetInt32() == 0 && o.GetProperty("y").GetInt32() == 0)
                {
                    var device = o.GetProperty("name").GetString() ?? "";
                    DisplayDevice = device;
                    var number = Regex.Match(device, @"(\d+)$").Value;
                    DisplayName = number.Length > 0 ? $"Display {number}" : "Display";
                    DisplayResolution = $"{o.GetProperty("width").GetInt32()}×{o.GetProperty("height").GetInt32()}";
                    DisplayAdapterName = name;
                }
            }
        }
        QualityAdapterName = Adapters.FirstOrDefault(x => x.Luid == quality)?.Name ?? "—";
        LowImpactAdapterName = Adapters.FirstOrDefault(x => x.Luid == lowest)?.Name ?? "—";
    }

    /// <summary>"Intel(R) UHD Graphics 630" becomes "Intel UHD Graphics 630".</summary>
    public static string CleanGpuName(string? name) =>
        Regex.Replace((name ?? "GPU").Replace("(R)", "").Replace("(TM)", ""), @"\s+", " ").Trim();

    /// <summary>
    /// Window and region targets don't survive a restart, so they fall back to the screen.
    /// Screen and game modes are re-applied as saved.
    /// </summary>
    private async Task RestoreCaptureModeAsync()
    {
        if (CaptureMode is not ("Screen" or "Game"))
        {
            CaptureMode = "Screen";
        }
        try
        {
            await Engine.InvokeAsync("capture.set",
                new System.Text.Json.Nodes.JsonObject { ["mode"] = CaptureMode.ToLowerInvariant() });
        }
        catch (Exception ex) when (ex is EngineException or IOException or TimeoutException)
        {
            AppLog.Warn($"Restoring capture mode failed: {ex.Message}");
        }
    }

    /// <summary>Called by UiActions after the engine accepted a new capture mode.</summary>
    public void SetCaptureModeConfirmed(string mode) => CaptureMode = mode;

    /// <summary>Tells views to re-sync their mode selectors to CaptureMode (after a cancelled switch).</summary>
    public void RaiseCaptureModeChanged() => OnPropertyChanged(nameof(CaptureMode));

    private void OnEngineEvent(string name, JsonElement data)
    {
        switch (name)
        {
            case "audio.levels" or "audio.changed" when data.ValueKind == JsonValueKind.Object:
                Audio.OnEvent(name, data);
                break;
            case "engine.stats" when data.ValueKind == JsonValueKind.Object:
                CpuPercent = data.GetProperty("cpu").GetDouble();
                WorkingSetMb = data.GetProperty("workingSetMB").GetDouble();
                PreviewFps = data.GetProperty("previewFps").GetDouble();
                ApplyVideoStats(data.TryGetProperty("video", out var video) ? video : default);
                break;
            case "record.saved":
                RefreshLibrary();
                var path = data.TryGetProperty("path", out var p) ? p.GetString() : null;
                App.Window?.Notify($"Saved {System.IO.Path.GetFileName(path)}");
                break;
            case "capture.changed":
                if (data.TryGetProperty("target", out var target))
                {
                    CaptureTargetText = string.IsNullOrEmpty(target.GetString()) ? "—" : target.GetString()!;
                }
                if (data.TryGetProperty("state", out var state) && state.GetString() == "lost")
                {
                    App.Window?.Notify("The captured window closed.");
                }
                break;
            case "record.failed":
                App.Window?.Notify(data.TryGetProperty("error", out var why) ? why.GetString() ?? "Recording failed." : "Recording failed.");
                break;
            case "replay.saved":
                RefreshLibrary();
                var clip = data.TryGetProperty("path", out var cp) ? System.IO.Path.GetFileName(cp.GetString()) : "clip";
                var length = data.TryGetProperty("seconds", out var cs) ? Clock(cs.GetDouble()) : "";
                App.Window?.Notify($"Saved {clip} ({length})");
                break;
            case "scene.loaded":
                Scene.ApplyLoadResult(data);
                break;
            case "camera.error" when data.ValueKind == JsonValueKind.Object:
                Scene.OnCameraError(data);
                break;
            case "clip.trimmed" when data.ValueKind == JsonValueKind.Object:
            {
                var trimmed = data.TryGetProperty("path", out var tp) ? System.IO.Path.GetFileName(tp.GetString()) : "the clip";
                var seconds = data.TryGetProperty("seconds", out var ts) ? ts.GetDouble() : 0;
                App.Window?.Notify($"Saved {trimmed} ({seconds:0.#} s)");
                RefreshLibrary();
                break;
            }
            case "clip.failed":
                App.Window?.Notify(data.TryGetProperty("error", out var trimError) ? trimError.GetString() ?? "Trimming failed." : "Trimming failed.");
                break;
            case "stream.state" when data.ValueKind == JsonValueKind.Object:
                OnStreamStateEvent(data);
                break;
            case "replay.failed":
                App.Window?.Notify(data.TryGetProperty("error", out var clipError) ? clipError.GetString() ?? "The clip wasn't saved." : "The clip wasn't saved.");
                break;
            case "pipeline.error":
                App.Window?.Notify(data.TryGetProperty("message", out var m) ? m.GetString() ?? "Video error" : "Video error");
                break;
        }
    }

    private void ApplyVideoStats(JsonElement video)
    {
        ApplyReplayStats(video.ValueKind == JsonValueKind.Object && video.TryGetProperty("replay", out var replay) ? replay : default);
        ApplyStreamStats(video.ValueKind == JsonValueKind.Object && video.TryGetProperty("stream", out var stream) ? stream : default);
        if (video.ValueKind != JsonValueKind.Object)
        {
            CaptureState = "idle";
            CaptureFps = 0;
            if (IsRecording)
            {
                IsRecording = false;
                RecordingSeconds = 0;
            }
            return;
        }
        CaptureState = video.GetProperty("state").GetString() ?? "idle";
        var target = video.GetProperty("target").GetString();
        CaptureTargetText = CaptureState == "waiting" ? "Waiting for a game" : string.IsNullOrEmpty(target) ? "—" : target;
        CaptureFps = video.GetProperty("captureFps").GetDouble();
        var gpu = CleanGpuName(video.GetProperty("gpu").GetString());
        var encoder = gpu.Contains("NVIDIA") ? "NVENC" : gpu.Contains("Intel") ? "QuickSync"
            : gpu.Contains("AMD") || gpu.Contains("Radeon") ? "AMD encoder" : "hardware encoder";
        CaptureGpuText = $"{gpu} · {encoder}";

        var rec = video.GetProperty("recording");
        var active = rec.GetProperty("active").GetBoolean();
        IsRecording = active;
        if (active)
        {
            RecordingSeconds = rec.GetProperty("seconds").GetDouble();
            EncoderName = rec.GetProperty("encoder").GetString() ?? "—";
            var dropped = rec.GetProperty("dropped").GetInt64();
            var lagged = rec.TryGetProperty("lagged", out var l) ? l.GetInt64() : 0;
            RecordingDetailText = $"{rec.GetProperty("megabytes").GetDouble():0.0} MB · {dropped} dropped" +
                                  (lagged > 0 ? $" · {lagged} lagged" : "");
        }
        else
        {
            RecordingSeconds = 0;
            RecordingDetailText = "";
        }
    }

    /// <summary>Reflects a record.start / record.stop result right away, before the next stats tick.</summary>
    public void SetRecordingConfirmed(bool recording)
    {
        IsRecording = recording;
        if (!recording)
        {
            RecordingSeconds = 0;
            RecordingDetailText = "";
        }
    }

    private void OnUi(Action action)
    {
        if (_dispatcher is null || _dispatcher.HasThreadAccess)
        {
            action();
        }
        else
        {
            _dispatcher.TryEnqueue(() => action());
        }
    }
}
