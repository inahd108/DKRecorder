using System.Text.Json;
using System.Text.Json.Nodes;

namespace DKRecorder.Services;

/// <summary>Live streaming state, fed by engine.stats (video.stream) and stream.state events.</summary>
public sealed partial class AppState
{
    public static readonly IReadOnlyDictionary<string, string> StreamServers = new Dictionary<string, string>
    {
        // Encrypted ingest (RTMPS), so the stream key never crosses the network in plain text.
        ["twitch"] = "rtmps://live.twitch.tv:443/app",
        ["youtube"] = "rtmps://a.rtmps.youtube.com:443/live2",
    };

    private string _streamState = "idle"; // idle, connecting, live, reconnecting, ended, failed
    private double _streamSeconds;
    private double _streamKbps;
    private long _streamDropped;

    public bool IsLive => _streamState is "connecting" or "live" or "reconnecting";

    public string StreamState
    {
        get => _streamState;
        private set
        {
            if (SetProperty(ref _streamState, value))
            {
                RaiseStreamText();
            }
        }
    }

    /// <summary>"Go live" or "End stream".</summary>
    public string GoLiveText => IsLive ? "End stream" : "Go live";

    /// <summary>"LIVE 00:12:34", "Connecting…", or empty.</summary>
    public string LiveBadgeText => _streamState switch
    {
        "live" => $"LIVE {TimeSpan.FromSeconds(Math.Floor(_streamSeconds)):hh\\:mm\\:ss}",
        "connecting" => "Connecting…",
        "reconnecting" => "Reconnecting…",
        _ => "",
    };

    /// <summary>Status bar: "Live 6,012 kb/s · 0 dropped".</summary>
    public string StreamStatusText => _streamState switch
    {
        "live" => $"Live {_streamKbps:N0} kb/s · {_streamDropped} dropped",
        "connecting" => "Connecting to the server…",
        "reconnecting" => "Connection lost, reconnecting…",
        _ => "Not live",
    };

    public double LiveDotOpacity => IsLive ? 1.0 : 0.0;

    public string StreamServiceName => UiSettings.Current.StreamService switch
    {
        "youtube" => "YouTube",
        "custom" => "custom server",
        _ => "Twitch",
    };

    public string StreamServer =>
        StreamServers.TryGetValue(UiSettings.Current.StreamService, out var server) ? server : UiSettings.Current.StreamCustomServer.Trim();

    public bool StreamConfigured =>
        StreamServer.Length > 0 && SecretStore.Unprotect(UiSettings.Current.StreamKeyProtected).Length > 0;

    /// <summary>stream.start parameters (includes the decrypted key; never log them).</summary>
    public JsonObject StreamParameters()
    {
        var p = new JsonObject
        {
            ["server"] = StreamServer,
            ["key"] = SecretStore.Unprotect(UiSettings.Current.StreamKeyProtected),
            ["bitrate"] = UiSettings.Current.StreamBitrate,
        };
        if (PreviewAdapterLuid is { } luid)
        {
            p["adapter"] = luid;
        }
        return p;
    }

    /// <summary>A stream.start result (before the first stats tick arrives).</summary>
    public void SetStreamStarting() => StreamState = "connecting";

    public void SetStreamEnded() => StreamState = "idle";

    private void ApplyStreamStats(JsonElement stream)
    {
        if (stream.ValueKind != JsonValueKind.Object || !stream.GetProperty("active").GetBoolean())
        {
            if (IsLive)
            {
                StreamState = "idle";
            }
            return;
        }
        _streamSeconds = stream.GetProperty("seconds").GetDouble();
        _streamKbps = stream.GetProperty("kbps").GetDouble();
        _streamDropped = stream.GetProperty("dropped").GetInt64();
        var state = stream.GetProperty("state").GetString() ?? "live";
        if (state == StreamState)
        {
            RaiseStreamText(); // time and rate changed
        }
        StreamState = state;
    }

    private void OnStreamStateEvent(JsonElement data)
    {
        var state = data.TryGetProperty("state", out var s) ? s.GetString() ?? "" : "";
        var error = data.TryGetProperty("error", out var e) ? e.GetString() ?? "" : "";
        switch (state)
        {
            case "live":
                App.Window?.Notify($"You're live on {StreamServiceName}.");
                break;
            case "failed":
                App.Window?.Notify(error.Length > 0 ? error : "The stream couldn't connect.");
                state = "idle";
                break;
            case "reconnecting" when error.Length > 0 && _streamState == "live":
                App.Window?.Notify("Stream connection lost. Reconnecting…");
                break;
            case "ended":
                state = "idle";
                break;
        }
        StreamState = state;
    }

    private void RaiseStreamText()
    {
        OnPropertyChanged(nameof(IsLive));
        OnPropertyChanged(nameof(GoLiveText));
        OnPropertyChanged(nameof(LiveBadgeText));
        OnPropertyChanged(nameof(StreamStatusText));
        OnPropertyChanged(nameof(LiveDotOpacity));
    }

    /// <summary>After the streaming settings changed.</summary>
    public void RaiseStreamSettings()
    {
        OnPropertyChanged(nameof(StreamServiceName));
        OnPropertyChanged(nameof(StreamServer));
        OnPropertyChanged(nameof(StreamConfigured));
    }
}
