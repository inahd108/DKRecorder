using System.Diagnostics;

namespace DKRecorder.Services;

/// <summary>Tiny append-only log at %LOCALAPPDATA%\DKRecorder\logs\ui.log (next to engine.log).</summary>
public static class AppLog
{
    private static readonly object Gate = new();

    public static string Directory { get; } = Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "DKRecorder", "logs");

    private static readonly string FilePath = Path.Combine(Directory, "ui.log");

    public static void Info(string message) => Write("info", message);
    public static void Warn(string message) => Write("warn", message);
    public static void Error(string message) => Write("error", message);

    private static void Write(string level, string message)
    {
        var line = $"{DateTime.Now:yyyy-MM-dd HH:mm:ss.fff} [{level}] {message}";
        Debug.WriteLine(line);
        try
        {
            lock (Gate)
            {
                System.IO.Directory.CreateDirectory(Directory);
                File.AppendAllText(FilePath, line + Environment.NewLine);
            }
        }
        catch (IOException)
        {
            // Logging must never take the UI down.
        }
        catch (UnauthorizedAccessException)
        {
        }
    }
}
