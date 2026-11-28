using System.Collections.ObjectModel;
using System.Text.Json;
using System.Text.Json.Nodes;
using CommunityToolkit.Mvvm.ComponentModel;
using Microsoft.UI.Dispatching;

namespace DKRecorder.Services;

/// <summary>An audio endpoint as reported by the engine's audio.devices method.</summary>
public sealed record AudioDevice(string Id, string Name, bool IsDefault);

/// <summary>
/// One mixer channel (desktop audio, app audio or microphone). Display properties follow the engine;
/// the Set* methods are user actions: they update the UI at once, tell the engine, and save the choice.
/// </summary>
public sealed class AudioSource : ObservableObject
{
    private const string Minus = "−";
    private readonly AudioMixer _mixer;
    private string _label;
    private bool _enabled;
    private double _volumePercent = 100;
    private bool _muted;
    private string _state = "idle";
    private string _error = "";
    private string _deviceId = "";
    private string _deviceName = "";
    private double _level;
    private double _peakDb = -100;

    internal AudioSource(AudioMixer mixer, string id, string label, string icon, bool enabled)
    {
        _mixer = mixer;
        Id = id;
        _label = label;
        Icon = icon;
        _enabled = enabled;
    }

    public string Id { get; }
    public string Icon { get; }
    public bool HasDevice => Id != "app";

    public string Label { get => _label; private set => SetProperty(ref _label, value); }

    public bool Enabled
    {
        get => _enabled;
        private set
        {
            if (SetProperty(ref _enabled, value))
            {
                OnPropertyChanged(nameof(StatusText));
                OnPropertyChanged(nameof(RowOpacity));
                OnPropertyChanged(nameof(HasProblem));
            }
        }
    }

    /// <summary>Fader position 0..100 (the engine applies a cubic taper; 100 = unity gain).</summary>
    public double VolumePercent { get => _volumePercent; private set => SetProperty(ref _volumePercent, value); }

    public bool Muted
    {
        get => _muted;
        private set
        {
            if (SetProperty(ref _muted, value))
            {
                OnPropertyChanged(nameof(MuteIcon));
            }
        }
    }

    /// <summary>off, idle, starting, running, unavailable or waiting (app audio without a window or game).</summary>
    public string State
    {
        get => _state;
        private set
        {
            if (SetProperty(ref _state, value))
            {
                OnPropertyChanged(nameof(StatusText));
                OnPropertyChanged(nameof(HasProblem));
            }
        }
    }

    public string Error { get => _error; private set { if (SetProperty(ref _error, value)) { OnPropertyChanged(nameof(StatusText)); } } }
    public string DeviceId { get => _deviceId; private set => SetProperty(ref _deviceId, value); }
    public string DeviceName { get => _deviceName; private set { if (SetProperty(ref _deviceName, value)) { OnPropertyChanged(nameof(StatusText)); } } }

    /// <summary>Meter fill 0..1: peak level on a −60..0 dB scale, with a falling decay.</summary>
    public double Level { get => _level; private set => SetProperty(ref _level, value); }

    public string PeakText => _peakDb <= -60 ? $"{Minus}∞ dB" : $"{(_peakDb < -0.5 ? Minus : "")}{Math.Abs(_peakDb):0} dB";

    public string MuteIcon => Muted ? "mute" : Icon;
    public double RowOpacity => Enabled ? 1.0 : 0.45;
    public bool HasProblem => Enabled && State == "unavailable";

    /// <summary>What a row shows under the name: the device, why it isn't working, or "Off".</summary>
    public string StatusText => !Enabled ? "Off"
        : State == "unavailable" && Error.Length > 0 ? Error
        : State == "waiting" ? "Waiting for a window or game"
        : DeviceName.Length > 0 ? DeviceName
        : State == "running" ? "Live" : "Starting…";

    public void SetVolume(double percent)
    {
        percent = Math.Clamp(Math.Round(percent), 0, 100);
        if (Math.Abs(percent - VolumePercent) < 0.5)
        {
            return;
        }
        VolumePercent = percent;
        _mixer.Send(this, new JsonObject { ["volume"] = percent / 100.0 });
    }

    public void SetMuted(bool muted)
    {
        if (muted == Muted)
        {
            return;
        }
        Muted = muted;
        _mixer.Send(this, new JsonObject { ["muted"] = muted });
    }

    public void SetEnabled(bool enabled)
    {
        if (enabled == Enabled)
        {
            return;
        }
        Enabled = enabled;
        if (!enabled)
        {
            ApplyLevel(-100);
        }
        _mixer.Send(this, new JsonObject { ["enabled"] = enabled });
    }

    /// <summary>"" = follow the Windows default device.</summary>
    public void SetDevice(string deviceId)
    {
        if (!HasDevice || deviceId == DeviceId)
        {
            return;
        }
        DeviceId = deviceId;
        _mixer.Send(this, new JsonObject { ["device"] = deviceId });
    }

    internal AudioSourceSettings ToSettings() => new()
    {
        Enabled = Enabled, Device = DeviceId, Volume = VolumePercent / 100.0, Muted = Muted,
    };

    internal void ApplyState(JsonElement j)
    {
        Label = j.GetProperty("label").GetString() ?? Label;
        // Replies to earlier audio.set calls can arrive while the user is still dragging; the user's latest
        // value wins for a moment, or the slider would jump back.
        if (Environment.TickCount64 - _lastLocalChange > 1500)
        {
            Enabled = j.GetProperty("enabled").GetBoolean();
            VolumePercent = Math.Round(j.GetProperty("volume").GetDouble() * 100);
            Muted = j.GetProperty("muted").GetBoolean();
            if (j.TryGetProperty("device", out var d))
            {
                DeviceId = d.GetString() ?? "";
            }
        }
        State = j.GetProperty("state").GetString() ?? "idle";
        Error = j.TryGetProperty("error", out var e) ? e.GetString() ?? "" : "";
        DeviceName = j.TryGetProperty("deviceName", out var n) ? n.GetString() ?? "" : "";
    }

    private long _lastLocalChange;
    internal void MarkLocalChange() => _lastLocalChange = Environment.TickCount64;

    internal void ApplyLevel(double peakDb)
    {
        var target = Math.Clamp((peakDb + 60) / 60, 0, 1);
        // Rise instantly, fall at ~1.2 full scale per second (20 updates/s), like a hardware meter.
        Level = target >= Level ? target : Math.Max(target, Level - 0.06);
        // The readout follows the bar (same decay), so the number and the meter always agree.
        var shownDb = Level <= 0 ? -100 : Level * 60 - 60;
        if (Math.Abs(shownDb - _peakDb) >= 1 || (shownDb <= -60) != (_peakDb <= -60))
        {
            _peakDb = shownDb;
            OnPropertyChanged(nameof(PeakText));
        }
    }
}

/// <summary>
/// The engine's audio mixer as the UI sees it: three channels, live meters, device lists, and the
/// separate-tracks option. Restores the saved setup each time the engine connects.
/// </summary>
public sealed class AudioMixer : ObservableObject
{
    private readonly EngineClient _engine;
    private DispatcherQueueTimer? _saveTimer;
    private bool _multitrack = true;
    private double _masterLevel;

    public AudioMixer(EngineClient engine)
    {
        _engine = engine;
        Desktop = new AudioSource(this, "desktop", "Desktop audio", "speaker", true);
        App = new AudioSource(this, "app", "App audio", "window", false);
        Mic = new AudioSource(this, "mic", "Microphone", "mic", true);
        Sources = [Desktop, App, Mic];
        foreach (var source in Sources)
        {
            source.PropertyChanged += (_, e) =>
            {
                if (e.PropertyName == nameof(AudioSource.Enabled))
                {
                    OnPropertyChanged(nameof(TracksSummary));
                }
            };
        }
    }

    /// <summary>What the next recording's file will hold, e.g. "Mix + 2 tracks".</summary>
    public string TracksSummary
    {
        get
        {
            var separate = Multitrack ? Sources.Count(s => s.Enabled) : 0;
            return separate switch { 0 => "Mix only", 1 => "Mix + 1 track", _ => $"Mix + {separate} tracks" };
        }
    }

    public AudioSource Desktop { get; }
    public AudioSource App { get; }
    public AudioSource Mic { get; }
    public IReadOnlyList<AudioSource> Sources { get; }
    public ObservableCollection<AudioDevice> Inputs { get; } = [];
    public ObservableCollection<AudioDevice> Outputs { get; } = [];

    /// <summary>Also save each source as its own track (the mix is always track 1).</summary>
    public bool Multitrack
    {
        get => _multitrack;
        private set
        {
            if (SetProperty(ref _multitrack, value))
            {
                OnPropertyChanged(nameof(TracksSummary));
            }
        }
    }

    public double MasterLevel { get => _masterLevel; private set => SetProperty(ref _masterLevel, value); }

    public AudioSource? Find(string? id) => Sources.FirstOrDefault(s => s.Id == id);

    public void SetMultitrack(bool on)
    {
        if (on == Multitrack)
        {
            return;
        }
        Multitrack = on;
        _ = SendAsync(new JsonObject { ["multitrack"] = on });
        ScheduleSave();
    }

    /// <summary>Pushes the saved setup to a freshly connected engine, then reads back its state.</summary>
    internal async Task RestoreAsync()
    {
        var saved = UiSettings.Current;
        Multitrack = saved.AudioMultitrack;
        try
        {
            await _engine.InvokeAsync("audio.set", new JsonObject { ["multitrack"] = Multitrack });
            foreach (var source in Sources)
            {
                if (saved.Audio.TryGetValue(source.Id, out var s))
                {
                    var args = new JsonObject
                    {
                        ["source"] = source.Id, ["enabled"] = s.Enabled, ["volume"] = Math.Clamp(s.Volume, 0, 1), ["muted"] = s.Muted,
                    };
                    if (source.HasDevice)
                    {
                        args["device"] = s.Device ?? "";
                    }
                    ApplyState(await _engine.InvokeAsync("audio.set", args));
                }
            }
            ApplyState(await _engine.InvokeAsync("audio.state"));
            await RefreshDevicesAsync();
        }
        catch (Exception ex) when (ex is EngineException or IOException or TimeoutException or InvalidOperationException or KeyNotFoundException)
        {
            AppLog.Warn($"Restoring audio setup failed: {ex.Message}");
        }
    }

    public async Task RefreshDevicesAsync()
    {
        var result = await _engine.InvokeAsync("audio.devices");
        Fill(Inputs, result.GetProperty("inputs"));
        Fill(Outputs, result.GetProperty("outputs"));

        static void Fill(ObservableCollection<AudioDevice> list, JsonElement array)
        {
            list.Clear();
            foreach (var d in array.EnumerateArray())
            {
                list.Add(new AudioDevice(d.GetProperty("id").GetString() ?? "", d.GetProperty("name").GetString() ?? "",
                    d.GetProperty("default").GetBoolean()));
            }
        }
    }

    internal void OnEvent(string name, JsonElement data)
    {
        if (name == "audio.levels")
        {
            var seen = new HashSet<string>();
            foreach (var s in data.GetProperty("sources").EnumerateArray())
            {
                var id = s.GetProperty("id").GetString();
                if (Find(id) is { } source)
                {
                    source.ApplyLevel(s.GetProperty("peak").GetDouble());
                    seen.Add(source.Id);
                }
            }
            foreach (var source in Sources.Where(s => !seen.Contains(s.Id)))
            {
                source.ApplyLevel(-100);
            }
            var master = Math.Clamp((data.GetProperty("master").GetProperty("peak").GetDouble() + 60) / 60, 0, 1);
            MasterLevel = master >= MasterLevel ? master : Math.Max(master, MasterLevel - 0.06);
        }
        else if (name == "audio.changed")
        {
            ApplyState(data);
        }
    }

    /// <summary>Engine gone: meters drop to zero.</summary>
    internal void OnDisconnected()
    {
        foreach (var source in Sources)
        {
            source.ApplyLevel(-100);
        }
        MasterLevel = 0;
    }

    internal void Send(AudioSource source, JsonObject change)
    {
        source.MarkLocalChange();
        change["source"] = source.Id;
        _ = SendAsync(change);
        ScheduleSave();
    }

    private async Task SendAsync(JsonObject args)
    {
        try
        {
            ApplyState(await _engine.InvokeAsync("audio.set", args));
        }
        catch (Exception ex) when (ex is EngineException or IOException or TimeoutException or InvalidOperationException)
        {
            AppLog.Warn($"audio.set failed: {ex.Message}");
        }
    }

    private void ApplyState(JsonElement state)
    {
        if (state.ValueKind != JsonValueKind.Object || !state.TryGetProperty("sources", out var sources))
        {
            return;
        }
        foreach (var s in sources.EnumerateArray())
        {
            Find(s.GetProperty("id").GetString())?.ApplyState(s);
        }
        if (state.TryGetProperty("multitrack", out var m))
        {
            Multitrack = m.GetBoolean();
        }
    }

    /// <summary>Slider drags change the volume many times a second; write the settings file once they settle.</summary>
    private void ScheduleSave()
    {
        if (_saveTimer is null)
        {
            var queue = DispatcherQueue.GetForCurrentThread();
            if (queue is null)
            {
                Save();
                return;
            }
            _saveTimer = queue.CreateTimer();
            _saveTimer.Interval = TimeSpan.FromMilliseconds(600);
            _saveTimer.IsRepeating = false;
            _saveTimer.Tick += (_, _) => Save();
        }
        _saveTimer.Stop();
        _saveTimer.Start();
    }

    private void Save()
    {
        var settings = UiSettings.Current;
        settings.AudioMultitrack = Multitrack;
        foreach (var source in Sources)
        {
            settings.Audio[source.Id] = source.ToSettings();
        }
        UiSettings.Save();
    }
}
