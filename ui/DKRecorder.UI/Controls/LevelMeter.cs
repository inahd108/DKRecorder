using DKRecorder.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace DKRecorder.Controls;

/// <summary>
/// Horizontal audio level meter. Value is linear 0..1, mapped to the -60..0 dB scale by the caller.
/// The fill turns amber in the top band and red at clipping. Colors come from the active skin, read
/// when the meter is created (views are rebuilt on skin change).
/// </summary>
public sealed partial class LevelMeter : Grid
{
    public static readonly DependencyProperty ValueProperty = DependencyProperty.Register(
        nameof(Value), typeof(double), typeof(LevelMeter),
        new PropertyMetadata(0.0, (d, _) => ((LevelMeter)d).UpdateFill()));

    private readonly Border _fill;

    public LevelMeter()
    {
        Height = 6;
        CornerRadius = new CornerRadius(3);
        Background = LayoutManager.Brush("DkTrackBrush");
        _fill = new Border { HorizontalAlignment = HorizontalAlignment.Left, CornerRadius = new CornerRadius(3) };
        Children.Add(_fill);
        SizeChanged += (_, _) => UpdateFill();
    }

    public double Value
    {
        get => (double)GetValue(ValueProperty);
        set => SetValue(ValueProperty, value);
    }

    private void UpdateFill()
    {
        var v = Math.Clamp(Value, 0, 1);
        _fill.Width = ActualWidth * v;
        var key = v >= 0.98 ? "DkLiveBrush" : v >= 0.8 ? "DkWarningBrush" : "DkSuccessBrush";
        _fill.Background = LayoutManager.Brush(key);
    }
}
