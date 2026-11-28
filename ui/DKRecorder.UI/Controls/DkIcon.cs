using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Data;
using Microsoft.UI.Xaml.Markup;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Shapes;
using ShapePath = Microsoft.UI.Xaml.Shapes.Path;

namespace DKRecorder.Controls;

/// <summary>
/// Line icon drawn from a 24×24 stroke path in DKRecorder's own icon set (not Segoe Fluent Icons), so the
/// app doesn't look like a stock Windows app. The stroke follows Foreground, which buttons pass down.
/// </summary>
public sealed partial class DkIcon : UserControl
{
    private static readonly Dictionary<string, string> Paths = new()
    {
        ["monitor"] = "M5,4 H19 A2,2 0 0 1 21,6 V14 A2,2 0 0 1 19,16 H5 A2,2 0 0 1 3,14 V6 A2,2 0 0 1 5,4 Z M8,20 H16 M12,16 V20",
        ["window"] = "M5,4 H19 A2,2 0 0 1 21,6 V18 A2,2 0 0 1 19,20 H5 A2,2 0 0 1 3,18 V6 A2,2 0 0 1 5,4 Z M3,9 H21",
        ["region"] = "M4,8 V5 A1,1 0 0 1 5,4 H8 M16,4 H19 A1,1 0 0 1 20,5 V8 M20,16 V19 A1,1 0 0 1 19,20 H16 M8,20 H5 A1,1 0 0 1 4,19 V16",
        ["game"] = "M8,6 H16 A6,6 0 0 1 16,18 H8 A6,6 0 0 1 8,6 Z M7,10 V14 M5,12 H9 M15.5,11 L15.6,11 M18,13 L18.1,13",
        ["camera"] = "M15,10 L20,7 V17 L15,14 Z M5,6 H13 A2,2 0 0 1 15,8 V16 A2,2 0 0 1 13,18 H5 A2,2 0 0 1 3,16 V8 A2,2 0 0 1 5,6 Z",
        ["mic"] = "M12,3 A3,3 0 0 1 15,6 V11 A3,3 0 0 1 9,11 V6 A3,3 0 0 1 12,3 Z M5,11 A7,7 0 0 0 19,11 M12,18 V21",
        ["speaker"] = "M4,9 V15 H8 L13,19 V5 L8,9 Z M16,9 A4,4 0 0 1 16,15 M19,6 A8,8 0 0 1 19,18",
        ["mute"] = "M4,9 V15 H8 L13,19 V5 L8,9 Z M16,9.5 L21,14.5 M21,9.5 L16,14.5",
        ["replay"] = "M3,12 A9,9 0 1 0 6,5.3 L3,8 M3,3 V8 H8 M12,7 V12 L15,14",
        ["broadcast"] = "M12,10 A2,2 0 1 1 12,14 A2,2 0 1 1 12,10 Z M16.2,7.8 A6,6 0 0 1 16.2,16.2 M7.8,16.2 A6,6 0 0 1 7.8,7.8 M19,5 A10,10 0 0 1 19,19 M5,19 A10,10 0 0 1 5,5",
        ["plus"] = "M12,5 V19 M5,12 H19",
        ["settings"] = "M12,9 A3,3 0 1 1 12,15 A3,3 0 1 1 12,9 Z M12,2 V5 M12,19 V22 M2,12 H5 M19,12 H22 M4.9,4.9 L7,7 M17,17 L19.1,19.1 M4.9,19.1 L7,17 M17,7 L19.1,4.9",
        ["folder"] = "M5,5 H9 L11,7 H19 A2,2 0 0 1 21,9 V17 A2,2 0 0 1 19,19 H5 A2,2 0 0 1 3,17 V7 A2,2 0 0 1 5,5 Z",
        ["library"] = "M4,3 H9 A1,1 0 0 1 10,4 V9 A1,1 0 0 1 9,10 H4 A1,1 0 0 1 3,9 V4 A1,1 0 0 1 4,3 Z M15,3 H20 A1,1 0 0 1 21,4 V9 A1,1 0 0 1 20,10 H15 A1,1 0 0 1 14,9 V4 A1,1 0 0 1 15,3 Z M4,14 H9 A1,1 0 0 1 10,15 V20 A1,1 0 0 1 9,21 H4 A1,1 0 0 1 3,20 V15 A1,1 0 0 1 4,14 Z M15,14 H20 A1,1 0 0 1 21,15 V20 A1,1 0 0 1 20,21 H15 A1,1 0 0 1 14,20 V15 A1,1 0 0 1 15,14 Z",
        ["eye"] = "M2,12 C2,12 5.5,5 12,5 C18.5,5 22,12 22,12 C22,12 18.5,19 12,19 C5.5,19 2,12 2,12 Z M12,9 A3,3 0 1 1 12,15 A3,3 0 1 1 12,9 Z",
        ["capture"] = "M12,4 A8,8 0 1 1 12,20 A8,8 0 1 1 12,4 Z M12,10 A2,2 0 1 1 12,14 A2,2 0 1 1 12,10 Z",
        ["close"] = "M6,6 L18,18 M18,6 L6,18",
        ["chevron"] = "M6,9 L12,15 L18,9",
        ["text"] = "M5,6 H19 M12,6 V19",
        ["zap"] = "M13,2 L4,14 H11 L10,22 L19,10 H12 Z",
        ["grid"] = "M3,9 H21 M3,15 H21 M9,3 V21 M15,3 V21",
        ["safe"] = "M4,4 H20 V20 H4 Z M7,7 H17 V17 H7 Z",
        ["cursor"] = "M5,3 L19,12 L12,13.5 L9,20 Z",
        ["layout"] = "M4,4 H20 V20 H4 Z M4,9 H20 M9,9 V20",
        ["stop"] = "M7,7 H17 V17 H7 Z",
        ["dot"] = "M12,8 A4,4 0 1 1 12,16 A4,4 0 1 1 12,8 Z",
        ["image"] = "M5,4 H19 A2,2 0 0 1 21,6 V18 A2,2 0 0 1 19,20 H5 A2,2 0 0 1 3,18 V6 A2,2 0 0 1 5,4 Z M3,16 L8,11 L13,16 M12,15 L15,12 L21,18 M15.5,8 L15.6,8",
        ["block"] = "M6,5 H18 A1,1 0 0 1 19,6 V18 A1,1 0 0 1 18,19 H6 A1,1 0 0 1 5,18 V6 A1,1 0 0 1 6,5 Z M5,14 L14,5 M10,19 L19,10",
        ["eye-off"] = "M2,12 C2,12 5.5,5 12,5 C18.5,5 22,12 22,12 C22,12 18.5,19 12,19 C5.5,19 2,12 2,12 Z M4,4 L20,20",
        ["trash"] = "M4,7 H20 M9,7 V4 H15 V7 M6,7 L7,20 H17 L18,7 M10,11 V16 M14,11 V16",
        ["arrow-up"] = "M12,19 V5 M6,11 L12,5 L18,11",
        ["arrow-down"] = "M12,5 V19 M6,13 L12,19 L18,13",
        ["warning"] = "M12,3 L22,20 H2 Z M12,10 V14 M12,17 L12.01,17",
        ["play"] = "M8,5 L19,12 L8,19 Z",
        ["pause"] = "M8,5 V19 M16,5 V19",
    };

    public static readonly DependencyProperty KindProperty = DependencyProperty.Register(
        nameof(Kind), typeof(string), typeof(DkIcon), new PropertyMetadata(null, (d, _) => ((DkIcon)d).Update()));

    public static readonly DependencyProperty SizeProperty = DependencyProperty.Register(
        nameof(Size), typeof(double), typeof(DkIcon), new PropertyMetadata(16.0, (d, _) => ((DkIcon)d).Update()));

    public static readonly DependencyProperty FilledProperty = DependencyProperty.Register(
        nameof(Filled), typeof(bool), typeof(DkIcon), new PropertyMetadata(false, (d, _) => ((DkIcon)d).Update()));

    private readonly ShapePath _path = new()
    {
        StrokeThickness = 1.75,
        StrokeStartLineCap = PenLineCap.Round,
        StrokeEndLineCap = PenLineCap.Round,
        StrokeLineJoin = PenLineJoin.Round,
    };

    private readonly Viewbox _box;

    public DkIcon()
    {
        IsTabStop = false;
        var canvas = new Grid { Width = 24, Height = 24 };
        canvas.Children.Add(_path);
        _box = new Viewbox { Child = canvas, Width = 16, Height = 16 };
        Content = _box;
        _path.SetBinding(Shape.StrokeProperty, new Binding { Source = this, Path = new PropertyPath(nameof(Foreground)) });
    }

    public string? Kind
    {
        get => (string?)GetValue(KindProperty);
        set => SetValue(KindProperty, value);
    }

    public double Size
    {
        get => (double)GetValue(SizeProperty);
        set => SetValue(SizeProperty, value);
    }

    /// <summary>Fill the shape with the foreground as well (e.g. a solid record dot).</summary>
    public bool Filled
    {
        get => (bool)GetValue(FilledProperty);
        set => SetValue(FilledProperty, value);
    }

    private void Update()
    {
        _box.Width = Size;
        _box.Height = Size;
        _path.Data = Kind is not null && Paths.TryGetValue(Kind, out var data)
            ? (Geometry)XamlBindingHelper.ConvertValue(typeof(Geometry), data)
            : null;
        if (Filled)
        {
            _path.SetBinding(Shape.FillProperty, new Binding { Source = this, Path = new PropertyPath(nameof(Foreground)) });
        }
        else
        {
            _path.ClearValue(Shape.FillProperty);
        }
    }
}
