using System.ComponentModel;
using DKRecorder.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace DKRecorder.Views.Layouts;

/// <summary>Direction C: capture-first console with mode tiles, replay buffer strip and an inspector.</summary>
public sealed partial class ConsoleLayout : UserControl, ILayoutView
{
    public ConsoleLayout()
    {
        InitializeComponent();
        LayoutHelpers.BindCaptureModes(this, ModeScreen, ModeWindow, ModeRegion, ModeGame);
        foreach (var q in new[] { QSmall, QBalanced, QHigh, QMax })
        {
            q.IsChecked = Equals(q.Tag as string, UiSettings.Current.Quality);
            q.Checked += async (s, _) =>
            {
                UiSettings.Current.Quality = (string)((RadioButton)s).Tag;
                UiSettings.Save();
                await UiActions.ApplyEncoderSettingsAsync();
            };
        }
        FormatText.Text = UiSettings.Current.Codec == "hevc" ? "MP4 · HEVC" : "MP4 · H.264";
        Loaded += (_, _) => { State.PropertyChanged += OnStateChanged; UpdateDot(); UpdateRecording(); };
        Unloaded += (_, _) => State.PropertyChanged -= OnStateChanged;
    }

    public AppState State => App.State;

    public UIElement DragRegion => DragArea;

    private void OnStateChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (e.PropertyName == nameof(AppState.IsConnected))
        {
            UpdateDot();
        }
        else if (e.PropertyName == nameof(AppState.IsRecording))
        {
            UpdateRecording();
        }
    }

    private void UpdateRecording()
    {
        var rec = State.IsRecording;
        RecordLabel.Text = rec ? "Stop" : "Record";
        RecordIcon.Kind = rec ? "stop" : "dot";
        RecordTime.Foreground = LayoutManager.Brush(rec ? "DkLiveBrush" : "DkTextSecondaryBrush");
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(RecordButton, rec ? "Stop recording" : "Start recording");
    }

    private void UpdateDot() => EngineDot.Fill = LayoutManager.Brush(State.IsConnected ? "DkSuccessBrush" : "DkWarningBrush");

    private void OnSection(object sender, RoutedEventArgs e)
    {
        if (CaptureSection is null || sender is not RadioButton { Tag: string section })
        {
            return; // fires during InitializeComponent
        }
        var capture = section == "capture";
        CaptureSection.Visibility = capture ? Visibility.Visible : Visibility.Collapsed;
        LibrarySection.Visibility = capture ? Visibility.Collapsed : Visibility.Visible;
        SectionTitle.Text = capture ? "Capture" : "Library";
    }

    private void OnSourceToggle(object sender, RoutedEventArgs e) => LayoutHelpers.OnSourceToggle(sender);

    private async void OnReplayToggle(object sender, RoutedEventArgs e) => await UiActions.ToggleReplayBufferAsync();
    private async void OnRecord(object sender, RoutedEventArgs e) => await UiActions.ToggleRecordAsync();
    private async void OnSaveClip(object sender, RoutedEventArgs e) => await UiActions.SaveClipAsync();
    private async void OnGoLive(object sender, RoutedEventArgs e) => await UiActions.GoLiveAsync();
    private void OnSettings(object sender, RoutedEventArgs e) => UiActions.OpenSettings();
    private void OnSceneClick(object sender, RoutedEventArgs e)
    {
        if ((sender as FrameworkElement)?.Tag is SceneEntry scene)
        {
            State.Scene.SwitchTo(scene);
        }
    }

    private void OnAddScene(object sender, RoutedEventArgs e)
    {
        var scene = State.Scene.AddScene();
        App.Window?.Notify($"Added “{scene.Name}”. Add images and text to it in the Studio layout.");
    }
}
