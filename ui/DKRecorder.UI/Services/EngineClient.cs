using System.Collections.Concurrent;
using System.Diagnostics;
using System.IO.Pipes;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace DKRecorder.Services;

/// <summary>An error response from the engine (JSON-RPC style codes).</summary>
public sealed class EngineException(int code, string message) : Exception(message)
{
    public const int MethodNotFound = -32601;
    public const int Unavailable = -32001;

    public int Code { get; } = code;

    /// <summary>The engine doesn't implement this method yet (feature not built).</summary>
    public bool IsNotImplemented => Code == MethodNotFound;
}

/// <summary>
/// Client for the engine's named-pipe protocol: newline-delimited JSON requests with ids, responses, and
/// unsolicited events. See protocol/README.md. Events and connection changes are raised on a background
/// thread, so marshal to the UI thread before touching XAML.
/// </summary>
public sealed class EngineClient : IAsyncDisposable
{
    private static readonly UTF8Encoding Utf8NoBom = new(encoderShouldEmitUTF8Identifier: false);

    private readonly SemaphoreSlim _writeLock = new(1, 1);
    private readonly SemaphoreSlim _connectLock = new(1, 1);
    private readonly ConcurrentDictionary<long, TaskCompletionSource<JsonElement>> _pending = new();
    private volatile NamedPipeClientStream? _pipe;
    private volatile StreamWriter? _writer;
    private CancellationTokenSource? _readCts;
    private long _nextId;

    public event Action<bool>? ConnectionChanged;
    public event Action<string, JsonElement>? EventReceived;

    public bool IsConnected => _pipe?.IsConnected == true;

    /// <summary>Matches the engine's per-session pipe name (dkrecorder-engine-SESSIONID).</summary>
    public static string PipeName { get; } = $"dkrecorder-engine-{Process.GetCurrentProcess().SessionId}";

    /// <summary>Connects to the engine, launching it first if it isn't running.</summary>
    public async Task ConnectAsync(bool launchIfMissing, CancellationToken ct)
    {
        await _connectLock.WaitAsync(ct);
        try
        {
            if (IsConnected)
            {
                return;
            }

            var launched = false;
            var elapsed = Stopwatch.StartNew();
            while (true)
            {
                ct.ThrowIfCancellationRequested();
                var pipe = new NamedPipeClientStream(".", PipeName, PipeDirection.InOut, PipeOptions.Asynchronous);
                try
                {
                    await pipe.ConnectAsync(400, ct);
                    Attach(pipe);
                    return;
                }
                catch (Exception ex) when (ex is TimeoutException or IOException)
                {
                    await pipe.DisposeAsync();
                }

                if (launchIfMissing && !launched)
                {
                    EngineLocator.Launch();
                    launched = true;
                }
                if (elapsed.Elapsed > TimeSpan.FromSeconds(10))
                {
                    throw new TimeoutException("The engine didn't respond within 10 seconds.");
                }
                await Task.Delay(200, ct);
            }
        }
        finally
        {
            _connectLock.Release();
        }
    }

    /// <summary>Sends a request and awaits its result. Throws <see cref="EngineException"/> on engine errors.</summary>
    public async Task<JsonElement> InvokeAsync(string method, JsonObject? parameters = null,
        CancellationToken ct = default, TimeSpan? timeout = null)
    {
        var writer = _writer ?? throw new InvalidOperationException("Not connected to the engine.");
        var id = Interlocked.Increment(ref _nextId);
        var tcs = new TaskCompletionSource<JsonElement>(TaskCreationOptions.RunContinuationsAsynchronously);
        _pending[id] = tcs;

        var message = new JsonObject { ["id"] = id, ["method"] = method };
        if (parameters is not null)
        {
            message["params"] = parameters;
        }

        await _writeLock.WaitAsync(ct);
        try
        {
            await writer.WriteLineAsync(message.ToJsonString().AsMemory(), ct);
            await writer.FlushAsync(ct);
        }
        catch
        {
            _pending.TryRemove(id, out _);
            throw;
        }
        finally
        {
            _writeLock.Release();
        }

        using var timeoutCts = CancellationTokenSource.CreateLinkedTokenSource(ct);
        timeoutCts.CancelAfter(timeout ?? TimeSpan.FromSeconds(10));
        using var registration = timeoutCts.Token.Register(() =>
        {
            if (_pending.TryRemove(id, out var pending))
            {
                pending.TrySetException(new TimeoutException($"The engine didn't answer '{method}'."));
            }
        });
        return await tcs.Task;
    }

    public async ValueTask DisposeAsync()
    {
        _readCts?.Cancel();
        if (_pipe is { } pipe)
        {
            await pipe.DisposeAsync();
        }
    }

    private void Attach(NamedPipeClientStream pipe)
    {
        _writer = new StreamWriter(pipe, Utf8NoBom, 64 * 1024, leaveOpen: true) { NewLine = "\n" };
        _pipe = pipe;
        _readCts = new CancellationTokenSource();
        var token = _readCts.Token;
        _ = Task.Run(() => ReadLoopAsync(pipe, token));
        AppLog.Info("Connected to engine");
        ConnectionChanged?.Invoke(true);
    }

    private async Task ReadLoopAsync(NamedPipeClientStream pipe, CancellationToken ct)
    {
        try
        {
            using var reader = new StreamReader(pipe, Utf8NoBom, false, 64 * 1024, leaveOpen: true);
            while (!ct.IsCancellationRequested)
            {
                var line = await reader.ReadLineAsync(ct);
                if (line is null)
                {
                    break; // engine closed the pipe
                }
                if (line.Length > 0)
                {
                    Dispatch(line);
                }
            }
        }
        catch (Exception ex) when (ex is OperationCanceledException or IOException or ObjectDisposedException)
        {
        }
        finally
        {
            OnDisconnected(pipe);
        }
    }

    private void Dispatch(string line)
    {
        JsonDocument doc;
        try
        {
            doc = JsonDocument.Parse(line);
        }
        catch (JsonException ex)
        {
            AppLog.Warn($"Ignoring malformed engine message: {ex.Message}");
            return;
        }

        using (doc)
        {
            var root = doc.RootElement;
            if (root.TryGetProperty("event", out var name) && name.ValueKind == JsonValueKind.String)
            {
                var data = root.TryGetProperty("data", out var d) ? d.Clone() : default;
                EventReceived?.Invoke(name.GetString()!, data);
                return;
            }

            if (!root.TryGetProperty("id", out var idElement) || idElement.ValueKind != JsonValueKind.Number ||
                !_pending.TryRemove(idElement.GetInt64(), out var tcs))
            {
                if (root.TryGetProperty("error", out var orphan))
                {
                    AppLog.Warn($"Engine error without a matching request: {orphan}");
                }
                return;
            }

            if (root.TryGetProperty("error", out var error))
            {
                var code = error.TryGetProperty("code", out var c) && c.TryGetInt32(out var ci) ? ci : 0;
                var text = error.TryGetProperty("message", out var m) ? m.GetString() ?? "" : "";
                tcs.TrySetException(new EngineException(code, text));
            }
            else
            {
                tcs.TrySetResult(root.TryGetProperty("result", out var r) ? r.Clone() : default);
            }
        }
    }

    private void OnDisconnected(NamedPipeClientStream pipe)
    {
        if (!ReferenceEquals(_pipe, pipe))
        {
            return;
        }
        _pipe = null;
        _writer = null;
        try
        {
            pipe.Dispose();
        }
        catch (IOException)
        {
        }

        foreach (var id in _pending.Keys)
        {
            if (_pending.TryRemove(id, out var tcs))
            {
                tcs.TrySetException(new IOException("The engine disconnected."));
            }
        }
        AppLog.Info("Disconnected from engine");
        ConnectionChanged?.Invoke(false);
    }
}
