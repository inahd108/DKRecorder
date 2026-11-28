using DKRecorder.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;

namespace DKRecorder.Views;

/// <summary>A capturable top-level window, as listed by the engine's capture.sources.</summary>
public sealed record WindowChoice(long Id, string Title, string Process, string Size);

/// <summary>Lists capturable windows and completes with the chosen one (or null if cancelled).</summary>
public sealed partial class WindowPickerOverlay : UserControl
{
    private readonly TaskCompletionSource<WindowChoice?> _result = new();

    public WindowPickerOverlay()
    {
        InitializeComponent();
        Loaded += async (_, _) => await LoadAsync();
    }

    public Task<WindowChoice?> Result => _result.Task;

    public void Cancel() => _result.TrySetResult(null);

    private async Task LoadAsync()
    {
        try
        {
            var sources = await App.State.Engine.InvokeAsync("capture.sources");
            var choices = new List<WindowChoice>();
            foreach (var w in sources.GetProperty("windows").EnumerateArray())
            {
                var process = w.GetProperty("process").GetString() ?? "";
                choices.Add(new WindowChoice(
                    w.GetProperty("id").GetInt64(),
                    w.GetProperty("title").GetString() ?? "Untitled",
                    process.Length > 0 ? process : "Unknown app",
                    $"{w.GetProperty("width").GetInt32()}×{w.GetProperty("height").GetInt32()}"));
            }
            List.ItemsSource = choices;
            Status.Visibility = choices.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
            Status.Text = "No windows to capture. Open the app you want to record, then try again.";
        }
        catch (Exception ex) when (ex is EngineException or IOException or TimeoutException or InvalidOperationException)
        {
            Status.Text = "Couldn't list windows. The engine didn't respond.";
            AppLog.Warn($"capture.sources failed: {ex.Message}");
        }
    }

    private void OnPick(object sender, RoutedEventArgs e)
    {
        if (sender is Button { Tag: WindowChoice choice })
        {
            _result.TrySetResult(choice);
        }
    }

    private void OnCancel(object sender, RoutedEventArgs e) => Cancel();
    private void OnScrimTapped(object sender, TappedRoutedEventArgs e) => Cancel();
}
