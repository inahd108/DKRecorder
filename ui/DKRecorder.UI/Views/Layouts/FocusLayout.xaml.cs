using System.Collections.Specialized;
using System.ComponentModel;
using DKRecorder.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace DKRecorder.Views.Layouts;

/// <summary>Direction B: minimal stage with a floating capture dock, layers and recent recordings.</summary>
public sealed partial class FocusLayout : UserControl, ILayoutView
{
    public FocusLayout()
    {
        InitializeComponent();
        LayoutHelpers.BindCaptureModes(this, ModeScreen, ModeWindow, ModeRegion, ModeGame);
        Loaded += (_, _) =>
        {
            State.PropertyChanged += OnStateChanged;
            State.Recordings.CollectionChanged += OnRecordingsChanged;
            UpdateDot();
            UpdateRecentEmpty();
            UpdateRecording();
        };
        Unloaded += (_, _) =>
        {
            State.PropertyChanged -= OnStateChanged;
            State.Recordings.CollectionChanged -= OnRecordingsChanged;
        };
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
        RecordDot.Visibility = rec ? Visibility.Collapsed : Visibility.Visible;
        RecordStop.Visibility = rec ? Visibility.Visible : Visibility.Collapsed;
        RecordTime.Foreground = LayoutManager.Brush(rec ? "DkLiveBrush" : "DkTextSecondaryBrush");
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(RecordButton, rec ? "Stop recording" : "Start recording");
    }

    private void OnRecordingsChanged(object? sender, NotifyCollectionChangedEventArgs e) => UpdateRecentEmpty();

    private void UpdateDot() => EngineDot.Fill = LayoutManager.Brush(State.IsConnected ? "DkSuccessBrush" : "DkWarningBrush");

    private void UpdateRecentEmpty() =>
        RecentEmpty.Visibility = State.Recordings.Count == 0 ? Visibility.Visible : Visibility.Collapsed;

    private void OnSection(object sender, RoutedEventArgs e)
    {
        if (CaptureSection is null || sender is not RadioButton { Tag: string section })
        {
            return; // fires during InitializeComponent, before the sections exist
        }
        CaptureSection.Visibility = section == "capture" ? Visibility.Visible : Visibility.Collapsed;
        StreamSection.Visibility = section == "stream" ? Visibility.Visible : Visibility.Collapsed;
        LibrarySection.Visibility = section == "library" ? Visibility.Visible : Visibility.Collapsed;
    }

    private void OnScene(object sender, RoutedEventArgs e)
    {
        if (sender is MenuFlyoutItem item)
        {
            SceneName.Text = item.Text;
        }
    }

    private void OnViewLibrary(object sender, RoutedEventArgs e) => LibraryTab.IsChecked = true;
    private void OnSourceToggle(object sender, RoutedEventArgs e) => LayoutHelpers.OnSourceToggle(sender);

    private async void OnRecord(object sender, RoutedEventArgs e) => await UiActions.ToggleRecordAsync();
    private async void OnSaveClip(object sender, RoutedEventArgs e) => await UiActions.SaveClipAsync();
    private async void OnGoLive(object sender, RoutedEventArgs e) => await UiActions.GoLiveAsync();
    private void OnSettings(object sender, RoutedEventArgs e) => UiActions.OpenSettings();
    private void OnNotYet(object sender, RoutedEventArgs e) => App.Window?.Notify("Adding layers arrives with the studio milestone.");
}
