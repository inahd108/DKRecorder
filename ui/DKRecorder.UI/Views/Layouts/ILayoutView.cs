using System.ComponentModel;
using DKRecorder.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;

namespace DKRecorder.Views.Layouts;

/// <summary>A workspace layout hosted by MainWindow.</summary>
public interface ILayoutView
{
    /// <summary>Empty strip of the layout's title area that drags the window. Controls outside it stay clickable.</summary>
    UIElement DragRegion { get; }
}

internal static class LayoutHelpers
{
    /// <summary>
    /// Keeps a layout's capture-mode radios in sync with AppState.CaptureMode, and routes user clicks
    /// through UiActions (which may ask for a window, or spring back if the switch is cancelled).
    /// </summary>
    public static void BindCaptureModes(FrameworkElement owner, params RadioButton[] buttons)
    {
        var syncing = false;
        void Sync()
        {
            syncing = true;
            foreach (var b in buttons)
            {
                b.IsChecked = Equals(b.Tag as string, App.State.CaptureMode);
            }
            syncing = false;
        }

        foreach (var b in buttons)
        {
            // Checked (not Click), so keyboard arrows and screen readers switch modes too.
            b.Checked += async (s, _) =>
            {
                if (!syncing && ((RadioButton)s).Tag is string mode && mode != App.State.CaptureMode)
                {
                    await UiActions.RequestCaptureModeAsync(mode);
                }
            };
            // Clicking Window again while already in Window mode picks a different window.
            b.Click += async (s, _) =>
            {
                if (!syncing && ((RadioButton)s).Tag is "Window" && App.State.CaptureMode == "Window")
                {
                    await UiActions.RequestCaptureModeAsync("Window");
                }
            };
        }

        void OnState(object? sender, PropertyChangedEventArgs e)
        {
            if (e.PropertyName == nameof(AppState.CaptureMode))
            {
                Sync();
            }
        }
        owner.Loaded += (_, _) =>
        {
            App.State.PropertyChanged += OnState;
            Sync();
        };
        owner.Unloaded += (_, _) => App.State.PropertyChanged -= OnState;
        Sync();
    }

    // Audio controls carry their source id ("desktop", "app", "mic") in Tag. Displays bind one way to the
    // AudioSource; these handlers turn user input into mixer actions.

    public static void OnVolumeChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (sender is Slider { Tag: string id } && App.State.Audio.Find(id) is { } source)
        {
            source.SetVolume(e.NewValue);
        }
    }

    public static void OnMuteClick(object sender)
    {
        if (sender is ToggleButton { Tag: string id } toggle && App.State.Audio.Find(id) is { } source)
        {
            source.SetMuted(toggle.IsChecked == true);
        }
    }

    public static void OnSourceToggle(object sender)
    {
        if (sender is ToggleButton { Tag: string id } toggle && App.State.Audio.Find(id) is { } source)
        {
            source.SetEnabled(toggle.IsChecked == true);
        }
    }
}
