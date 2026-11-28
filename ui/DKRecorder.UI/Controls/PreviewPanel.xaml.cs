using System.ComponentModel;
using System.Text.Json.Nodes;
using DKRecorder.Interop;
using DKRecorder.Services;
using Microsoft.UI.Dispatching;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace DKRecorder.Controls;

/// <summary>
/// Live preview. The engine renders and presents into a composition surface. This control only attaches
/// the surface handle to its SwapChainPanel and reports size changes, so it does no per-frame work. When
/// the control unloads (page change, window closed), it detaches and the engine stops rendering.
/// </summary>
public sealed partial class PreviewPanel : UserControl
{
    /// <summary>
    /// The engine shows one preview at a time. During a layout switch the new panel's Loaded can fire
    /// before the old panel's Unloaded, so a panel claims ownership *before* it attaches, and an unloading
    /// panel tells the engine to detach only if it still owns the preview.
    /// </summary>
    private static PreviewPanel? _owner;

    private readonly DispatcherQueueTimer _resizeDebounce;
    private IntPtr _surface;
    private bool _loaded;
    private bool _attached;
    private bool _attaching;
    private string? _adapterName;

    /// <summary>Show the "Preview · fps · GPU" badge over the frame (off in layouts that show it elsewhere).</summary>
    public bool ShowBadge { get; set; } = true;

    public PreviewPanel()
    {
        InitializeComponent();
        _resizeDebounce = DispatcherQueue.CreateTimer();
        _resizeDebounce.Interval = TimeSpan.FromMilliseconds(120);
        _resizeDebounce.IsRepeating = false;
        _resizeDebounce.Tick += (_, _) => _ = SyncSizeAsync();

        Loaded += OnLoaded;
        Unloaded += OnUnloaded;
        Swap.SizeChanged += (_, _) => DebounceResize();
        Swap.CompositionScaleChanged += (_, _) => DebounceResize();
    }

    private static AppState State => App.State;

    private void OnLoaded(object sender, RoutedEventArgs e)
    {
        _loaded = true;
        State.PropertyChanged += OnStateChanged;
        if (!State.IsConnected)
        {
            ShowStatus("Waiting for the engine…", busy: true);
        }
        _ = AttachAsync();
    }

    private async void OnUnloaded(object sender, RoutedEventArgs e)
    {
        _loaded = false;
        State.PropertyChanged -= OnStateChanged;
        _resizeDebounce.Stop();
        await DetachAsync();
    }

    private void OnStateChanged(object? sender, PropertyChangedEventArgs e)
    {
        switch (e.PropertyName)
        {
            case nameof(AppState.IsConnected):
                if (State.IsConnected)
                {
                    _ = AttachAsync();
                }
                else
                {
                    // The engine's surface died with it. Drop ours and wait for the reconnect.
                    SwapChainPanelInterop.Clear(Swap);
                    ReleaseSurface();
                    _attached = false;
                    ShowStatus("Waiting for the engine…", busy: true);
                }
                break;
            case nameof(AppState.PreviewAdapterLuid):
                _attached = false;
                _ = AttachAsync();
                break;
            case nameof(AppState.PreviewFps):
                UpdateBadge();
                break;
            case nameof(AppState.CaptureState):
                UpdateHint();
                break;
        }
    }

    private void DebounceResize()
    {
        _resizeDebounce.Stop();
        _resizeDebounce.Start();
    }

    private (int Width, int Height, double Scale) PixelSize()
    {
        var scale = Swap.CompositionScaleX > 0 ? Swap.CompositionScaleX : 1.0;
        return ((int)Math.Round(Swap.ActualWidth * scale), (int)Math.Round(Swap.ActualHeight * scale), scale);
    }

    private async Task AttachAsync()
    {
        if (!_loaded || _attaching || !State.IsConnected)
        {
            return;
        }
        var (width, height, scale) = PixelSize();
        if (width < 16 || height < 16)
        {
            return; // not laid out yet. The first SizeChanged retries.
        }

        _attaching = true;
        _owner = this;
        try
        {
            var parameters = new JsonObject
            {
                ["width"] = width,
                ["height"] = height,
                ["scale"] = scale,
                ["fps"] = 60,
            };
            if (State.PreviewAdapterLuid is { } luid)
            {
                parameters["adapter"] = luid;
            }

            var result = await State.Engine.InvokeAsync("preview.attach", parameters);
            var handle = new IntPtr(result.GetProperty("handle").GetInt64());
            try
            {
                SwapChainPanelInterop.SetSwapChainHandle(Swap, handle);
            }
            catch
            {
                NativeMethods.CloseHandle(handle);
                throw;
            }

            // The panel now shows the new surface. Release the previous one.
            ReleaseSurface();
            _surface = handle;
            _attached = true;
            _adapterName = AppState.CleanGpuName(result.GetProperty("adapterName").GetString());
            State.PreviewAdapterName = _adapterName;
            Placeholder.Visibility = Visibility.Collapsed;
            UpdateBadge();
            UpdateHint();
            AppLog.Info($"Preview attached: {width}x{height} @ {scale:0.##}x on {_adapterName}");
        }
        catch (EngineException ex)
        {
            ShowStatus($"Preview unavailable: {ex.Message}", busy: false);
            AppLog.Warn($"preview.attach failed: {ex.Message}");
        }
        catch (Exception ex) when (ex is IOException or TimeoutException)
        {
            ShowStatus("Preview unavailable. The engine didn't respond.", busy: false);
            AppLog.Error($"preview.attach failed: {ex}");
        }
        catch (Exception ex)
        {
            // AttachAsync runs fire-and-forget, so anything not caught here would vanish silently.
            ShowStatus("Preview couldn't be shown. See ui.log for details.", busy: false);
            AppLog.Error($"preview.attach failed: {ex}");
        }
        finally
        {
            _attaching = false;
        }
    }

    private async Task SyncSizeAsync()
    {
        if (!_attached)
        {
            await AttachAsync();
            return;
        }
        var (width, height, scale) = PixelSize();
        if (width < 16 || height < 16 || !State.IsConnected)
        {
            return;
        }
        try
        {
            await State.Engine.InvokeAsync("preview.resize",
                new JsonObject { ["width"] = width, ["height"] = height, ["scale"] = scale });
        }
        catch (Exception ex) when (ex is EngineException or IOException or TimeoutException or InvalidOperationException)
        {
            AppLog.Warn($"preview.resize failed: {ex.Message}");
        }
    }

    private async Task DetachAsync()
    {
        SwapChainPanelInterop.Clear(Swap);
        ReleaseSurface();
        _attached = false;
        if (!ReferenceEquals(_owner, this))
        {
            return; // another panel took over the preview; don't stop its stream
        }
        _owner = null;
        if (!State.IsConnected)
        {
            return;
        }
        try
        {
            await State.Engine.InvokeAsync("preview.detach");
        }
        catch (Exception ex) when (ex is EngineException or IOException or TimeoutException or InvalidOperationException)
        {
            AppLog.Warn($"preview.detach failed: {ex.Message}");
        }
    }

    private void ReleaseSurface()
    {
        if (_surface != IntPtr.Zero)
        {
            NativeMethods.CloseHandle(_surface);
            _surface = IntPtr.Zero;
        }
    }

    private void ShowStatus(string text, bool busy)
    {
        PlaceholderText.Text = text;
        Spinner.IsActive = busy;
        Spinner.Visibility = busy ? Visibility.Visible : Visibility.Collapsed;
        Placeholder.Visibility = Visibility.Visible;
        Badge.Visibility = Visibility.Collapsed;
    }

    private void UpdateHint()
    {
        (string Title, string Body)? hint = State.CaptureState switch
        {
            "waiting" => ("Waiting for a game", "Start a game or switch one to full screen. Capture picks it up automatically."),
            "lost" => ("The captured window closed", "Choose another window, or switch to Screen."),
            _ => null,
        };
        Hint.Visibility = hint is null || !_attached ? Visibility.Collapsed : Visibility.Visible;
        if (hint is { } h)
        {
            HintTitle.Text = h.Title;
            HintBody.Text = h.Body;
        }
    }

    private void UpdateBadge()
    {
        if (!_attached || !ShowBadge)
        {
            return;
        }
        var fps = State.PreviewFps > 0 ? $"{State.PreviewFps:0} fps" : "…";
        BadgeText.Text = $"Preview · {fps} · {_adapterName}";
        Badge.Visibility = Visibility.Visible;
    }
}
