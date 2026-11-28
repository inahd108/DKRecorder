using System.Collections.Specialized;
using System.ComponentModel;
using DKRecorder.Controls;
using DKRecorder.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Shapes;

namespace DKRecorder.Views.Layouts;

/// <summary>Direction A: broadcast-grade, dense workspace with menus, inspector, mixer and status bar.</summary>
public sealed partial class StudioLayout : UserControl, ILayoutView
{
    private static readonly string[] Anchors =
        ["top-left", "top", "top-right", "left", "center", "right", "bottom-left", "bottom", "bottom-right"];
    private static readonly string[] TextColors =
        ["#FFFFFFFF", "#FF101418", "#FFFFD23F", "#FFFF5A5F", "#FF3DDC97", "#FF4D9DE0", "#FFB388FF"];
    private static readonly string[] FillColors =
        ["#CC101418", "#FF101418", "#CCFFFFFF", "#E6FF5A5F", "#E64D9DE0", "#E63DDC97", "#E6FFD23F"];

    private bool _loading;
    private SceneLayer? _watched;

    public StudioLayout()
    {
        // XAML assigns slider ranges while it loads, which fires ValueChanged before the other controls
        // exist (and would write those values into the selected layer). Ignore edits until built.
        _loading = true;
        InitializeComponent();
        LayoutHelpers.BindCaptureModes(this, ModeScreen, ModeWindow, ModeRegion, ModeGame);
        BuildAnchorGrid();
        BuildSwatches(TextColorSwatches, TextColors, c => State.Scene.Selected?.SetColor(c));
        BuildSwatches(FillSwatches, FillColors, c => State.Scene.Selected?.SetFill(c));
        CursorSwitch.IsChecked = UiSettings.Current.ShowCursor;
        _loading = false;
        Loaded += (_, _) =>
        {
            State.PropertyChanged += OnStateChanged;
            State.Scene.PropertyChanged += OnSceneChanged;
            State.Scene.Layers.CollectionChanged += OnLayersChanged;
            State.Scene.LayoutChanged += UpdateOverlay;
            UpdateDots();
            UpdateRecording();
            RefreshInspector();
        };
        Unloaded += (_, _) =>
        {
            State.PropertyChanged -= OnStateChanged;
            State.Scene.PropertyChanged -= OnSceneChanged;
            State.Scene.Layers.CollectionChanged -= OnLayersChanged;
            State.Scene.LayoutChanged -= UpdateOverlay;
            Watch(null);
        };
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
        AutomationProperties.SetName(RecordButton, rec ? "Stop recording" : "Start recording");
    }

    private void UpdateDots()
    {
        var brush = LayoutManager.Brush(State.IsConnected ? "DkSuccessBrush" : "DkWarningBrush");
        EngineDot.Fill = brush;
        StatusDot.Fill = brush;
    }

    private void OnVolumeChanged(object sender, RangeBaseValueChangedEventArgs e) => LayoutHelpers.OnVolumeChanged(sender, e);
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

    // ===== Scenes =====

    private void OnAddScene(object sender, RoutedEventArgs e)
    {
        var scene = State.Scene.AddScene();
        DispatcherQueue.TryEnqueue(() => BeginRename(scene)); // name it right away
    }

    private void OnSceneClick(object sender, RoutedEventArgs e)
    {
        if (Tagged<SceneEntry>(sender) is { } scene)
        {
            State.Scene.SwitchTo(scene);
        }
    }

    private void OnSceneDoubleTapped(object sender, DoubleTappedRoutedEventArgs e)
    {
        if (Tagged<SceneEntry>(sender) is { } scene)
        {
            BeginRename(scene);
        }
    }

    private void OnRenameScene(object sender, RoutedEventArgs e)
    {
        if (Tagged<SceneEntry>(sender) is { } scene)
        {
            BeginRename(scene);
        }
    }

    private void OnDuplicateScene(object sender, RoutedEventArgs e)
    {
        if (Tagged<SceneEntry>(sender) is { } scene)
        {
            State.Scene.DuplicateScene(scene);
        }
    }

    private void OnDeleteScene(object sender, RoutedEventArgs e)
    {
        if (Tagged<SceneEntry>(sender) is not { } scene)
        {
            return;
        }
        if (!State.Scene.CanDeleteScene)
        {
            App.Window?.Notify("This is the only scene. Add another one first.");
            return;
        }
        var layers = scene.Model.Layers.Count(l => l.Kind != "capture");
        var message = new TextBlock
        {
            Text = layers == 0 ? $"Delete “{scene.Name}”?" : $"Delete “{scene.Name}” and its {(layers == 1 ? "layer" : $"{layers} layers")}?",
            TextWrapping = TextWrapping.Wrap,
            MaxWidth = 220,
        };
        var delete = new Button { Content = "Delete scene", Style = Res<Style>("DkButtonStyle"), MinHeight = 30, HorizontalAlignment = HorizontalAlignment.Right };
        var flyout = MakeFlyout(new StackPanel { Spacing = 10, Children = { message, delete } });
        delete.Click += (_, _) =>
        {
            flyout.Hide();
            State.Scene.DeleteScene(scene);
        };
        flyout.ShowAt(SceneRow(scene));
    }

    private void BeginRename(SceneEntry scene)
    {
        var box = new TextBox { Text = scene.Name, Width = 200, Style = Res<Style>("DkTextBoxStyle"), MaxLength = 40 };
        AutomationProperties.SetName(box, "Scene name");
        var flyout = MakeFlyout(box);
        var cancelled = false;
        box.KeyDown += (_, e) =>
        {
            if (e.Key == Windows.System.VirtualKey.Enter)
            {
                flyout.Hide();
                e.Handled = true;
            }
            else if (e.Key == Windows.System.VirtualKey.Escape)
            {
                cancelled = true;
            }
        };
        flyout.Opened += (_, _) => { box.Focus(FocusState.Programmatic); box.SelectAll(); };
        flyout.Closed += (_, _) =>
        {
            if (!cancelled)
            {
                State.Scene.RenameScene(scene, box.Text);
            }
        };
        flyout.ShowAt(SceneRow(scene));
    }

    private FrameworkElement SceneRow(SceneEntry scene) =>
        ScenesRepeater.TryGetElement(State.Scene.Scenes.IndexOf(scene)) as FrameworkElement ?? ScenesRepeater;

    // ===== Sources =====

    private async void OnAddImage(object sender, RoutedEventArgs e) => await UiActions.AddLayerAsync("image");

    private async void OnAddText(object sender, RoutedEventArgs e)
    {
        await UiActions.AddLayerAsync("text");
        DispatcherQueue.TryEnqueue(() => { LayerTextBox.Focus(FocusState.Programmatic); LayerTextBox.SelectAll(); });
    }

    private async void OnAddColor(object sender, RoutedEventArgs e) => await UiActions.AddLayerAsync("color");
    private async void OnAddCamera(object sender, RoutedEventArgs e) => await UiActions.AddLayerAsync("camera");

    private void OnMirrorClick(object sender, RoutedEventArgs e) => Edit(l => l.SetMirror(MirrorSwitch.IsChecked == true));

    private async void OnCursorClick(object sender, RoutedEventArgs e) => await UiActions.SetShowCursorAsync(CursorSwitch.IsChecked == true);

    /// <summary>One radio row per connected camera; picking one switches the layer to it.</summary>
    private void FillCameraList(SceneLayer layer)
    {
        CameraList.Children.Clear();
        var cameras = State.Scene.Cameras.ToList();
        if (cameras.Count == 0)
        {
            CameraList.Children.Add(new TextBlock
            {
                Text = "No camera connected.",
                Foreground = LayoutManager.Brush("DkTextSecondaryBrush"),
                FontSize = 12,
            });
            return;
        }
        var current = layer.Model.Device.Length > 0 ? layer.Model.Device : cameras[0].Id;
        foreach (var camera in cameras)
        {
            var radio = new RadioButton
            {
                Content = camera.Name,
                GroupName = "InspectorCamera",
                Style = Res<Style>("DkRadioStyle"),
                IsChecked = string.Equals(camera.Id, current, StringComparison.OrdinalIgnoreCase),
                Tag = camera.Id,
            };
            radio.Checked += (_, _) => Edit(l => l.SetDevice(camera.Id));
            CameraList.Children.Add(radio);
        }
    }

    private void OnLayerClick(object sender, RoutedEventArgs e) => State.Scene.Select(Tagged<SceneLayer>(sender));

    private void OnLayerEye(object sender, RoutedEventArgs e)
    {
        if (Tagged<SceneLayer>(sender) is { } layer)
        {
            layer.SetVisible(!layer.Visible);
        }
    }

    // ===== Inspector =====

    private void OnSceneChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (e.PropertyName == nameof(SceneEditor.Selected))
        {
            RefreshInspector();
            UpdateOverlay();
        }
    }

    // ===== Preview overlay: select, move and resize layers on the program monitor =====

    private const double CanvasW = 1920;
    private const double CanvasH = 1080;
    private enum DragKind { None, Move, Resize }
    private DragKind _drag;
    private SceneLayer? _dragLayer;
    private Windows.Foundation.Point _dragStart;
    private (double Left, double Top, double Width, double Height) _startRect;
    private int _corner; // 0 top-left, 1 top-right, 2 bottom-left, 3 bottom-right
    private double _startFontSize;
    private Microsoft.UI.Input.InputCursor? _moveCursor, _nwseCursor, _neswCursor;

    /// <summary>Canvas pixels per screen pixel on the preview.</summary>
    private double CanvasPerPixel => SceneOverlay.ActualWidth > 0 ? CanvasW / SceneOverlay.ActualWidth : 1;

    private Windows.Foundation.Point ToCanvas(PointerRoutedEventArgs e)
    {
        var p = e.GetCurrentPoint(SceneOverlay).Position;
        return new(p.X * CanvasW / Math.Max(1, SceneOverlay.ActualWidth), p.Y * CanvasH / Math.Max(1, SceneOverlay.ActualHeight));
    }

    private void OnOverlaySizeChanged(object sender, SizeChangedEventArgs e) => UpdateOverlay();

    private void UpdateOverlay()
    {
        var layer = State.Scene.Selected;
        var bounds = layer is { Visible: true } && !(layer.IsCapture && layer.Model.Fit) ? layer.Bounds() : null;
        var handles = bounds is not null && layer!.CanDrag;
        SelectionBox.Visibility = Show(bounds is not null);
        foreach (var handle in new[] { HandleTL, HandleTR, HandleBL, HandleBR })
        {
            handle.Visibility = Show(handles);
        }
        if (bounds is not { } b || SceneOverlay.ActualWidth <= 0)
        {
            return;
        }
        var sx = SceneOverlay.ActualWidth / CanvasW;
        var sy = SceneOverlay.ActualHeight / CanvasH;
        Frame(SelectionBox, b.Left * sx, b.Top * sy, b.Width * sx, b.Height * sy);
        var right = (b.Left + b.Width) * sx;
        var bottom = (b.Top + b.Height) * sy;
        Dot(HandleTL, b.Left * sx, b.Top * sy);
        Dot(HandleTR, right, b.Top * sy);
        Dot(HandleBL, b.Left * sx, bottom);
        Dot(HandleBR, right, bottom);
    }

    private static void Frame(FrameworkElement box, double x, double y, double w, double h)
    {
        Canvas.SetLeft(box, x);
        Canvas.SetTop(box, y);
        box.Width = Math.Max(1, w);
        box.Height = Math.Max(1, h);
    }

    private static void Dot(FrameworkElement handle, double x, double y)
    {
        Canvas.SetLeft(handle, x - handle.Width / 2);
        Canvas.SetTop(handle, y - handle.Height / 2);
    }

    /// <summary>The top-most visible, draggable layer under a canvas point.</summary>
    private SceneLayer? HitTest(Windows.Foundation.Point c)
    {
        foreach (var layer in State.Scene.Layers) // top first
        {
            if (layer is { Visible: true, CanDrag: true } && layer.Bounds() is { } b &&
                c.X >= b.Left && c.X <= b.Left + b.Width && c.Y >= b.Top && c.Y <= b.Top + b.Height)
            {
                return layer;
            }
        }
        return null;
    }

    /// <summary>Which resize handle of the selected layer is under the point, or -1.</summary>
    private int CornerAt(Windows.Foundation.Point c, SceneLayer layer)
    {
        if (layer.Bounds() is not { } b)
        {
            return -1;
        }
        var reach = 9 * CanvasPerPixel;
        var corners = new[] { (b.Left, b.Top), (b.Left + b.Width, b.Top), (b.Left, b.Top + b.Height), (b.Left + b.Width, b.Top + b.Height) };
        for (var i = 0; i < corners.Length; i++)
        {
            if (Math.Abs(c.X - corners[i].Item1) <= reach && Math.Abs(c.Y - corners[i].Item2) <= reach)
            {
                return i;
            }
        }
        return -1;
    }

    private void OnOverlayPressed(object sender, PointerRoutedEventArgs e)
    {
        var c = ToCanvas(e);
        var selected = State.Scene.Selected;
        if (selected is { Visible: true, CanDrag: true } && CornerAt(c, selected) is var corner and >= 0)
        {
            _drag = DragKind.Resize;
            _corner = corner;
            _dragLayer = selected;
        }
        else if (HitTest(c) is { } layer)
        {
            State.Scene.Select(layer);
            _drag = DragKind.Move;
            _dragLayer = layer;
        }
        else
        {
            return;
        }
        if (_dragLayer.Bounds() is not { } start)
        {
            _drag = DragKind.None;
            return;
        }
        _dragStart = c;
        _startRect = start;
        _startFontSize = _dragLayer.Model.FontSize;
        HoverBox.Visibility = Visibility.Collapsed;
        SceneOverlay.CapturePointer(e.Pointer);
        e.Handled = true;
    }

    private void OnOverlayMoved(object sender, PointerRoutedEventArgs e)
    {
        var c = ToCanvas(e);
        if (_drag == DragKind.None || _dragLayer is null)
        {
            UpdateHover(c);
            return;
        }
        var (l, t, w, h) = _startRect;
        var dx = c.X - _dragStart.X;
        var dy = c.Y - _dragStart.Y;
        if (_drag == DragKind.Move)
        {
            var (nl, nt) = Snap(l + dx, t + dy, w, h);
            _dragLayer.Place(nl, nt, w, h);
        }
        else
        {
            var leftSide = _corner is 0 or 2;
            var topSide = _corner is 0 or 1;
            var fixedX = leftSide ? l + w : l; // the opposite corner stays put
            var fixedY = topSide ? t + h : t;
            var nw = Math.Max(16, leftSide ? fixedX - (l + dx) : l + w + dx - fixedX);
            var nh = Math.Max(16, topSide ? fixedY - (t + dy) : t + h + dy - fixedY);
            if (!_dragLayer.IsColor)
            {
                var s = Math.Max(nw / w, nh / h); // keep the aspect ratio, follow the bigger pull
                (nw, nh) = (w * s, h * s);
            }
            var fontScale = _dragLayer.IsText ? _startFontSize * (nh / h) / Math.Max(1, _dragLayer.Model.FontSize) : 1;
            _dragLayer.Place(leftSide ? fixedX - nw : fixedX, topSide ? fixedY - nh : fixedY, nw, nh, fontScale);
        }
        UpdateOverlay();
    }

    private void OnOverlayReleased(object sender, PointerRoutedEventArgs e)
    {
        if (_drag == DragKind.None)
        {
            return;
        }
        _drag = DragKind.None;
        _dragLayer = null;
        SceneOverlay.ReleasePointerCaptures();
        RefreshInspector(); // the sliders follow the drop
    }

    private void OnOverlayExited(object sender, PointerRoutedEventArgs e)
    {
        if (_drag == DragKind.None)
        {
            HoverBox.Visibility = Visibility.Collapsed;
            ProtectedCursor = null;
        }
    }

    private void UpdateHover(Windows.Foundation.Point c)
    {
        var selected = State.Scene.Selected;
        var corner = selected is { Visible: true, CanDrag: true } ? CornerAt(c, selected) : -1;
        var hit = corner < 0 ? HitTest(c) : null;
        if (corner >= 0)
        {
            ProtectedCursor = corner is 0 or 3
                ? _nwseCursor ??= Microsoft.UI.Input.InputSystemCursor.Create(Microsoft.UI.Input.InputSystemCursorShape.SizeNorthwestSoutheast)
                : _neswCursor ??= Microsoft.UI.Input.InputSystemCursor.Create(Microsoft.UI.Input.InputSystemCursorShape.SizeNortheastSouthwest);
        }
        else if (hit is not null)
        {
            ProtectedCursor = _moveCursor ??= Microsoft.UI.Input.InputSystemCursor.Create(Microsoft.UI.Input.InputSystemCursorShape.SizeAll);
        }
        else
        {
            ProtectedCursor = null;
        }
        if (hit is not null && hit != selected && hit.Bounds() is { } b && SceneOverlay.ActualWidth > 0)
        {
            var sx = SceneOverlay.ActualWidth / CanvasW;
            var sy = SceneOverlay.ActualHeight / CanvasH;
            Frame(HoverBox, b.Left * sx, b.Top * sy, b.Width * sx, b.Height * sy);
            HoverBox.Visibility = Visibility.Visible;
        }
        else
        {
            HoverBox.Visibility = Visibility.Collapsed;
        }
    }

    /// <summary>Edges and centre lines pull a dragged layer in when it comes within a few screen pixels.</summary>
    private (double Left, double Top) Snap(double l, double t, double w, double h)
    {
        var reach = 8 * CanvasPerPixel;
        static double Axis(double start, double size, double canvas, double reach) =>
            Math.Abs(start) < reach ? 0
            : Math.Abs(start + size - canvas) < reach ? canvas - size
            : Math.Abs(start + size / 2 - canvas / 2) < reach ? (canvas - size) / 2
            : start;
        return (Axis(l, w, CanvasW, reach), Axis(t, h, CanvasH, reach));
    }

    private void OnLayersChanged(object? sender, NotifyCollectionChangedEventArgs e)
    {
        if (State.Scene.Selected is { } layer)
        {
            MoveUpButton.IsEnabled = State.Scene.CanMoveUp(layer);
            MoveDownButton.IsEnabled = State.Scene.CanMoveDown(layer);
        }
    }

    private void Watch(SceneLayer? layer)
    {
        if (_watched is not null)
        {
            _watched.PropertyChanged -= OnWatchedChanged;
        }
        _watched = layer;
        if (layer is not null)
        {
            layer.PropertyChanged += OnWatchedChanged;
        }
    }

    private void OnWatchedChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (e.PropertyName == nameof(SceneLayer.Name) && sender is SceneLayer layer)
        {
            InspectorTitle.Text = layer.Name;
        }
    }

    private void RefreshInspector()
    {
        var layer = State.Scene.Selected;
        Watch(layer);
        _loading = true;
        try
        {
            LayerInspector.Visibility = Show(layer is not null);
            CaptureInspector.Visibility = Show(layer is null || layer.IsCapture);
            InspectorTitle.Text = layer?.Name ?? "";
            if (layer is null)
            {
                return;
            }
            var m = layer.Model;
            TextSection.Visibility = Show(layer.IsText);
            ImageSection.Visibility = Show(layer.IsImage);
            FillSection.Visibility = Show(layer.IsColor);
            CameraSection.Visibility = Show(layer.IsCamera);
            if (layer.IsCamera)
            {
                FillCameraList(layer);
                MirrorSwitch.IsChecked = m.Mirror;
            }
            if (layer.IsText)
            {
                if (LayerTextBox.Text != m.Text)
                {
                    LayerTextBox.Text = m.Text;
                }
                FontSizeSlider.Value = m.FontSize;
                BoldSwitch.IsChecked = m.Bold;
            }
            ImagePathText.Text = m.Path;
            ToolTipService.SetToolTip(ImagePathText, m.Path);

            FitRow.Visibility = Show(layer.CanFit);
            var fit = m.Fit && layer.CanFit;
            FitSwitch.IsChecked = fit;
            PlacementRow.Opacity = MarginRow.Opacity = SizeSection.Opacity = fit ? 0.4 : 1;
            MarginRow.IsHitTestVisible = SizeSection.IsHitTestVisible = !fit;
            foreach (var child in AnchorGrid.Children.OfType<ToggleButton>())
            {
                var on = !fit && (string)child.Tag == m.Anchor;
                child.IsChecked = on;
                child.IsEnabled = !fit;
                if (child.Content is Rectangle mark)
                {
                    mark.Fill = LayoutManager.Brush(on ? "DkAccentBrush" : "DkTextMutedBrush");
                }
            }
            AnchorText.Text = fit ? "Full canvas" : SceneLayer.AnchorLabel(m.Anchor);
            OffsetXSlider.Value = m.X;
            OffsetYSlider.Value = m.Y;
            SizeSection.Visibility = Show(!layer.IsText);
            HeightRow.Visibility = Show(layer.IsColor);
            WidthSlider.Value = m.Width;
            HeightSlider.Value = m.Height;
            OpacitySlider.Value = Math.Round(m.Opacity * 100);
            MoveUpButton.IsEnabled = State.Scene.CanMoveUp(layer);
            MoveDownButton.IsEnabled = State.Scene.CanMoveDown(layer);
            DeleteLayerButton.Visibility = Show(!layer.IsCapture);
            MarkSwatch(TextColorSwatches, m.Color);
            MarkSwatch(FillSwatches, m.Fill);
            UpdateValueTexts();
        }
        finally
        {
            _loading = false;
        }
    }

    private void UpdateValueTexts()
    {
        if (State.Scene.Selected is not { } layer)
        {
            return;
        }
        var m = layer.Model;
        FontSizeText.Text = $"{m.FontSize:0} px";
        OffsetXText.Text = $"{m.X:0}";
        OffsetYText.Text = $"{m.Y:0}";
        WidthText.Text = m.Width > 0 ? $"{m.Width:0}" : layer.IsColor ? "Full" : "Orig.";
        HeightText.Text = m.Height > 0 ? $"{m.Height:0}" : "Full";
        OpacityText.Text = $"{m.Opacity * 100:0}%";
    }

    private void OnLayerTextChanged(object sender, TextChangedEventArgs e)
    {
        if (!_loading)
        {
            State.Scene.Selected?.SetText(LayerTextBox.Text);
        }
    }

    private void OnFontSizeChanged(object sender, RangeBaseValueChangedEventArgs e) => Edit(l => l.SetFontSize(e.NewValue));
    private void OnOffsetXChanged(object sender, RangeBaseValueChangedEventArgs e) => Edit(l => l.SetOffsetX(e.NewValue));
    private void OnOffsetYChanged(object sender, RangeBaseValueChangedEventArgs e) => Edit(l => l.SetOffsetY(e.NewValue));
    private void OnWidthChanged(object sender, RangeBaseValueChangedEventArgs e) => Edit(l => l.SetWidth(e.NewValue));
    private void OnHeightChanged(object sender, RangeBaseValueChangedEventArgs e) => Edit(l => l.SetHeight(e.NewValue));
    private void OnOpacityChanged(object sender, RangeBaseValueChangedEventArgs e) => Edit(l => l.SetOpacity(e.NewValue / 100.0));
    private void OnBoldClick(object sender, RoutedEventArgs e) => Edit(l => l.SetBold(BoldSwitch.IsChecked == true));

    private void OnFitClick(object sender, RoutedEventArgs e)
    {
        Edit(l => l.SetFit(FitSwitch.IsChecked == true));
        RefreshInspector();
    }

    private void OnAnchorClick(object sender, RoutedEventArgs e)
    {
        if (sender is ToggleButton { Tag: string anchor })
        {
            Edit(l => l.SetAnchor(anchor));
            RefreshInspector();
        }
    }

    private async void OnReplaceImage(object sender, RoutedEventArgs e)
    {
        if (State.Scene.Selected is { IsImage: true } layer && await UiActions.PickImageAsync() is { } path)
        {
            layer.SetPath(path);
            RefreshInspector();
        }
    }

    private void OnMoveUp(object sender, RoutedEventArgs e)
    {
        if (State.Scene.Selected is { } layer)
        {
            State.Scene.MoveUp(layer);
        }
    }

    private void OnMoveDown(object sender, RoutedEventArgs e)
    {
        if (State.Scene.Selected is { } layer)
        {
            State.Scene.MoveDown(layer);
        }
    }

    private void OnDeleteLayer(object sender, RoutedEventArgs e)
    {
        if (State.Scene.Selected is { IsCapture: false } layer)
        {
            State.Scene.Remove(layer);
        }
    }

    private void Edit(Action<SceneLayer> change)
    {
        if (_loading || State.Scene.Selected is not { } layer)
        {
            return;
        }
        change(layer);
        UpdateValueTexts();
    }

    private void BuildAnchorGrid()
    {
        for (var i = 0; i < 3; i++)
        {
            AnchorGrid.RowDefinitions.Add(new RowDefinition());
            AnchorGrid.ColumnDefinitions.Add(new ColumnDefinition());
        }
        for (var i = 0; i < Anchors.Length; i++)
        {
            var anchor = Anchors[i];
            var (ax, ay) = SceneLayer.AnchorAxes(anchor);
            var mark = new Rectangle
            {
                Width = 12,
                Height = 6,
                RadiusX = 1.5,
                RadiusY = 1.5,
                Fill = LayoutManager.Brush("DkTextMutedBrush"),
                Margin = new Thickness(4, 3, 4, 3),
                HorizontalAlignment = ax == 0 ? HorizontalAlignment.Left : ax == 1 ? HorizontalAlignment.Right : HorizontalAlignment.Center,
                VerticalAlignment = ay == 0 ? VerticalAlignment.Top : ay == 1 ? VerticalAlignment.Bottom : VerticalAlignment.Center,
            };
            var button = new ToggleButton
            {
                Content = mark,
                Tag = anchor,
                Style = Res<Style>("DkChipToggleStyle"),
                Padding = new Thickness(0),
                MinWidth = 0,
                MinHeight = 0,
                HorizontalAlignment = HorizontalAlignment.Stretch,
                VerticalAlignment = VerticalAlignment.Stretch,
                HorizontalContentAlignment = HorizontalAlignment.Stretch,
                VerticalContentAlignment = VerticalAlignment.Stretch,
            };
            var label = SceneLayer.AnchorLabel(anchor);
            ToolTipService.SetToolTip(button, label);
            AutomationProperties.SetName(button, label);
            Grid.SetRow(button, i / 3);
            Grid.SetColumn(button, i % 3);
            button.Click += OnAnchorClick;
            AnchorGrid.Children.Add(button);
        }
    }

    private void BuildSwatches(StackPanel panel, string[] colors, Action<string> pick)
    {
        foreach (var color in colors)
        {
            var swatch = new Button
            {
                Tag = color,
                Width = 24,
                Height = 24,
                MinHeight = 0,
                Padding = new Thickness(0),
                CornerRadius = new CornerRadius(12),
                Background = new SolidColorBrush(Parse(color)),
                Style = Res<Style>("DkButtonStyle"),
            };
            AutomationProperties.SetName(swatch, $"Colour {color}");
            ToolTipService.SetToolTip(swatch, color);
            swatch.Click += (_, _) =>
            {
                if (_loading)
                {
                    return;
                }
                pick(color);
                MarkSwatch(panel, color);
            };
            panel.Children.Add(swatch);
        }
    }

    private static void MarkSwatch(StackPanel panel, string selected)
    {
        foreach (var swatch in panel.Children.OfType<Button>())
        {
            var on = string.Equals((string)swatch.Tag, selected, StringComparison.OrdinalIgnoreCase);
            swatch.BorderBrush = LayoutManager.Brush(on ? "DkAccentBrush" : "DkBorderStrongBrush");
            swatch.BorderThickness = new Thickness(on ? 2 : 1);
        }
    }

    private static Windows.UI.Color Parse(string argb)
    {
        var v = Convert.ToUInt32(argb.TrimStart('#'), 16);
        return Windows.UI.Color.FromArgb((byte)(v >> 24), (byte)(v >> 16), (byte)(v >> 8), (byte)v);
    }

    private static Flyout MakeFlyout(UIElement content)
    {
        var style = new Style(typeof(FlyoutPresenter));
        style.Setters.Add(new Setter(Control.BackgroundProperty, LayoutManager.Brush("DkPanelBrush")));
        style.Setters.Add(new Setter(Control.BorderBrushProperty, LayoutManager.Brush("DkBorderStrongBrush")));
        style.Setters.Add(new Setter(Control.BorderThicknessProperty, new Thickness(1)));
        style.Setters.Add(new Setter(Control.CornerRadiusProperty, new CornerRadius(8)));
        style.Setters.Add(new Setter(Control.PaddingProperty, new Thickness(12)));
        return new Flyout { Content = content, Placement = FlyoutPlacementMode.Bottom, FlyoutPresenterStyle = style };
    }

    private static T? Tagged<T>(object sender) where T : class => (sender as FrameworkElement)?.Tag as T;
    private static Visibility Show(bool visible) => visible ? Visibility.Visible : Visibility.Collapsed;
    private static T Res<T>(string key) => (T)Application.Current.Resources[key];
}
