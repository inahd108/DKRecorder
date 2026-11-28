using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Media;

namespace DKRecorder.Services;

/// <summary>The three interchangeable workspace layouts. Each brings its own skin.</summary>
public enum UiLayout
{
    Studio,
    Focus,
    Console,
}

/// <summary>
/// Swaps the active skin. The skin dictionary goes first and the shared control dictionary is reloaded
/// after it, so every {ThemeResource} in the controls resolves against the new skin. Views are recreated
/// after a swap rather than updated in place.
/// </summary>
public static class LayoutManager
{
    private static ResourceDictionary? _skin;
    private static ResourceDictionary? _controls;

    public static UiLayout Current { get; private set; } = UiLayout.Studio;

    public static void Apply(UiLayout layout)
    {
        var merged = Application.Current.Resources.MergedDictionaries;
        if (_controls is not null)
        {
            merged.Remove(_controls);
        }
        if (_skin is not null)
        {
            merged.Remove(_skin);
        }

        _skin = new ResourceDictionary { Source = new Uri($"ms-appx:///Themes/Skins/{layout}.xaml") };
        _controls = new ResourceDictionary { Source = new Uri("ms-appx:///Themes/Controls.xaml") };
        merged.Add(_skin);
        merged.Add(_controls);
        Current = layout;
    }

    public static Brush Brush(string key) => (Brush)Application.Current.Resources[key];

    public static Windows.UI.Color Color(string key) => ((SolidColorBrush)Brush(key)).Color;

    public static UiLayout Next(UiLayout layout) => (UiLayout)(((int)layout + 1) % 3);

    public static string DisplayName(UiLayout layout) => layout switch
    {
        UiLayout.Studio => "Studio",
        UiLayout.Focus => "Focus",
        _ => "Console",
    };
}
