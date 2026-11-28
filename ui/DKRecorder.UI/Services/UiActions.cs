using System.Diagnostics;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace DKRecorder.Services;

/// <summary>
/// Commands every layout exposes (record, clip, capture mode, go live, open folder...). Keeping them here
/// means the three layouts differ only in arrangement, never in behavior.
/// </summary>
public static class UiActions
{
    private static bool _recordBusy;

    /// <summary>Starts or stops recording, depending on the current state.</summary>
    public static async Task ToggleRecordAsync()
    {
        if (_recordBusy)
        {
            return;
        }
        _recordBusy = true;
        try
        {
            if (App.State.IsRecording)
            {
                var result = await RunAsync("record.stop", null, "Recording");
                if (result is { } r)
                {
                    App.State.SetRecordingConfirmed(false);
                    var dropped = r.TryGetProperty("dropped", out var d) ? d.GetInt64() : 0;
                    var seconds = r.TryGetProperty("seconds", out var s) ? s.GetDouble() : 0;
                    App.Window?.Notify(dropped > 0
                        ? $"Stopped after {seconds:0} s. {dropped} frames dropped. Saving…"
                        : $"Stopped after {seconds:0} s. Saving…");
                }
            }
            else
            {
                var parameters = new JsonObject
                {
                    ["codec"] = UiSettings.Current.Codec,
                    ["quality"] = UiSettings.Current.Quality,
                };
                if (App.State.PreviewAdapterLuid is { } luid)
                {
                    parameters["adapter"] = luid;
                }
                if (await RunAsync("record.start", parameters, "Recording") is not null)
                {
                    App.State.SetRecordingConfirmed(true);
                }
            }
        }
        finally
        {
            _recordBusy = false;
        }
    }

    /// <summary>
    /// Saves the last N seconds. With the replay buffer off, the first press turns it on instead: nothing
    /// has been kept yet, so there's nothing to save.
    /// </summary>
    public static async Task SaveClipAsync()
    {
        var state = App.State;
        if (!state.ReplayActive)
        {
            if (await SetReplayBufferAsync(true))
            {
                App.Window?.Notify($"Replay buffer on. From now on, Save clip keeps the last {AppState.Words(state.ReplayLengthSeconds)}.");
            }
            return;
        }
        if (await RunAsync("replay.save", null, "Saving clips") is { } result &&
            result.TryGetProperty("seconds", out var seconds))
        {
            App.Window?.Notify($"Saving the last {AppState.Clock(seconds.GetDouble())}…");
        }
    }

    /// <summary>Turns the replay buffer on or off and remembers the choice.</summary>
    public static async Task<bool> SetReplayBufferAsync(bool enabled)
    {
        if (await RunAsync("replay.set", App.State.ReplayParameters(enabled), "The replay buffer") is not { } result)
        {
            return false;
        }
        App.State.ApplyReplayState(result);
        UiSettings.Current.ReplayEnabled = enabled;
        UiSettings.Save();
        return true;
    }

    public static Task ToggleReplayBufferAsync() => SetReplayBufferAsync(!App.State.ReplayActive);

    /// <summary>New length (seconds). A running buffer restarts with it.</summary>
    public static async Task SetReplayLengthAsync(int seconds)
    {
        UiSettings.Current.ReplaySeconds = seconds;
        UiSettings.Save();
        App.State.RaiseReplayLength();
        if (App.State.ReplayActive)
        {
            await SetReplayBufferAsync(true);
        }
    }

    /// <summary>
    /// Codec or quality changed. The replay buffer shares the encoder, so it restarts with the new settings
    /// (what it held so far is dropped). A recording in progress keeps its settings until it stops.
    /// </summary>
    public static async Task ApplyEncoderSettingsAsync()
    {
        if (App.State.ReplayActive && !App.State.IsRecording)
        {
            await SetReplayBufferAsync(true);
        }
    }

    public static Task GoLiveAsync() => RunAsync("stream.start", null, "Streaming");

    /// <summary>
    /// Switches what's captured. Screen and Game apply directly. Window asks which window first. Region
    /// isn't available yet. If the switch doesn't happen, the selection springs back to the current mode.
    /// </summary>
    public static async Task RequestCaptureModeAsync(string mode)
    {
        var state = App.State;
        if (mode == state.CaptureMode && mode != "Window")
        {
            return;
        }

        JsonObject parameters;
        switch (mode)
        {
            case "Window":
                var window = App.Window is null ? null : await App.Window.PickWindowAsync();
                if (window is null)
                {
                    state.SetCaptureModeConfirmed(state.CaptureMode); // spring back
                    ForceCaptureModeRefresh();
                    return;
                }
                parameters = new JsonObject { ["mode"] = "window", ["window"] = window.Id };
                break;
            case "Region":
                App.Window?.Notify("Region capture arrives in the next update.");
                ForceCaptureModeRefresh();
                return;
            default:
                parameters = new JsonObject { ["mode"] = mode.ToLowerInvariant() };
                break;
        }

        if (await RunAsync("capture.set", parameters, "That capture mode") is null)
        {
            ForceCaptureModeRefresh();
            return;
        }
        state.SetCaptureModeConfirmed(mode);
        if (mode is "Screen" or "Game")
        {
            UiSettings.Current.CaptureMode = mode;
            UiSettings.Save();
        }
        if (mode == "Game")
        {
            App.Window?.Notify("Game mode follows whatever runs full screen.");
        }
    }

    /// <summary>Re-sends the current mode so radio buttons that were toggled optimistically spring back.</summary>
    private static void ForceCaptureModeRefresh() => App.State.RaiseCaptureModeChanged();

    public static void OpenRecordingsFolder()
    {
        Directory.CreateDirectory(Library.Folder);
        Process.Start(new ProcessStartInfo("explorer.exe", $"\"{Library.Folder}\"") { UseShellExecute = true });
    }

    public static void OpenFile(string path)
    {
        if (File.Exists(path))
        {
            Process.Start(new ProcessStartInfo(path) { UseShellExecute = true });
        }
    }

    public static void OpenLogsFolder()
    {
        Directory.CreateDirectory(AppLog.Directory);
        Process.Start(new ProcessStartInfo("explorer.exe", $"\"{AppLog.Directory}\"") { UseShellExecute = true });
    }

    public static void OpenSettings() => App.Window?.OpenSettings();

    public static void SwitchLayout(UiLayout layout) => App.Window?.ShowLayout(layout);

    public static void Exit() => App.Window?.Close();

    /// <summary>Runs an engine command and turns failures into a toast. Returns the result, or null on failure.</summary>
    private static async Task<JsonElement?> RunAsync(string method, JsonObject? parameters, string feature)
    {
        if (!App.State.IsConnected)
        {
            App.Window?.Notify("The engine isn't running yet.");
            return null;
        }
        try
        {
            return await App.State.Engine.InvokeAsync(method, parameters, timeout: TimeSpan.FromSeconds(20));
        }
        catch (EngineException ex) when (ex.IsNotImplemented)
        {
            App.Window?.Notify($"{feature} isn't available in this build yet.");
        }
        catch (EngineException ex)
        {
            App.Window?.Notify(ex.Message);
        }
        catch (Exception ex) when (ex is IOException or TimeoutException or InvalidOperationException)
        {
            App.Window?.Notify("The engine didn't respond. Try again in a moment.");
        }
        return null;
    }
}
