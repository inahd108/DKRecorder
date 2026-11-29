using System.Diagnostics;
using System.Runtime.InteropServices;
using DKRecorder.Services;
using Microsoft.UI.Xaml;

namespace DKRecorder;

public partial class App : Application
{
    // One DKRecorder window per Windows session: the engine serves one window at a time, so a second
    // copy could only ever say "Engine unavailable". Held for the app's lifetime.
    private static Mutex? _singleInstance;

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
        AppLog.Info($"DKRecorder starting: {Environment.ProcessPath} (pid {Environment.ProcessId})");
        _singleInstance = new Mutex(initiallyOwned: true, @"Local\DKRecorder.UI.SingleInstance", out var first);
        if (!first)
        {
            AppLog.Info("DKRecorder is already open; bringing that window to the front");
            Native.ShowExistingWindow();
            Exit();
            return;
        }
        UiSettings.Load();
        State.LoadPreferences();
        Window = new MainWindow(UiSettings.Current.Layout);
        Window.Activate();
        State.Start();
    }
}

internal static partial class Native
{
    private const int SwRestore = 9;

    [LibraryImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static partial bool SetForegroundWindow(IntPtr hwnd);

    [LibraryImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static partial bool ShowWindow(IntPtr hwnd, int command);

    [LibraryImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static partial bool IsIconic(IntPtr hwnd);

    /// <summary>Restores and focuses the window of the DKRecorder that's already running.</summary>
    public static void ShowExistingWindow()
    {
        using var self = Process.GetCurrentProcess();
        foreach (var other in Process.GetProcessesByName(self.ProcessName))
        {
            using (other)
            {
                if (other.Id == self.Id || other.SessionId != self.SessionId || other.MainWindowHandle == IntPtr.Zero)
                {
                    continue;
                }
                if (IsIconic(other.MainWindowHandle))
                {
                    ShowWindow(other.MainWindowHandle, SwRestore);
                }
                SetForegroundWindow(other.MainWindowHandle);
                return;
            }
        }
    }
}
