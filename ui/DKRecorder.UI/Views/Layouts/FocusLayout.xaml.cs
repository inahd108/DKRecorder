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
            State.Scene.LayoutChanged += OnSceneLayoutChanged;
            OnSceneLayoutChanged();
        };
        Unloaded += (_, _) =>
        {
            State.PropertyChanged -= OnStateChanged;
            State.Recordings.CollectionChanged -= OnRecordingsChanged;
            State.Scene.LayoutChanged -= OnSceneLayoutChanged;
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

    /// <summary>The scene menu lists the real scenes each time it opens.</summary>
    private void OnSceneMenuOpening(object? sender, object e)
    {
        SceneMenu.Items.Clear();
        foreach (var scene in State.Scene.Scenes)
        {
            var item = new ToggleMenuFlyoutItem { Text = scene.Name, IsChecked = scene.IsActive, Tag = scene };
            item.Click += (_, _) => { State.Scene.SwitchTo(scene); UpdateCaptureSwitch(); };
            SceneMenu.Items.Add(item);
        }
        SceneMenu.Items.Add(new MenuFlyoutSeparator());
        var add = new MenuFlyoutItem { Text = "New scene" };
        add.Click += (_, _) =>
        {
            var scene = State.Scene.AddScene();
            UpdateCaptureSwitch();
            App.Window?.Notify($"Added “{scene.Name}”. Rename it and fine-tune layers in the Studio layout.");
        };
        SceneMenu.Items.Add(add);
    }

    private async void OnAddLayer(object sender, RoutedEventArgs e)
    {
        if (sender is FrameworkElement { Tag: string kind } && await UiActions.AddLayerAsync(kind) is { } layer)
        {
            App.Window?.Notify($"Added {layer.Name.ToLowerInvariant()} to “{State.Scene.Active?.Name}”. Move and style it in the Studio layout.");
        }
    }

    private SceneLayer? CaptureLayer => State.Scene.Layers.FirstOrDefault(l => l.IsCapture);

    private void OnCaptureVisibleClick(object sender, RoutedEventArgs e) =>
        CaptureLayer?.SetVisible(CaptureVisibleSwitch.IsChecked == true);

    private void UpdateCaptureSwitch() => CaptureVisibleSwitch.IsChecked = CaptureLayer?.Visible ?? true;

    private SceneLayer? CameraLayer => State.Scene.Layers.FirstOrDefault(l => l.IsCamera);

    /// <summary>Webcam on: show the scene's webcam layer, or add one (bottom-right). Off: hide it (camera off).</summary>
    private async void OnCameraToggle(object sender, RoutedEventArgs e)
    {
        var on = (sender as Microsoft.UI.Xaml.Controls.Primitives.ToggleButton)?.IsChecked == true;
        if (CameraLayer is { } layer)
        {
            layer.SetVisible(on);
        }
        else if (on)
        {
            await State.Scene.AddCameraAsync();
        }
        UpdateCameraSwitch();
    }

    private void UpdateCameraSwitch()
    {
        var layer = CameraLayer;
        var on = layer?.Visible == true;
        CameraDockToggle.IsChecked = on;
        CameraLayerSwitch.IsChecked = on;
        CameraStatus.Text = layer is null ? "Not added" : layer.HasError ? layer.LoadError : on ? layer.Name : "Hidden";
    }

    private void OnSceneLayoutChanged()
    {
        UpdateCaptureSwitch();
        UpdateCameraSwitch();
    }

    private void OnViewLibrary(object sender, RoutedEventArgs e) => LibraryTab.IsChecked = true;
    private void OnSourceToggle(object sender, RoutedEventArgs e) => LayoutHelpers.OnSourceToggle(sender);

    private async void OnRecord(object sender, RoutedEventArgs e) => await UiActions.ToggleRecordAsync();
    private async void OnSaveClip(object sender, RoutedEventArgs e) => await UiActions.SaveClipAsync();
    private async void OnGoLive(object sender, RoutedEventArgs e) => await UiActions.GoLiveAsync();
    private void OnSettings(object sender, RoutedEventArgs e) => UiActions.OpenSettings();
}
