using System.Collections.ObjectModel;
using System.Globalization;
using System.Text.Json;
using System.Text.Json.Nodes;
using CommunityToolkit.Mvvm.ComponentModel;
using Microsoft.UI.Dispatching;

namespace DKRecorder.Services;

/// <summary>A saved scene: its name and layers, bottom to top (the order the engine draws them).</summary>
public sealed class SceneSettings
{
    public string Name { get; set; } = "Scene";
    public List<SceneLayerSettings> Layers { get; set; } = [];
}

/// <summary>One saved layer. Sizes and margins are canvas pixels (1920×1080).</summary>
public sealed class SceneLayerSettings
{
    public string Id { get; set; } = Guid.NewGuid().ToString("N")[..8];
    /// <summary>capture, image, text or color.</summary>
    public string Kind { get; set; } = "capture";
    public bool Visible { get; set; } = true;
    /// <summary>Fill the whole canvas, aspect kept (capture and image).</summary>
    public bool Fit { get; set; }
    /// <summary>top-left, top, top-right, left, center, right, bottom-left, bottom, bottom-right.</summary>
    public string Anchor { get; set; } = "top-left";
    /// <summary>Horizontal distance from the anchored edge (from the centre line for left-right centred anchors).</summary>
    public double X { get; set; } = 32;
    /// <summary>Vertical distance from the anchored edge (from the centre line for top-bottom centred anchors).</summary>
    public double Y { get; set; } = 32;
    /// <summary>Width; 0 = natural size (image, capture) or the whole canvas (colour block).</summary>
    public double Width { get; set; }
    /// <summary>Colour blocks only; 0 = the whole canvas.</summary>
    public double Height { get; set; }
    public double Opacity { get; set; } = 1;
    public string Path { get; set; } = "";
    public string Text { get; set; } = "";
    public double FontSize { get; set; } = 56;
    public bool Bold { get; set; } = true;
    public string Color { get; set; } = "#FFFFFFFF";
    public string Fill { get; set; } = "#CC101418";
    /// <summary>Webcam: the engine's device id ("" = the first camera).</summary>
    public string Device { get; set; } = "";
    /// <summary>Webcam: flip left-right.</summary>
    public bool Mirror { get; set; }

    public SceneLayerSettings Clone() => (SceneLayerSettings)MemberwiseClone();
}

/// <summary>A camera from camera.devices.</summary>
public sealed record CameraInfo(string Id, string Name);

/// <summary>A scene row in the Scenes list.</summary>
public sealed class SceneEntry : ObservableObject
{
    private string _name;
    private bool _isActive;

    internal SceneEntry(SceneSettings model)
    {
        Model = model;
        _name = model.Name;
    }

    internal SceneSettings Model { get; }
    public string Name { get => _name; internal set { if (SetProperty(ref _name, value)) { Model.Name = value; } } }
    public bool IsActive { get => _isActive; internal set => SetProperty(ref _isActive, value); }
    public string LayerSummary => Model.Layers.Count(l => l.Kind != "capture") switch
    {
        0 => "Capture only",
        1 => "Capture + 1 layer",
        var n => $"Capture + {n} layers",
    };
    internal void RaiseSummary() => OnPropertyChanged(nameof(LayerSummary));
}

/// <summary>
/// One layer of the active scene, for the Sources list and the inspector. Set* methods are user edits:
/// they update the row at once, then the editor saves and sends the scene (debounced, so slider drags
/// send a handful of updates rather than one per pixel).
/// </summary>
public sealed class SceneLayer : ObservableObject
{
    private readonly SceneEditor _editor;
    private bool _isSelected;
    private string _loadError = "";

    internal SceneLayer(SceneEditor editor, SceneLayerSettings model)
    {
        _editor = editor;
        Model = model;
    }

    internal SceneLayerSettings Model { get; }
    public string Id => Model.Id;
    public string Kind => Model.Kind;
    public bool IsCapture => Kind == "capture";
    public bool IsImage => Kind == "image";
    public bool IsText => Kind == "text";
    public bool IsColor => Kind == "color";
    public bool IsCamera => Kind == "camera";
    public bool CanFit => IsCapture || IsImage || IsCamera;

    public string Name => Kind switch
    {
        "capture" => "Capture",
        "image" => Model.Path.Length > 0 ? System.IO.Path.GetFileName(Model.Path) : "Image",
        "text" => FirstLine(Model.Text) is { Length: > 0 } t ? t : "Text",
        "camera" => _editor.CameraName(Model.Device),
        _ => "Colour block",
    };

    public string IconKind => Kind switch
    {
        "capture" => "monitor", "image" => "image", "text" => "text", "camera" => "camera", _ => "block",
    };

    /// <summary>"Full canvas", "Bottom left · 360 px", "Hidden".</summary>
    public string Detail
    {
        get
        {
            if (LoadError.Length > 0)
            {
                return LoadError;
            }
            if (Model.Fit && CanFit)
            {
                return "Full canvas";
            }
            var place = AnchorLabel(Model.Anchor);
            return Kind switch
            {
                "text" => $"{place} · {Model.FontSize:0} px",
                "color" => Model.Width <= 0 && Model.Height <= 0 ? "Full canvas" : $"{place} · {Size(Model.Width, 1920)}×{Size(Model.Height, 1080)}",
                _ => Model.Width > 0 ? $"{place} · {Model.Width:0} px wide" : $"{place} · original size",
            };
        }
    }

    public bool Visible => Model.Visible;
    public string EyeIcon => Model.Visible ? "eye" : "eye-off";
    public double RowOpacity => Model.Visible ? 1.0 : 0.5;
    public bool IsSelected { get => _isSelected; internal set => SetProperty(ref _isSelected, value); }

    /// <summary>Why the engine couldn't load this layer (missing image file...), or "".</summary>
    public string LoadError
    {
        get => _loadError;
        internal set
        {
            if (SetProperty(ref _loadError, value))
            {
                OnPropertyChanged(nameof(HasError));
                OnPropertyChanged(nameof(Detail));
            }
        }
    }
    public bool HasError => LoadError.Length > 0;

    public void SetVisible(bool visible) => Edit(Model.Visible != visible, () => Model.Visible = visible, nameof(Visible), nameof(EyeIcon), nameof(RowOpacity));
    /// <summary>Snaps to a corner, edge or the centre. Offsets become a plain margin from the new edges
    /// (0 along a centred axis), so a layer dragged somewhere odd lands neatly.</summary>
    public void SetAnchor(string anchor) => Edit(Model.Anchor != anchor || Model.Fit, () =>
    {
        var (ax, ay) = AnchorAxes(anchor);
        var margin = Math.Clamp(Math.Min(Math.Abs(Model.X), Math.Abs(Model.Y)), 0, 200);
        Model.Anchor = anchor;
        Model.Fit = false;
        Model.X = ax == 0.5 ? 0 : margin;
        Model.Y = ay == 0.5 ? 0 : margin;
    });
    public void SetFit(bool fit) => Edit(CanFit && Model.Fit != fit, () => Model.Fit = fit);
    public void SetOffsetX(double px) => Edit(Changed(Model.X, px), () => Model.X = Math.Round(px));
    public void SetOffsetY(double px) => Edit(Changed(Model.Y, px), () => Model.Y = Math.Round(px));

    /// <summary>Content size the engine reported (image or camera pixels, text extent); 0 until known.</summary>
    public double NaturalWidth { get; internal set; }
    public double NaturalHeight { get; internal set; }

    /// <summary>Layers you can drag on the preview: everything except a capture filling the canvas.</summary>
    public bool CanDrag => !(Model.Fit && CanFit) && !IsCapture;

    /// <summary>
    /// Where the engine draws this layer, in canvas pixels; null while its size isn't known. Mirrors the
    /// engine's layoutItem (engine/src/video/scene.cpp): keep the two in step.
    /// </summary>
    public (double Left, double Top, double Width, double Height)? Bounds(double cw = 1920, double ch = 1080)
    {
        var m = Model;
        double natW = NaturalWidth, natH = NaturalHeight;
        if ((m.Fit && CanFit) || (IsColor && m.Width <= 0 && m.Height <= 0))
        {
            if (IsColor || natW <= 0 || natH <= 0)
            {
                return (0, 0, cw, ch);
            }
            var s = Math.Min(cw / natW, ch / natH);
            return ((cw - natW * s) / 2, (ch - natH * s) / 2, natW * s, natH * s);
        }
        double w, h;
        if (IsText)
        {
            (w, h) = (natW, natH);
        }
        else if (IsColor)
        {
            (w, h) = (m.Width > 0 ? m.Width : cw, m.Height > 0 ? m.Height : ch);
        }
        else if (m.Width <= 0)
        {
            (w, h) = (natW, natH);
        }
        else
        {
            if (natW <= 0 || natH <= 0)
            {
                return null;
            }
            (w, h) = (m.Width, m.Width * natH / natW);
        }
        if (w <= 0 || h <= 0)
        {
            return null;
        }
        var (ax, ay) = AnchorAxes(m.Anchor);
        static double Origin(double anchor, double offset, double size, double canvas) =>
            anchor <= 0 ? offset : anchor >= 1 ? canvas - offset - size : (canvas - size) * anchor + offset;
        return (Origin(ax, m.X, w, cw), Origin(ay, m.Y, h, ch), w, h);
    }

    /// <summary>
    /// Places the layer at a canvas rectangle (a drag or resize on the preview). The anchor becomes the
    /// nearest of the nine by where the layer's centre sits, so it keeps hugging that corner or edge.
    /// Text scales its font by <paramref name="fontScale"/> instead of taking a width.
    /// </summary>
    public void Place(double left, double top, double width, double height, double fontScale = 1, double cw = 1920, double ch = 1080)
    {
        var cx = left + width / 2;
        var cy = top + height / 2;
        var ax = cx < cw / 3 ? 0 : cx > cw * 2 / 3 ? 1 : 0.5;
        var ay = cy < ch / 3 ? 0 : cy > ch * 2 / 3 ? 1 : 0.5;
        static double Offset(double anchor, double start, double size, double canvas) =>
            anchor <= 0 ? start : anchor >= 1 ? canvas - start - size : start - (canvas - size) / 2;
        Model.Fit = false;
        Model.Anchor = AnchorName(ax, ay);
        Model.X = Math.Round(Offset(ax, left, width, cw));
        Model.Y = Math.Round(Offset(ay, top, height, ch));
        if (IsColor)
        {
            Model.Width = Math.Round(width);
            Model.Height = Math.Round(height);
        }
        else if (IsText)
        {
            Model.FontSize = Math.Clamp(Math.Round(Model.FontSize * fontScale), 6, 400);
        }
        else
        {
            Model.Width = Math.Round(width);
        }
        OnPropertyChanged(nameof(Detail));
        _editor.OnLayerEdited(this);
    }
    public void SetWidth(double px) => Edit(Changed(Model.Width, px), () => Model.Width = Math.Round(px));
    public void SetHeight(double px) => Edit(Changed(Model.Height, px), () => Model.Height = Math.Round(px));
    public void SetOpacity(double value) => Edit(Math.Abs(Model.Opacity - value) > 0.004, () => Model.Opacity = Math.Clamp(value, 0, 1));
    public void SetText(string text)
    {
        text = text.Replace("\r\n", "\n").Replace('\r', '\n'); // TextBox line breaks are \r
        Edit(Model.Text != text, () => Model.Text = text, nameof(Name));
    }
    public void SetFontSize(double px) => Edit(Changed(Model.FontSize, px), () => Model.FontSize = Math.Round(px));
    public void SetBold(bool bold) => Edit(Model.Bold != bold, () => Model.Bold = bold);
    public void SetColor(string color) => Edit(!string.Equals(Model.Color, color, StringComparison.OrdinalIgnoreCase), () => Model.Color = color);
    public void SetFill(string color) => Edit(!string.Equals(Model.Fill, color, StringComparison.OrdinalIgnoreCase), () => Model.Fill = color);
    public void SetPath(string path) => Edit(Model.Path != path, () => { Model.Path = path; LoadError = ""; }, nameof(Name));
    public void SetDevice(string device) => Edit(Model.Device != device, () => { Model.Device = device; LoadError = ""; }, nameof(Name));
    public void SetMirror(bool mirror) => Edit(Model.Mirror != mirror, () => Model.Mirror = mirror);

    internal void RaiseName() => OnPropertyChanged(nameof(Name));

    /// <summary>The engine's scene.set layer for this one.</summary>
    internal JsonObject ToEngine()
    {
        var m = Model;
        var o = new JsonObject { ["id"] = m.Id, ["kind"] = m.Kind, ["visible"] = m.Visible, ["opacity"] = Math.Round(m.Opacity, 3) };
        if (m.Fit && CanFit)
        {
            o["fit"] = true;
        }
        else
        {
            o["fit"] = false;
            o["anchor"] = m.Anchor;
            o["x"] = m.X;
            o["y"] = m.Y;
            if (m.Width > 0 && !IsText)
            {
                o["w"] = m.Width;
            }
            if (IsColor && m.Height > 0)
            {
                o["h"] = m.Height;
            }
        }
        switch (m.Kind)
        {
            case "image":
                o["path"] = m.Path;
                break;
            case "text":
                o["text"] = m.Text;
                o["size"] = m.FontSize;
                o["bold"] = m.Bold;
                o["color"] = m.Color;
                break;
            case "color":
                o["fill"] = m.Fill;
                break;
            case "camera":
                o["device"] = m.Device;
                o["mirror"] = m.Mirror;
                break;
        }
        return o;
    }

    private void Edit(bool changed, Action apply, params string[] extra)
    {
        if (!changed)
        {
            return;
        }
        apply();
        OnPropertyChanged(nameof(Detail));
        foreach (var name in extra)
        {
            OnPropertyChanged(name);
        }
        _editor.OnLayerEdited(this);
    }

    private static bool Changed(double a, double b) => Math.Abs(a - Math.Round(b)) >= 1;
    private static string Size(double v, double full) => (v > 0 ? v : full).ToString("0", CultureInfo.InvariantCulture);
    private static string FirstLine(string text)
    {
        var line = text.Split('\n', 2)[0].Trim();
        return line.Length > 28 ? line[..27] + "…" : line;
    }

    internal static (double X, double Y) AnchorAxes(string anchor)
    {
        var x = anchor.EndsWith("left", StringComparison.Ordinal) ? 0 : anchor.EndsWith("right", StringComparison.Ordinal) ? 1 : 0.5;
        var y = anchor.StartsWith("top", StringComparison.Ordinal) ? 0 : anchor.StartsWith("bottom", StringComparison.Ordinal) ? 1 : 0.5;
        return (x, y);
    }

    /// <summary>(0|0.5|1, 0|0.5|1) back to "top-left", "bottom", "center"...</summary>
    internal static string AnchorName(double ax, double ay)
    {
        var vertical = ay == 0 ? "top" : ay == 1 ? "bottom" : "";
        var horizontal = ax == 0 ? "left" : ax == 1 ? "right" : "";
        return (vertical, horizontal) switch
        {
            ("", "") => "center",
            ("", _) => horizontal,
            (_, "") => vertical,
            _ => $"{vertical}-{horizontal}",
        };
    }

    internal static string AnchorLabel(string anchor) => anchor switch
    {
        "top-left" => "Top left",
        "top" => "Top",
        "top-right" => "Top right",
        "left" => "Left",
        "center" => "Centre",
        "right" => "Right",
        "bottom-left" => "Bottom left",
        "bottom" => "Bottom",
        "bottom-right" => "Bottom right",
        _ => anchor,
    };
}

/// <summary>
/// The studio: scenes, the active scene's layers, the selection, and keeping the engine's scene in step.
/// The capture is a layer of every scene (it can be hidden, moved or resized, not deleted). Saved in
/// UiSettings and sent to the engine on connect and after every edit.
/// </summary>
public sealed class SceneEditor : ObservableObject
{
    private readonly EngineClient _engine;
    private SceneEntry? _active;
    private SceneLayer? _selected;
    private DispatcherQueueTimer? _sendTimer;
    private DispatcherQueueTimer? _saveTimer;
    private string _errorsShown = "";

    public SceneEditor(EngineClient engine)
    {
        _engine = engine;
    }

    public ObservableCollection<SceneEntry> Scenes { get; } = [];

    /// <summary>A layer moved, resized, appeared or learned its size: redraw anything drawn over the preview.</summary>
    public event Action? LayoutChanged;

    /// <summary>Cameras the engine can open (names and ids), refreshed on connect and when adding a webcam.</summary>
    public ObservableCollection<CameraInfo> Cameras { get; } = [];

    internal string CameraName(string device)
    {
        var camera = device.Length == 0 ? Cameras.FirstOrDefault()
            : Cameras.FirstOrDefault(c => string.Equals(c.Id, device, StringComparison.OrdinalIgnoreCase));
        return camera?.Name ?? "Webcam";
    }

    public async Task RefreshCamerasAsync()
    {
        if (!_engine.IsConnected)
        {
            return;
        }
        try
        {
            var result = await _engine.InvokeAsync("camera.devices");
            Cameras.Clear();
            foreach (var c in result.GetProperty("cameras").EnumerateArray())
            {
                Cameras.Add(new CameraInfo(c.GetProperty("id").GetString() ?? "", c.GetProperty("name").GetString() ?? "Camera"));
            }
            foreach (var layer in Layers.Where(l => l.IsCamera))
            {
                layer.RaiseName();
            }
        }
        catch (Exception ex) when (ex is EngineException or IOException or TimeoutException or InvalidOperationException or KeyNotFoundException)
        {
            AppLog.Warn($"Listing cameras failed: {ex.Message}");
        }
    }

    /// <summary>A webcam layer in the bottom-right corner (null when no camera is connected).</summary>
    public async Task<SceneLayer?> AddCameraAsync()
    {
        await RefreshCamerasAsync();
        if (Cameras.Count == 0)
        {
            App.Window?.Notify("No camera found. Connect one, then add it again.");
            return null;
        }
        // Pin the device, so a second camera plugged in later doesn't take this layer over.
        var device = Cameras.FirstOrDefault(c => !Layers.Any(l => l.IsCamera && l.Model.Device == c.Id)) ?? Cameras[0];
        return Add(new SceneLayerSettings { Kind = "camera", Device = device.Id, Anchor = "bottom-right", X = 32, Y = 32, Width = 480 });
    }

    /// <summary>camera.error: a webcam failed after it started (unplugged, taken by another app).</summary>
    internal void OnCameraError(JsonElement data)
    {
        var device = data.TryGetProperty("device", out var d) ? d.GetString() ?? "" : "";
        var error = data.TryGetProperty("error", out var e) ? e.GetString() ?? "The camera stopped." : "The camera stopped.";
        foreach (var layer in Layers.Where(l => l.IsCamera &&
                     (l.Model.Device.Length == 0 || string.Equals(l.Model.Device, device, StringComparison.OrdinalIgnoreCase))))
        {
            layer.LoadError = error;
        }
        App.Window?.Notify($"{CameraName(device)}: {error}");
    }

    /// <summary>The active scene's layers, top first (how the Sources list shows them).</summary>
    public ObservableCollection<SceneLayer> Layers { get; } = [];

    public SceneEntry? Active => _active;

    public SceneLayer? Selected
    {
        get => _selected;
        private set
        {
            if (_selected == value)
            {
                return;
            }
            if (_selected is not null)
            {
                _selected.IsSelected = false;
            }
            _selected = value;
            if (value is not null)
            {
                value.IsSelected = true;
            }
            OnPropertyChanged();
        }
    }

    /// <summary>Program monitor footer: "Capture only" or "Capture + 2 layers".</summary>
    public string SceneSummary => _active?.LayerSummary ?? "Capture only";

    /// <summary>Reads the saved scenes (or makes the default one). Call once at startup.</summary>
    public void Load()
    {
        var settings = UiSettings.Current;
        if (settings.Scenes.Count == 0)
        {
            settings.Scenes.Add(NewScene("Scene 1"));
        }
        foreach (var scene in settings.Scenes)
        {
            EnsureCapture(scene);
            Scenes.Add(new SceneEntry(scene));
        }
        Activate(Scenes[Math.Clamp(settings.ActiveScene, 0, Scenes.Count - 1)], send: false);
    }

    /// <summary>On connect: the engine starts with the plain capture; give it the active scene.</summary>
    internal async Task RestoreAsync()
    {
        await RefreshCamerasAsync();
        await SendAsync();
    }

    public void Select(SceneLayer? layer) => Selected = layer;

    public void SwitchTo(SceneEntry scene)
    {
        if (scene != _active)
        {
            Activate(scene, send: true);
            ScheduleSave();
        }
    }

    public SceneEntry AddScene()
    {
        var name = $"Scene {Scenes.Count + 1}";
        for (var n = Scenes.Count + 1; Scenes.Any(s => s.Name == name); n++)
        {
            name = $"Scene {n}";
        }
        var model = NewScene(name);
        UiSettings.Current.Scenes.Add(model);
        var entry = new SceneEntry(model);
        Scenes.Add(entry);
        SwitchTo(entry);
        return entry;
    }

    /// <summary>A copy of the scene with all its layers (new ids), made active.</summary>
    public void DuplicateScene(SceneEntry scene)
    {
        var model = new SceneSettings
        {
            Name = scene.Name + " copy",
            Layers = scene.Model.Layers.Select(l => { var c = l.Clone(); c.Id = Guid.NewGuid().ToString("N")[..8]; return c; }).ToList(),
        };
        UiSettings.Current.Scenes.Insert(Scenes.IndexOf(scene) + 1, model);
        var entry = new SceneEntry(model);
        Scenes.Insert(Scenes.IndexOf(scene) + 1, entry);
        SwitchTo(entry);
    }

    public void RenameScene(SceneEntry scene, string name)
    {
        name = name.Trim();
        if (name.Length == 0 || name == scene.Name)
        {
            return;
        }
        scene.Name = name.Length > 40 ? name[..40] : name;
        ScheduleSave();
    }

    public bool CanDeleteScene => Scenes.Count > 1;

    public void DeleteScene(SceneEntry scene)
    {
        if (Scenes.Count <= 1)
        {
            return;
        }
        var index = Scenes.IndexOf(scene);
        Scenes.RemoveAt(index);
        UiSettings.Current.Scenes.Remove(scene.Model);
        if (scene == _active)
        {
            Activate(Scenes[Math.Min(index, Scenes.Count - 1)], send: true);
        }
        OnPropertyChanged(nameof(CanDeleteScene));
        ScheduleSave();
    }

    public SceneLayer AddText(string text = "Your text here")
    {
        return Add(new SceneLayerSettings { Kind = "text", Text = text, Anchor = "bottom-left", X = 48, Y = 48, FontSize = 56 });
    }

    public SceneLayer AddImage(string path)
    {
        return Add(new SceneLayerSettings { Kind = "image", Path = path, Anchor = "top-right", X = 32, Y = 32, Width = 360 });
    }

    public SceneLayer AddColor()
    {
        // A lower-third bar: the usual backdrop for a name or title.
        return Add(new SceneLayerSettings { Kind = "color", Anchor = "bottom-left", X = 0, Y = 0, Width = 1920, Height = 150, Fill = "#CC101418" });
    }

    public void Remove(SceneLayer layer)
    {
        if (layer.IsCapture || _active is null)
        {
            return;
        }
        var index = Layers.IndexOf(layer);
        Layers.Remove(layer);
        _active.Model.Layers.Remove(layer.Model);
        if (Selected == layer)
        {
            Selected = Layers.Count > 0 ? Layers[Math.Min(index, Layers.Count - 1)] : null;
        }
        StructureChanged();
    }

    /// <summary>Towards the top of the Sources list = drawn later = in front.</summary>
    public void MoveUp(SceneLayer layer) => Move(layer, -1);
    public void MoveDown(SceneLayer layer) => Move(layer, +1);
    public bool CanMoveUp(SceneLayer layer) => Layers.IndexOf(layer) > 0;
    public bool CanMoveDown(SceneLayer layer) => Layers.IndexOf(layer) is var i && i >= 0 && i < Layers.Count - 1;

    internal void OnLayerEdited(SceneLayer layer)
    {
        if (layer.IsCapture && _active is not null)
        {
            _active.RaiseSummary();
        }
        LayoutChanged?.Invoke();
        ScheduleSend();
        ScheduleSave();
    }

    /// <summary>scene.loaded (the engine (re)loaded the scene) or a scene.set result: per-layer load errors.</summary>
    internal void ApplyLoadResult(JsonElement result)
    {
        if (result.ValueKind != JsonValueKind.Object || !result.TryGetProperty("layers", out var layers) ||
            layers.ValueKind != JsonValueKind.Array)
        {
            return;
        }
        var errors = new List<string>();
        foreach (var l in layers.EnumerateArray())
        {
            var id = l.TryGetProperty("id", out var i) ? i.GetString() : null;
            var layer = Layers.FirstOrDefault(x => x.Id == id);
            if (layer is null)
            {
                continue;
            }
            var error = l.TryGetProperty("error", out var e) ? e.GetString() ?? "" : "";
            layer.LoadError = error;
            if (l.TryGetProperty("width", out var w) && l.TryGetProperty("height", out var h))
            {
                layer.NaturalWidth = w.GetDouble();
                layer.NaturalHeight = h.GetDouble();
            }
            if (error.Length > 0)
            {
                errors.Add($"{layer.Name}: {error}");
            }
        }
        LayoutChanged?.Invoke(); // natural sizes may have arrived
        // Say it once, not again on every edit or engine restart while the problem stays the same.
        var shown = string.Join("\n", errors);
        if (shown != _errorsShown)
        {
            _errorsShown = shown;
            if (errors.Count > 0)
            {
                App.Window?.Notify(errors.Count == 1 ? errors[0] : $"{errors.Count} layers couldn't be shown. {errors[0]}");
            }
        }
    }

    private SceneLayer Add(SceneLayerSettings model)
    {
        _active ??= Scenes.FirstOrDefault();
        if (_active is null)
        {
            Load();
        }
        _active!.Model.Layers.Add(model); // on top
        var layer = new SceneLayer(this, model);
        Layers.Insert(0, layer);
        Selected = layer;
        StructureChanged();
        return layer;
    }

    private void Move(SceneLayer layer, int delta)
    {
        var from = Layers.IndexOf(layer);
        var to = from + delta;
        if (from < 0 || to < 0 || to >= Layers.Count || _active is null)
        {
            return;
        }
        Layers.Move(from, to);
        _active.Model.Layers.Clear();
        _active.Model.Layers.AddRange(Layers.Reverse().Select(l => l.Model));
        StructureChanged();
    }

    private void StructureChanged()
    {
        _active?.RaiseSummary();
        OnPropertyChanged(nameof(SceneSummary));
        LayoutChanged?.Invoke();
        ScheduleSend();
        ScheduleSave();
    }

    private void Activate(SceneEntry scene, bool send)
    {
        if (_active is not null)
        {
            _active.IsActive = false;
        }
        _active = scene;
        scene.IsActive = true;
        UiSettings.Current.ActiveScene = Scenes.IndexOf(scene);
        Layers.Clear();
        foreach (var model in Enumerable.Reverse(scene.Model.Layers))
        {
            Layers.Add(new SceneLayer(this, model));
        }
        Selected = Layers.FirstOrDefault(l => l.IsCapture) ?? Layers.FirstOrDefault();
        OnPropertyChanged(nameof(Active));
        OnPropertyChanged(nameof(SceneSummary));
        OnPropertyChanged(nameof(CanDeleteScene));
        LayoutChanged?.Invoke();
        if (send)
        {
            _ = SendAsync(); // a scene switch should be instant, not debounced
        }
    }

    private static SceneSettings NewScene(string name) => new()
    {
        Name = name,
        Layers = [new SceneLayerSettings { Kind = "capture", Fit = true, X = 0, Y = 0 }],
    };

    private static void EnsureCapture(SceneSettings scene)
    {
        scene.Layers.RemoveAll(l => l.Kind is not ("capture" or "image" or "text" or "color" or "camera"));
        var captures = scene.Layers.Where(l => l.Kind == "capture").ToList();
        foreach (var extra in captures.Skip(1))
        {
            scene.Layers.Remove(extra);
        }
        if (captures.Count == 0)
        {
            scene.Layers.Insert(0, new SceneLayerSettings { Kind = "capture", Fit = true, X = 0, Y = 0 });
        }
    }

    private void ScheduleSend()
    {
        _sendTimer ??= CreateTimer(70, () => _ = SendAsync());
        if (_sendTimer is null)
        {
            _ = SendAsync();
            return;
        }
        _sendTimer.Stop();
        _sendTimer.Start();
    }

    private void ScheduleSave()
    {
        _saveTimer ??= CreateTimer(600, UiSettings.Save);
        if (_saveTimer is null)
        {
            UiSettings.Save();
            return;
        }
        _saveTimer.Stop();
        _saveTimer.Start();
    }

    private static DispatcherQueueTimer? CreateTimer(int ms, Action tick)
    {
        var queue = DispatcherQueue.GetForCurrentThread();
        if (queue is null)
        {
            return null;
        }
        var timer = queue.CreateTimer();
        timer.Interval = TimeSpan.FromMilliseconds(ms);
        timer.IsRepeating = false;
        timer.Tick += (_, _) => tick();
        return timer;
    }

    private async Task SendAsync()
    {
        if (!_engine.IsConnected || _active is null)
        {
            return;
        }
        var items = new JsonArray();
        foreach (var layer in Layers.Reverse())
        {
            items.Add(layer.ToEngine());
        }
        try
        {
            var result = await _engine.InvokeAsync("scene.set", new JsonObject { ["items"] = items });
            if (result.TryGetProperty("applied", out var applied) && applied.GetBoolean())
            {
                ApplyLoadResult(result);
            }
        }
        catch (Exception ex) when (ex is EngineException or IOException or TimeoutException or InvalidOperationException)
        {
            AppLog.Warn($"Sending the scene failed: {ex.Message}");
            if (ex is EngineException)
            {
                App.Window?.Notify(ex.Message);
            }
        }
    }
}
