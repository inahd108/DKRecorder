using System.ComponentModel;
using DKRecorder.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace DKRecorder.Views.Layouts;

/// <summary>Direction A: broadcast-grade, dense workspace with menus, inspector, mixer and status bar.</summary>
public sealed partial class StudioLayout : UserControl, ILayoutView
{
    public StudioLayout()
    {
        InitializeComponent();
        LayoutHelpers.BindCaptureModes(this, ModeScreen, ModeWindow, ModeRegion, ModeGame);
        Loaded += (_, _) => { State.PropertyChanged += OnStateChanged; UpdateDots(); UpdateRecording(); };
        Unloaded += (_, _) => State.PropertyChanged -= OnStateChanged;
    }

    public AppState State => App.State;

    public UIElement DragRegion => DragArea;

    private void OnStateChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (e.PropertyName == nameof(AppState.IsConnected))
        {
            UpdateDots();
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
        RecStateLabel.Text = rec ? "REC" : "READY";
        RecStateLabel.Foreground = LayoutManager.Brush(rec ? "DkLiveBrush" : "DkTextSecondaryBrush");
        RecDot.Fill = LayoutManager.Brush(rec ? "DkLiveBrush" : "DkTextMutedBrush");
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(RecordButton, rec ? "Stop recording" : "Start recording");
    }

    private void UpdateDots()
    {
        var brush = LayoutManager.Brush(State.IsConnected ? "DkSuccessBrush" : "DkWarningBrush");
        EngineDot.Fill = brush;
        StatusDot.Fill = brush;
    }

    private void OnVolumeChanged(object sender, Microsoft.UI.Xaml.Controls.Primitives.RangeBaseValueChangedEventArgs e) =>
        LayoutHelpers.OnVolumeChanged(sender, e);
    private void OnMuteClick(object sender, RoutedEventArgs e) => LayoutHelpers.OnMuteClick(sender);

    private async void OnRecord(object sender, RoutedEventArgs e) => await UiActions.ToggleRecordAsync();
    private async void OnSaveClip(object sender, RoutedEventArgs e) => await UiActions.SaveClipAsync();
    private async void OnGoLive(object sender, RoutedEventArgs e) => await UiActions.GoLiveAsync();
    private void OnOpenFolder(object sender, RoutedEventArgs e) => UiActions.OpenRecordingsFolder();
    private void OnSettings(object sender, RoutedEventArgs e) => UiActions.OpenSettings();
    private void OnExit(object sender, RoutedEventArgs e) => UiActions.Exit();
    private void OnLayoutStudio(object sender, RoutedEventArgs e) => UiActions.SwitchLayout(UiLayout.Studio);
    private void OnLayoutFocus(object sender, RoutedEventArgs e) => UiActions.SwitchLayout(UiLayout.Focus);
    private void OnLayoutConsole(object sender, RoutedEventArgs e) => UiActions.SwitchLayout(UiLayout.Console);
    private void OnNextLayout(object sender, RoutedEventArgs e) => UiActions.SwitchLayout(LayoutManager.Next(LayoutManager.Current));
    private void OnNotYet(object sender, RoutedEventArgs e) => App.Window?.Notify("Editing scenes and sources arrives with the studio milestone.");
}
