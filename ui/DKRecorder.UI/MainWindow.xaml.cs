using DKRecorder.Interop;
using DKRecorder.Services;
using DKRecorder.Views;
using DKRecorder.Views.Layouts;
using Microsoft.UI;
using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using Windows.Graphics;
using Windows.System;

namespace DKRecorder;

/// <summary>
/// Hosts one of the three workspace layouts, the settings overlay and toasts. Switching layout swaps
/// the skin and rebuilds the content. The engine connection and state live in App and survive it.
/// </summary>
public sealed partial class MainWindow : Window
{
    private const int MaxToasts = 3;

    public MainWindow(UiLayout layout)
    {
        InitializeComponent();
        ExtendsContentIntoTitleBar = true;
        AppWindow.TitleBar.PreferredHeightOption = TitleBarHeightOption.Tall;
        PlaceWindow();
        AddShortcuts();
        ShowLayout(layout);
    }

    /// <summary>Swaps the skin and rebuilds the workspace. Remembered for the next launch.</summary>
    public void ShowLayout(UiLayout layout, bool reopenSettings = false)
    {
        CloseSettings();
        LayoutManager.Apply(layout);
        Root.Background = LayoutManager.Brush("DkBgBrush");

        FrameworkElement view = layout switch
        {
            UiLayout.Studio => new StudioLayout(),
            UiLayout.Focus => new FocusLayout(),
            _ => new ConsoleLayout(),
        };
        LayoutHost.Content = view;
        SetTitleBar(((ILayoutView)view).DragRegion);
        ApplyCaptionColors();

        UiSettings.Current.Layout = layout;
        UiSettings.Save();
        AppLog.Info($"Layout: {layout}");

        if (reopenSettings)
        {
            OpenSettings();
        }
    }

    public void OpenSettings()
    {
        CloseSettings();
        var overlay = new SettingsOverlay();
        overlay.CloseRequested += (_, _) => CloseSettings();
        OverlayHost.Children.Add(overlay);
    }

    /// <summary>Plays a recording with trim controls, over the current layout.</summary>
    public void OpenClip(string path)
    {
        CloseSettings();
        var view = new Views.ClipView(path);
        view.CloseRequested += (_, _) =>
        {
            view.Release();
            OverlayHost.Children.Remove(view);
        };
        OverlayHost.Children.Add(view);
    }

    public void CloseSettings()
    {
        foreach (var child in OverlayHost.Children)
        {
            (child as WindowPickerOverlay)?.Cancel();
        }
        OverlayHost.Children.Clear();
    }

    /// <summary>Shows the window picker over the current layout. Null if cancelled.</summary>
    public async Task<WindowChoice?> PickWindowAsync()
    {
        CloseSettings();
        var picker = new WindowPickerOverlay();
        OverlayHost.Children.Add(picker);
        try
        {
            return await picker.Result;
        }
        finally
        {
            OverlayHost.Children.Remove(picker);
        }
    }

    /// <summary>Shows a short message at the bottom of the window for 3.5 seconds.</summary>
    public void Notify(string message)
    {
        while (ToastHost.Children.Count >= MaxToasts)
        {
            ToastHost.Children.RemoveAt(0);
        }
        var toast = new Border
        {
            Background = LayoutManager.Brush("DkSurfaceBrush"),
            BorderBrush = LayoutManager.Brush("DkBorderStrongBrush"),
            BorderThickness = new Thickness(1),
            CornerRadius = new CornerRadius(10),
            Padding = new Thickness(16, 10, 16, 10),
            Child = new TextBlock
            {
                Text = message,
                Foreground = LayoutManager.Brush("DkTextBrush"),
                FontFamily = (FontFamily)Application.Current.Resources["DkUiFont"],
                FontSize = 13,
            },
        };
        ToastHost.Children.Add(toast);

        var timer = DispatcherQueue.CreateTimer();
        timer.Interval = TimeSpan.FromSeconds(3.5);
        timer.IsRepeating = false;
        timer.Tick += (t, _) =>
        {
            ToastHost.Children.Remove(toast);
            t.Stop();
        };
        timer.Start();
    }

    private void AddShortcuts()
    {
        void Add(VirtualKey key, VirtualKeyModifiers modifiers, Action action)
        {
            var accelerator = new KeyboardAccelerator { Key = key, Modifiers = modifiers };
            accelerator.Invoked += (_, args) =>
            {
                action();
                args.Handled = true;
            };
            Root.KeyboardAccelerators.Add(accelerator);
        }

        Add(VirtualKey.L, VirtualKeyModifiers.Control | VirtualKeyModifiers.Shift,
            () => ShowLayout(LayoutManager.Next(LayoutManager.Current)));
        Add((VirtualKey)188, VirtualKeyModifiers.Control, OpenSettings); // Ctrl+,
        Add(VirtualKey.Escape, VirtualKeyModifiers.None, CloseSettings);
        Root.KeyboardAcceleratorPlacementMode = KeyboardAcceleratorPlacementMode.Hidden;
    }

    /// <summary>System caption buttons are kept, recolored to the skin.</summary>
    private void ApplyCaptionColors()
    {
        var bar = AppWindow.TitleBar;
        bar.ButtonBackgroundColor = Colors.Transparent;
        bar.ButtonInactiveBackgroundColor = Colors.Transparent;
        bar.ButtonForegroundColor = LayoutManager.Color("DkTextSecondaryBrush");
        bar.ButtonInactiveForegroundColor = LayoutManager.Color("DkTextMutedBrush");
        bar.ButtonHoverBackgroundColor = LayoutManager.Color("DkSurfaceHoverBrush");
        bar.ButtonHoverForegroundColor = LayoutManager.Color("DkTextBrush");
        bar.ButtonPressedBackgroundColor = LayoutManager.Color("DkSegmentSelectedBrush");
        bar.ButtonPressedForegroundColor = LayoutManager.Color("DkTextBrush");
    }

    /// <summary>
    /// Opens at 1440x900 DIPs, shrunk to 92% of the monitor's work area if needed, and centered.
    /// AppWindow works in physical pixels.
    /// </summary>
    private void PlaceWindow()
    {
        var hwnd = WinRT.Interop.WindowNative.GetWindowHandle(this);
        var scale = NativeMethods.GetDpiForWindow(hwnd) / 96.0;
        var work = DisplayArea.GetFromWindowId(AppWindow.Id, DisplayAreaFallback.Primary).WorkArea;

        var width = Math.Min((int)(1440 * scale), (int)(work.Width * 0.92));
        var height = Math.Min((int)(900 * scale), (int)(work.Height * 0.92));
        AppWindow.MoveAndResize(new RectInt32(
            work.X + (work.Width - width) / 2, work.Y + (work.Height - height) / 2, width, height));

        if (AppWindow.Presenter is OverlappedPresenter presenter)
        {
            presenter.PreferredMinimumWidth = Math.Min((int)(1100 * scale), width);
            presenter.PreferredMinimumHeight = Math.Min((int)(680 * scale), height);
        }
    }
}
