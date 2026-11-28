namespace DKRecorder.Services;

/// <summary>A recording or clip on disk.</summary>
public sealed record RecordingItem(string Name, string Meta, string Path, DateTime Modified);

/// <summary>Recordings live in Videos\DKRecorder. Scans it and reports free space on its drive.</summary>
public static class Library
{
    private static readonly string[] Extensions = [".mp4", ".mkv", ".mov"];

    public static string Folder { get; } = System.IO.Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.MyVideos), "DKRecorder");

    public static IReadOnlyList<RecordingItem> Scan()
    {
        if (!Directory.Exists(Folder))
        {
            return [];
        }
        try
        {
            return new DirectoryInfo(Folder)
                .EnumerateFiles("*", SearchOption.TopDirectoryOnly)
                .Where(f => Extensions.Contains(f.Extension, StringComparer.OrdinalIgnoreCase))
                .OrderByDescending(f => f.LastWriteTime)
                .Select(f => new RecordingItem(
                    System.IO.Path.GetFileNameWithoutExtension(f.Name),
                    $"{FriendlyDate(f.LastWriteTime)} · {FriendlySize(f.Length)}",
                    f.FullName,
                    f.LastWriteTime))
                .ToList();
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            AppLog.Warn($"Library scan failed: {ex.Message}");
            return [];
        }
    }

    /// <summary>Free bytes and total bytes of the drive holding the library folder.</summary>
    public static (long Free, long Total) DriveSpace()
    {
        try
        {
            var root = System.IO.Path.GetPathRoot(Folder);
            if (root is null)
            {
                return (0, 0);
            }
            var drive = new DriveInfo(root);
            return (drive.AvailableFreeSpace, drive.TotalSize);
        }
        catch (Exception ex) when (ex is IOException or ArgumentException or UnauthorizedAccessException)
        {
            return (0, 0);
        }
    }

    public static string FriendlySize(long bytes) => bytes switch
    {
        >= 1L << 40 => $"{bytes / (double)(1L << 40):0.#} TB",
        >= 1L << 30 => $"{bytes / (double)(1L << 30):0.#} GB",
        >= 1L << 20 => $"{bytes / (double)(1L << 20):0} MB",
        _ => $"{Math.Max(1, bytes / 1024)} KB",
    };

    private static string FriendlyDate(DateTime when)
    {
        var days = (DateTime.Today - when.Date).TotalDays;
        return days switch
        {
            < 1 => $"Today {when:HH:mm}",
            < 2 => "Yesterday",
            < 7 => when.ToString("dddd"),
            _ => when.ToString("d MMM yyyy"),
        };
    }
}
