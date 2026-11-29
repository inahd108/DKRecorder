using System.Diagnostics;

namespace DKRecorder.Services;

/// <summary>Finds and launches dkengine.exe.</summary>
internal static class EngineLocator
{
    public const string ExeName = "dkengine.exe";

    /// <summary>
    /// Search order: next to the UI (installed layout), DKRECORDER_ENGINE, then a dev build in the repo
    /// (build\debug or build\release, whichever is newer).
    /// </summary>
    public static string? Find()
    {
        var local = Path.Combine(AppContext.BaseDirectory, ExeName);
        if (File.Exists(local))
        {
            return local;
        }

        var env = Environment.GetEnvironmentVariable("DKRECORDER_ENGINE");
        if (!string.IsNullOrEmpty(env) && File.Exists(env))
        {
            return env;
        }

        for (var dir = new DirectoryInfo(AppContext.BaseDirectory); dir is not null; dir = dir.Parent)
        {
            if (!File.Exists(Path.Combine(dir.FullName, "CMakePresets.json")))
            {
                continue;
            }
            return new[] { "debug", "release" }
                .Select(preset => new FileInfo(Path.Combine(dir.FullName, "build", preset, "engine", ExeName)))
                .Where(f => f.Exists)
                .OrderByDescending(f => f.LastWriteTimeUtc)
                .Select(f => f.FullName)
                .FirstOrDefault();
        }
        return null;
    }

    public static void Launch()
    {
        var path = Find() ?? throw new FileNotFoundException(
            "The engine (dkengine.exe) wasn't found. Build it with scripts\\build.ps1 or set DKRECORDER_ENGINE.");
        AppLog.Info($"Launching engine: {path}");
        // ShellExecute, so the engine inherits no handles from the UI and outlives it cleanly.
        Process.Start(new ProcessStartInfo(path)
        {
            UseShellExecute = true,
            WorkingDirectory = Path.GetDirectoryName(path)!,
        });
    }

    /// <summary>
    /// Ends engines in this Windows session that are running but didn't accept a connection: frozen by a
    /// GPU driver hang or a bug. A new engine can't start while one holds the single-instance lock, so
    /// without this the UI would wait on it forever. Returns how many were ended.
    /// </summary>
    public static int EndUnresponsive()
    {
        var session = Process.GetCurrentProcess().SessionId;
        var ended = 0;
        foreach (var engine in Process.GetProcessesByName(Path.GetFileNameWithoutExtension(ExeName)))
        {
            using (engine)
            {
                try
                {
                    if (engine.SessionId != session)
                    {
                        continue;
                    }
                    AppLog.Warn($"Ending unresponsive engine (pid {engine.Id}, running since {engine.StartTime:HH:mm:ss})");
                    engine.Kill();
                    engine.WaitForExit(5000);
                    ended++;
                }
                catch (Exception ex) when (ex is InvalidOperationException or System.ComponentModel.Win32Exception)
                {
                    // Already exited, or not ours to end.
                }
            }
        }
        return ended;
    }
}
