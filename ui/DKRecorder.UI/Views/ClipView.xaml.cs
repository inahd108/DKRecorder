using System.Diagnostics;
using System.Text.Json.Nodes;
using DKRecorder.Services;
using Microsoft.UI.Dispatching;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using Windows.Media.Core;
using Windows.Media.Playback;

namespace DKRecorder.Views;

/// <summary>
/// Plays a recording and saves a trimmed copy: drag the ends of the timeline (or press I and O at the
/// playhead), then save. The engine copies that range without re-encoding; the original stays as it is.
/// </summary>
public sealed partial class ClipView : UserControl
{
    private readonly string _path;
    private readonly MediaPlayer _player = new();
    private readonly DispatcherQueueTimer _timer;
    private double _duration;   // seconds, 0 until the file opens
    private double _start;      // kept range
    private double _end;
    private enum Drag { None, Seek, Start, End }
    private Drag _drag;
    private bool _saving;

    public ClipView(string path)
    {
        _path = path;
        InitializeComponent();
        var info = new FileInfo(path);
        TitleText.Text = Path.GetFileNameWithoutExtension(path);
        MetaText.Text = info.Exists ? $"{info.LastWriteTime:d MMM yyyy HH:mm} · {Library.FriendlySize(info.Length)}" : path;

        _player.MediaOpened += (_, _) => DispatcherQueue.TryEnqueue(OnOpened);
        _player.MediaFailed += (_, e) => DispatcherQueue.TryEnqueue(() =>
        {
            PlayerError.Text = $"This file can't be played here ({e.Error}). Try “Open in player”.";
            PlayerError.Visibility = Visibility.Visible;
        });
        _player.PlaybackSession.PlaybackStateChanged += (_, _) => DispatcherQueue.TryEnqueue(UpdatePlayButton);
        _player.Source = MediaSource.CreateFromUri(new Uri(path));
        Player.SetMediaPlayer(_player);

        _timer = DispatcherQueue.CreateTimer();
        _timer.Interval = TimeSpan.FromMilliseconds(50);
        _timer.Tick += (_, _) => UpdateTimeline();
        _timer.Start();
        Loaded += (_, _) => Focus(FocusState.Programmatic);
        Unloaded += (_, _) => Release();
        UpdatePlayButton();
    }

    public event EventHandler? CloseRequested;

    /// <summary>Stops playback and lets go of the file (so it can be renamed or deleted).</summary>
    public void Release()
    {
        if (_released)
        {
            return;
        }
        _released = true;
        _timer.Stop();
        Player.SetMediaPlayer(null);
        _player.Dispose();
    }

    private bool _released;

    private double Position => _player.PlaybackSession.Position.TotalSeconds;

    private void OnOpened()
    {
        _duration = _player.PlaybackSession.NaturalDuration.TotalSeconds;
        _start = 0;
        _end = _duration;
        UpdateTimeline();
    }

    private void UpdatePlayButton()
    {
        var playing = _player.PlaybackSession.PlaybackState == MediaPlaybackState.Playing;
        PlayIcon.Kind = playing ? "pause" : "play";
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(PlayButton, playing ? "Pause" : "Play");
    }

    private void UpdateTimeline()
    {
        var width = Timeline.ActualWidth;
        var height = Timeline.ActualHeight;
        if (width <= 0 || _duration <= 0)
        {
            TimeText.Text = "0:00 / 0:00";
            RangeText.Text = "";
            return;
        }
        double X(double seconds) => Math.Clamp(seconds / _duration, 0, 1) * width;
        var position = Position;
        // Playing past the kept range's end stops there, so you hear exactly what the copy will hold.
        if (_player.PlaybackSession.PlaybackState == MediaPlaybackState.Playing && _end < _duration - 0.05 && position >= _end)
        {
            _player.Pause();
            _player.PlaybackSession.Position = TimeSpan.FromSeconds(_end);
            position = _end;
        }
        Canvas.SetLeft(KeptRange, X(_start));
        Canvas.SetTop(KeptRange, (height - KeptRange.Height) / 2);
        KeptRange.Width = Math.Max(1, X(_end) - X(_start));
        Canvas.SetLeft(StartHandle, X(_start) - StartHandle.Width / 2);
        Canvas.SetTop(StartHandle, (height - StartHandle.Height) / 2);
        Canvas.SetLeft(EndHandle, X(_end) - EndHandle.Width / 2);
        Canvas.SetTop(EndHandle, (height - EndHandle.Height) / 2);
        Canvas.SetLeft(Playhead, X(position) - Playhead.Width / 2);
        Canvas.SetTop(Playhead, (height - Playhead.Height) / 2);
        TimeText.Text = $"{Clock(position)} / {Clock(_duration)}";
        var trimmed = _start > 0.05 || _end < _duration - 0.05;
        RangeText.Text = trimmed
            ? $"Keeps {Clock(_start)} – {Clock(_end)} ({Clock(_end - _start)})"
            : "Keeps the whole recording: drag the ends of the timeline to trim";
        SaveButton.IsEnabled = trimmed && !_saving;
    }

    private static string Clock(double seconds)
    {
        var t = TimeSpan.FromSeconds(Math.Max(0, seconds));
        return t.TotalHours >= 1 ? t.ToString(@"h\:mm\:ss") : $"{(int)t.TotalMinutes}:{t.Seconds:00}.{t.Milliseconds / 100}";
    }

    private double TimeAt(PointerRoutedEventArgs e) =>
        Math.Clamp(e.GetCurrentPoint(Timeline).Position.X / Math.Max(1, Timeline.ActualWidth), 0, 1) * _duration;

    private void OnTimelinePressed(object sender, PointerRoutedEventArgs e)
    {
        if (_duration <= 0)
        {
            return;
        }
        var t = TimeAt(e);
        var reach = 10 / Math.Max(1, Timeline.ActualWidth) * _duration; // 10 px
        _drag = Math.Abs(t - _start) <= reach ? Drag.Start : Math.Abs(t - _end) <= reach ? Drag.End : Drag.Seek;
        Apply(t);
        Timeline.CapturePointer(e.Pointer);
        e.Handled = true;
    }

    private void OnTimelineMoved(object sender, PointerRoutedEventArgs e)
    {
        if (_drag != Drag.None)
        {
            Apply(TimeAt(e));
        }
    }

    private void OnTimelineReleased(object sender, PointerRoutedEventArgs e)
    {
        _drag = Drag.None;
        Timeline.ReleasePointerCaptures();
    }

    private void Apply(double t)
    {
        const double MinLength = 0.5;
        switch (_drag)
        {
            case Drag.Start:
                _start = Math.Clamp(t, 0, _end - MinLength);
                Seek(_start);
                break;
            case Drag.End:
                _end = Math.Clamp(t, _start + MinLength, _duration);
                Seek(_end);
                break;
            default:
                Seek(t);
                break;
        }
        UpdateTimeline();
    }

    private void Seek(double t) => _player.PlaybackSession.Position = TimeSpan.FromSeconds(Math.Clamp(t, 0, _duration));

    private void OnTimelineSizeChanged(object sender, SizeChangedEventArgs e) => UpdateTimeline();

    private void OnPlayPause(object sender, RoutedEventArgs e) => TogglePlay();

    private void TogglePlay()
    {
        if (_player.PlaybackSession.PlaybackState == MediaPlaybackState.Playing)
        {
            _player.Pause();
            return;
        }
        if (Position < _start || Position >= _end - 0.05)
        {
            Seek(_start); // play the kept range
        }
        _player.Play();
    }

    private void OnSetStart(object sender, RoutedEventArgs e) => SetStart();
    private void OnSetEnd(object sender, RoutedEventArgs e) => SetEnd();

    private void SetStart()
    {
        if (_duration > 0)
        {
            _start = Math.Clamp(Position, 0, _end - 0.5);
            UpdateTimeline();
        }
    }

    private void SetEnd()
    {
        if (_duration > 0)
        {
            _end = Math.Clamp(Position, _start + 0.5, _duration);
            UpdateTimeline();
        }
    }

    private void OnKeyDown(object sender, KeyRoutedEventArgs e)
    {
        switch (e.Key)
        {
            case Windows.System.VirtualKey.Space:
                TogglePlay();
                break;
            case Windows.System.VirtualKey.I:
                SetStart();
                break;
            case Windows.System.VirtualKey.O:
                SetEnd();
                break;
            case Windows.System.VirtualKey.Left:
                Seek(Position - 1);
                break;
            case Windows.System.VirtualKey.Right:
                Seek(Position + 1);
                break;
            case Windows.System.VirtualKey.Escape:
                CloseRequested?.Invoke(this, EventArgs.Empty);
                break;
            default:
                return;
        }
        e.Handled = true;
    }

    private async void OnSaveTrim(object sender, RoutedEventArgs e)
    {
        if (_saving || _duration <= 0)
        {
            return;
        }
        _saving = true;
        SaveButton.IsEnabled = false;
        SaveButton.Content = "Saving…";
        try
        {
            // The engine answers at once; clip.trimmed / clip.failed follow (AppState shows them).
            await App.State.Engine.InvokeAsync("clip.trim", new JsonObject
            {
                ["path"] = _path,
                ["start"] = Math.Round(_start, 3),
                ["end"] = Math.Round(_end, 3),
            });
        }
        catch (Exception ex) when (ex is EngineException or IOException or TimeoutException or InvalidOperationException)
        {
            App.Window?.Notify(ex is EngineException ? ex.Message : "The engine isn't running, so the clip can't be trimmed right now.");
        }
        finally
        {
            _saving = false;
            SaveButton.Content = "Save trimmed copy";
            UpdateTimeline();
        }
    }

    private void OnOpenExternal(object sender, RoutedEventArgs e)
    {
        _player.Pause();
        UiActions.OpenFile(_path);
    }

    private void OnShowInFolder(object sender, RoutedEventArgs e)
    {
        if (File.Exists(_path))
        {
            Process.Start(new ProcessStartInfo("explorer.exe", $"/select,\"{_path}\"") { UseShellExecute = true });
        }
    }

    private void OnClose(object sender, RoutedEventArgs e) => CloseRequested?.Invoke(this, EventArgs.Empty);

    // Clicking the dimmed backdrop closes; clicks on the card don't reach it.
    private void OnBackdropPressed(object sender, PointerRoutedEventArgs e) => CloseRequested?.Invoke(this, EventArgs.Empty);
    private void OnCardPressed(object sender, PointerRoutedEventArgs e) => e.Handled = true;
}
