using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Windows.Foundation;

namespace DKRecorder.Controls;

/// <summary>Lays out its children at a fixed aspect ratio (default 16:9), centered in the available space.</summary>
public sealed partial class AspectRatioPanel : Panel
{
    public static readonly DependencyProperty RatioProperty = DependencyProperty.Register(
        nameof(Ratio), typeof(double), typeof(AspectRatioPanel),
        new PropertyMetadata(16.0 / 9.0, (d, _) => ((AspectRatioPanel)d).InvalidateMeasure()));

    public double Ratio
    {
        get => (double)GetValue(RatioProperty);
        set => SetValue(RatioProperty, value);
    }

    protected override Size MeasureOverride(Size availableSize)
    {
        var size = Fit(availableSize);
        foreach (var child in Children)
        {
            child.Measure(size);
        }
        return size;
    }

    protected override Size ArrangeOverride(Size finalSize)
    {
        var size = Fit(finalSize);
        var origin = new Point((finalSize.Width - size.Width) / 2, (finalSize.Height - size.Height) / 2);
        foreach (var child in Children)
        {
            child.Arrange(new Rect(origin, size));
        }
        return finalSize;
    }

    private Size Fit(Size available)
    {
        var ratio = Ratio > 0 ? Ratio : 16.0 / 9.0;
        var w = available.Width;
        var h = available.Height;
        if (double.IsInfinity(w) && double.IsInfinity(h))
        {
            return new Size(640, 640 / ratio);
        }
        if (double.IsInfinity(h))
        {
            return new Size(w, w / ratio);
        }
        if (double.IsInfinity(w))
        {
            return new Size(h * ratio, h);
        }
        return w / h > ratio ? new Size(h * ratio, h) : new Size(w, w / ratio);
    }
}
