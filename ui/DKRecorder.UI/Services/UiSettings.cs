using System.Text.Json;
using System.Text.Json.Serialization;

namespace DKRecorder.Services;

/// <summary>Per-user UI preferences, stored in %LOCALAPPDATA%\DKRecorder\ui-settings.json.</summary>
public sealed class UiSettings
{
    private static readonly string FilePath = Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "DKRecorder", "ui-settings.json");

    [JsonConverter(typeof(JsonStringEnumConverter<UiLayout>))]
    public UiLayout Layout { get; set; } = UiLayout.Studio;

    /// <summary>LUID of the GPU the preview runs on, or null for automatic.</summary>
    public string? PreviewAdapter { get; set; }

    public string CaptureMode { get; set; } = "Screen";

    /// <summary>Include the mouse pointer in the capture.</summary>
    public bool ShowCursor { get; set; } = true;

    /// <summary>Recording codec: "h264" (plays everywhere) or "hevc" (smaller files).</summary>
    public string Codec { get; set; } = "h264";

    /// <summary>Constant-quality preset: small, balanced, high or max.</summary>
    public string Quality { get; set; } = "high";

    /// <summary>Audio channels by id ("desktop", "app", "mic"). Missing entries use the engine's defaults.</summary>
    public Dictionary<string, AudioSourceSettings> Audio { get; set; } = [];

    /// <summary>Save each audio source as its own track as well as the mix.</summary>
    public bool AudioMultitrack { get; set; } = true;

    /// <summary>Turn the replay buffer on whenever DKRecorder opens (and the engine connects).</summary>
    public bool ReplayOnStartup { get; set; } = true;

    /// <summary>How much the replay buffer keeps: 30, 60, 120 or 300 seconds.</summary>
    public int ReplaySeconds { get; set; } = 120;

    /// <summary>Live streaming service: "twitch", "youtube" or "custom".</summary>
    public string StreamService { get; set; } = "twitch";

    /// <summary>Ingest address for the custom service (rtmp:// or rtmps://).</summary>
    public string StreamCustomServer { get; set; } = "";

    /// <summary>The stream key, encrypted for this Windows user (DPAPI, see SecretStore). Never plain text.</summary>
    public string StreamKeyProtected { get; set; } = "";

    /// <summary>Stream video bitrate in kb/s.</summary>
    public int StreamBitrate { get; set; } = 6000;

    /// <summary>Studio scenes (each with its layers). Empty = one capture-only scene is made on start.</summary>
    public List<SceneSettings> Scenes { get; set; } = [];

    /// <summary>Index into Scenes of the scene on program.</summary>
    public int ActiveScene { get; set; }

    public static UiSettings Current { get; private set; } = new();

    public static void Load()
    {
        try
        {
            if (File.Exists(FilePath))
            {
                Current = JsonSerializer.Deserialize(File.ReadAllText(FilePath), UiSettingsJson.Default.UiSettings) ?? new();
            }
        }
        catch (Exception ex) when (ex is IOException or JsonException or UnauthorizedAccessException)
        {
            AppLog.Warn($"Ignoring unreadable UI settings: {ex.Message}");
            Current = new();
        }
    }

    public static void Save()
    {
        try
        {
            Directory.CreateDirectory(Path.GetDirectoryName(FilePath)!);
            File.WriteAllText(FilePath, JsonSerializer.Serialize(Current, UiSettingsJson.Default.UiSettings));
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            AppLog.Warn($"Could not save UI settings: {ex.Message}");
        }
    }
}

public sealed class AudioSourceSettings
{
    public bool Enabled { get; set; } = true;
    /// <summary>Endpoint id, or "" to follow the Windows default device.</summary>
    public string Device { get; set; } = "";
    /// <summary>Fader position 0..1.</summary>
    public double Volume { get; set; } = 1.0;
    public bool Muted { get; set; }
}

[JsonSourceGenerationOptions(WriteIndented = true)]
[JsonSerializable(typeof(UiSettings))]
internal sealed partial class UiSettingsJson : JsonSerializerContext;
