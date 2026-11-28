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

    /// <summary>Turns the replay buffer on or off for now (startup behaviour is its own setting).</summary>
    public static async Task<bool> SetReplayBufferAsync(bool enabled)
    {
        if (await RunAsync("replay.set", App.State.ReplayParameters(enabled), "The replay buffer") is not { } result)
        {
            return false;
        }
        App.State.ApplyReplayState(result);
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

    private static bool _streamBusy;

    /// <summary>Goes live, or ends the stream. Without a stream key yet, opens Settings at Streaming.</summary>
    public static async Task GoLiveAsync()
    {
        var state = App.State;
        if (_streamBusy)
        {
            return;
        }
        _streamBusy = true;
        try
        {
            if (state.IsLive)
            {
                if (await RunAsync("stream.stop", null, "Streaming") is not null)
                {
                    state.SetStreamEnded();
                    App.Window?.Notify("Stream ended.");
                }
                return;
            }
            if (!state.StreamConfigured)
            {
                App.Window?.Notify("Add your stream key first: Settings → Streaming.");
                App.Window?.OpenSettings();
                return;
            }
            if (await RunAsync("stream.start", state.StreamParameters(), "Streaming") is not null)
            {
                state.SetStreamStarting();
                App.Window?.Notify($"Connecting to {state.StreamServiceName}…");
            }
        }
        finally
        {
            _streamBusy = false;
        }
    }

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

    /// <summary>Shows or hides the mouse pointer in the capture, and remembers it.</summary>
    public static async Task SetShowCursorAsync(bool show)
    {
        UiSettings.Current.ShowCursor = show;
        UiSettings.Save();
        try
        {
            await App.State.Engine.InvokeAsync("capture.cursor", new JsonObject { ["show"] = show });
        }
        catch (Exception ex) when (ex is EngineException or IOException or TimeoutException or InvalidOperationException)
        {
            AppLog.Warn($"Setting the cursor failed: {ex.Message}");
        }
    }

    /// <summary>Adds an image, text or colour-block layer to the active scene (image asks for the file).</summary>
    public static async Task<SceneLayer?> AddLayerAsync(string kind)
    {
        switch (kind)
        {
            case "image":
                return await PickImageAsync() is { } path ? App.State.Scene.AddImage(path) : null;
            case "text":
                return App.State.Scene.AddText();
            case "color":
                return App.State.Scene.AddColor();
            case "camera":
                return await App.State.Scene.AddCameraAsync();
            default:
                return null;
        }
    }

    /// <summary>The Windows file picker for a PNG/JPEG/... image, or null if cancelled.</summary>
    public static async Task<string?> PickImageAsync()
    {
        if (App.Window is null)
        {
            return null;
        }
        var picker = new Windows.Storage.Pickers.FileOpenPicker
        {
            ViewMode = Windows.Storage.Pickers.PickerViewMode.Thumbnail,
            SuggestedStartLocation = Windows.Storage.Pickers.PickerLocationId.PicturesLibrary,
        };
        foreach (var ext in new[] { ".png", ".jpg", ".jpeg", ".bmp", ".gif", ".webp", ".tif", ".tiff" })
        {
            picker.FileTypeFilter.Add(ext);
        }
        WinRT.Interop.InitializeWithWindow.Initialize(picker, WinRT.Interop.WindowNative.GetWindowHandle(App.Window));
        var file = await picker.PickSingleFileAsync();
        return file?.Path;
    }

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
