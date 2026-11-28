using DKRecorder.Services;
using Microsoft.UI.Xaml;

namespace DKRecorder;

public partial class App : Application
{
    public static EngineClient Engine { get; } = new();
    public static AppState State { get; } = new(Engine);
    public static MainWindow? Window { get; private set; }

    public App()
    {
        InitializeComponent();
        UnhandledException += (_, e) => AppLog.Error($"Unhandled UI exception: {e.Exception}");
    }

    protected override void OnLaunched(LaunchActivatedEventArgs args)
    {
        UiSettings.Load();
        State.LoadPreferences();
        Window = new MainWindow(UiSettings.Current.Layout);
        Window.Activate();
        State.Start();
    }
}
