using System.Text.Json;
using System.Text.Json.Nodes;

namespace DKRecorder.Services;

/// <summary>Replay buffer state ("save the last 2 minutes"), fed by engine.stats and replay.* results.</summary>
public sealed partial class AppState
{
    private bool _replayActive;
    private double _replayBufferedSeconds;
    private double _replayMegabytes;
    private string _replayHotkey = "Alt+F10";
    private bool _replayHotkeyRegistered = true;

    /// <summary>The engine is keeping the last N seconds ready to save.</summary>
    public bool ReplayActive
    {
        get => _replayActive;
        private set
        {
            if (SetProperty(ref _replayActive, value))
            {
                RaiseReplayText();
            }
        }
    }

    public double ReplayBufferedSeconds
    {
        get => _replayBufferedSeconds;
        private set
        {
            if (SetProperty(ref _replayBufferedSeconds, value))
            {
                RaiseReplayText();
            }
        }
    }

    public int ReplayLengthSeconds => UiSettings.Current.ReplaySeconds;

    /// <summary>"2:00".</summary>
    public string ReplayLengthText => Clock(ReplayLengthSeconds);

    /// <summary>"Save last 2 min".</summary>
    public string SaveClipText => $"Save last {Words(ReplayLengthSeconds)}";

    /// <summary>Console strip: "on · 1:12 of 2:00 ready · 85 MB in memory", or what turning it on does.</summary>
    public string ReplayStatusText => ReplayActive
        ? $"on · {Clock(ReplayBufferedSeconds)} of {ReplayLengthText} ready · {_replayMegabytes:0} MB in memory"
        : $"off · keeps the last {ReplayLengthText} ready to save";

    /// <summary>Status bar: "Replay 1:12 / 2:00" or "Replay off".</summary>
    public string ReplayShortText => ReplayActive ? $"Replay {Clock(ReplayBufferedSeconds)} / {ReplayLengthText}" : "Replay off";

    public string ReplayHeaderText => ReplayActive ? "Replay buffer on" : "Replay buffer off";
    public string ReplayToggleText => ReplayActive ? "Turn off" : "Turn on";
    public string ReplayBarText => ReplayActive ? "" : "Turn on to save moments after they happen";
    public double ReplayDotOpacity => ReplayActive ? 1.0 : 0.25;

    /// <summary>How full the buffer is, 0..1.</summary>
    public double ReplayFill => ReplayActive ? Math.Clamp(ReplayBufferedSeconds / Math.Max(1, ReplayLengthSeconds), 0, 1) : 0;

    // Time marks under the Console strip, oldest first.
    public string ReplayTick1 => $"-{Clock(ReplayLengthSeconds)}";
    public string ReplayTick2 => $"-{Clock(ReplayLengthSeconds * 3 / 4.0)}";
    public string ReplayTick3 => $"-{Clock(ReplayLengthSeconds / 2.0)}";
    public string ReplayTick4 => $"-{Clock(ReplayLengthSeconds / 4.0)}";

    public string ReplayTooltip => ReplayActive
        ? $"Save the last {Words(ReplayLengthSeconds)} ({_replayHotkey})"
        : $"Turn on the replay buffer, then save the last {Words(ReplayLengthSeconds)} at any time";

    public string ReplayHotkeyText => _replayHotkeyRegistered
        ? $"{_replayHotkey} saves a clip from anywhere, even inside a full-screen game, with the DKRecorder window closed."
        : $"{_replayHotkey} is already used by another app (NVIDIA's overlay uses it too). Save clips with the button instead.";

    /// <summary>On connect: starts the replay buffer if "start when DKRecorder opens" is on, else reads its state.</summary>
    private async Task RestoreReplayAsync()
    {
        try
        {
            if (UiSettings.Current.ReplayOnStartup)
            {
                ApplyReplayState(await Engine.InvokeAsync("replay.set", ReplayParameters(true)));
            }
            else
            {
                ApplyReplayState(await Engine.InvokeAsync("replay.state"));
            }
        }
        catch (Exception ex) when (ex is EngineException or IOException or TimeoutException or InvalidOperationException)
        {
            AppLog.Warn($"Restoring the replay buffer failed: {ex.Message}");
        }
    }

    /// <summary>replay.set parameters for the saved length, codec and quality.</summary>
    public JsonObject ReplayParameters(bool enabled)
    {
        var p = new JsonObject
        {
            ["enabled"] = enabled,
            ["seconds"] = UiSettings.Current.ReplaySeconds,
            ["codec"] = UiSettings.Current.Codec,
            ["quality"] = UiSettings.Current.Quality,
        };
        if (enabled && PreviewAdapterLuid is { } luid)
        {
            p["adapter"] = luid;
        }
        return p;
    }

    /// <summary>A replay.set / replay.state result.</summary>
    public void ApplyReplayState(JsonElement state)
    {
        if (state.ValueKind != JsonValueKind.Object)
        {
            return;
        }
        if (state.TryGetProperty("active", out var active))
        {
            ReplayActive = active.GetBoolean();
        }
        if (state.TryGetProperty("hotkey", out var hotkey))
        {
            _replayHotkey = hotkey.GetString() ?? _replayHotkey;
        }
        if (state.TryGetProperty("hotkeyRegistered", out var registered))
        {
            _replayHotkeyRegistered = registered.GetBoolean();
        }
        OnPropertyChanged(nameof(ReplayHotkeyText));
        RaiseReplayText();
    }

    /// <summary>The "replay" object of engine.stats' video block (absent while the pipeline is idle).</summary>
    private void ApplyReplayStats(JsonElement replay)
    {
        if (replay.ValueKind != JsonValueKind.Object || !replay.GetProperty("active").GetBoolean())
        {
            ReplayActive = false;
            ReplayBufferedSeconds = 0;
            return;
        }
        ReplayActive = true;
        _replayMegabytes = replay.GetProperty("megabytes").GetDouble();
        ReplayBufferedSeconds = replay.GetProperty("buffered").GetDouble();
    }

    /// <summary>After the length setting changed.</summary>
    public void RaiseReplayLength()
    {
        OnPropertyChanged(nameof(ReplayLengthSeconds));
        OnPropertyChanged(nameof(ReplayLengthText));
        OnPropertyChanged(nameof(SaveClipText));
        foreach (var name in new[] { nameof(ReplayTick1), nameof(ReplayTick2), nameof(ReplayTick3), nameof(ReplayTick4) })
        {
            OnPropertyChanged(name);
        }
        RaiseReplayText();
    }

    private void RaiseReplayText()
    {
        OnPropertyChanged(nameof(ReplayStatusText));
        OnPropertyChanged(nameof(ReplayShortText));
        OnPropertyChanged(nameof(ReplayHeaderText));
        OnPropertyChanged(nameof(ReplayToggleText));
        OnPropertyChanged(nameof(ReplayBarText));
        OnPropertyChanged(nameof(ReplayDotOpacity));
        OnPropertyChanged(nameof(ReplayFill));
        OnPropertyChanged(nameof(ReplayTooltip));
    }

    /// <summary>"2:00", "0:30", "1:12".</summary>
    public static string Clock(double seconds)
    {
        var s = (int)Math.Round(Math.Max(0, seconds));
        return $"{s / 60}:{s % 60:00}";
    }

    /// <summary>"30 s", "1 min", "2 min", "90 s".</summary>
    public static string Words(int seconds) => seconds % 60 == 0 ? $"{seconds / 60} min" : $"{seconds} s";
}
