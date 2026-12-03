using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Threading;
using System.Threading.Tasks;
using Avalonia.Threading;

namespace AtlasRecomp;

/// <summary>An error the backend reported (its text is meant for the user).</summary>
public sealed class BackendError(string message) : Exception(message);

/// <summary>
/// launcher/backend.py as a child process: one JSON request per line on its stdin, one answer per line on its stdout.
/// The process lives exactly as long as this window: when the app ends, the pipe closes and the backend ends with it.
/// </summary>
public sealed class Backend : IDisposable
{
    public string Repo { get; }
    public string? StartError { get; private set; }
    public event Action<string>? Died;

    Process? proc;
    int nextId;
    readonly object writeLock = new();
    readonly ConcurrentDictionary<int, (TaskCompletionSource<JsonNode?> Done, Action<JsonObject>? Progress)> pending = new();
    readonly TaskCompletionSource<bool> ready = new(TaskCreationOptions.RunContinuationsAsynchronously);
    readonly Queue<string> errTail = new();
    bool disposing;

    public Backend(string repo) => Repo = repo;

    /// <summary>The repository folder: where launcher/backend.py is, next to the exe or above it (a dev build in bin\).</summary>
    public static string? FindRepo()
    {
        for (var d = new DirectoryInfo(AppContext.BaseDirectory); d != null; d = d.Parent)
            if (File.Exists(Path.Combine(d.FullName, "launcher", "backend.py")))
                return d.FullName;
        return null;
    }

    /// <summary>The Python of the repository's .venv (Windows: Scripts\python.exe, Linux: bin/python).</summary>
    public static string VenvPython(string repo) => OperatingSystem.IsWindows()
        ? Path.Combine(repo, ".venv", "Scripts", "python.exe")
        : Path.Combine(repo, ".venv", "bin", "python");

    public async Task<bool> StartAsync()
    {
        string py = VenvPython(Repo);
        if (!File.Exists(py))
        {
            StartError = "venv";
            return false;
        }
        var psi = new ProcessStartInfo(py)
        {
            WorkingDirectory = Repo,
            UseShellExecute = false,
            CreateNoWindow = true,
            RedirectStandardInput = true,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            StandardOutputEncoding = new UTF8Encoding(false),
            StandardErrorEncoding = new UTF8Encoding(false),
            StandardInputEncoding = new UTF8Encoding(false),
        };
        psi.ArgumentList.Add("-u");
        psi.ArgumentList.Add(Path.Combine(Repo, "launcher", "backend.py"));
        psi.Environment["PYTHONIOENCODING"] = "utf-8";
        try
        {
            proc = Process.Start(psi);
        }
        catch (Exception e)
        {
            StartError = e.Message;
            return false;
        }
        if (proc == null)
        {
            StartError = "python did not start";
            return false;
        }
        var log = Path.Combine(Repo, "launcher", "data", "backend.log");
        Directory.CreateDirectory(Path.GetDirectoryName(log)!);
        StreamWriter? logWriter = null;
        try
        {
            // shared, so another launcher (a page check, the restart after installing modules) or an editor does not block it
            var fs = new FileStream(log, FileMode.Create, FileAccess.Write, FileShare.ReadWrite | FileShare.Delete);
            logWriter = new StreamWriter(fs, new UTF8Encoding(false)) { AutoFlush = true };
        }
        catch (IOException) { }         // held by a launcher that is still open: this one runs without its own log
        new Thread(() =>
        {
            string? line;
            while ((line = proc.StandardError.ReadLine()) != null)
            {
                try { logWriter?.WriteLine(line); } catch { }
                lock (errTail)
                {
                    errTail.Enqueue(line);
                    while (errTail.Count > 12) errTail.Dequeue();
                }
            }
        }) { IsBackground = true, Name = "backend stderr" }.Start();
        new Thread(ReadLoop) { IsBackground = true, Name = "backend stdout" }.Start();

        var first = await Task.WhenAny(ready.Task, Task.Delay(TimeSpan.FromSeconds(40)));
        if (first != ready.Task || !ready.Task.Result)
        {
            StartError = "backend: " + LastErrors();
            return false;
        }
        return true;
    }

    public string LastErrors()
    {
        lock (errTail)
            return errTail.Count == 0 ? "(no output)" : string.Join("\n", errTail);
    }

    void ReadLoop()
    {
        string? line;
        while ((line = proc!.StandardOutput.ReadLine()) != null)
        {
            JsonNode? msg;
            try { msg = JsonNode.Parse(line); } catch { continue; }
            if (msg is not JsonObject o) continue;
            var ev = (string?)o["event"];
            if (ev == "ready") { ready.TrySetResult(true); continue; }
            int id = o["id"]?.GetValue<int>() ?? -1;
            if (!pending.TryGetValue(id, out var p)) continue;
            if (ev == "progress")
            {
                if (p.Progress != null) Dispatcher.UIThread.Post(() => p.Progress(o));
                continue;
            }
            pending.TryRemove(id, out _);
            if (o["error"] is JsonNode err) p.Done.TrySetException(new BackendError((string?)err ?? "error"));
            else p.Done.TrySetResult(o["result"]?.DeepClone());
        }
        // the backend ended: everything still waiting fails, and the window learns why
        ready.TrySetResult(false);
        foreach (var kv in pending)
            kv.Value.Done.TrySetException(new BackendError("The launcher's background process stopped."));
        pending.Clear();
        if (!disposing)
            Dispatcher.UIThread.Post(() => Died?.Invoke(LastErrors()));
    }

    public Task<JsonNode?> Call(string method, object? args = null, Action<string>? progress = null) =>
        CallWithProgress(method, args, progress == null ? null : o => progress((string?)o["text"] ?? ""));

    /// <summary>A call whose progress events come whole: "text", and for some jobs "frac" (0..1) and "eta" (seconds).</summary>
    public Task<JsonNode?> CallWithProgress(string method, object? args, Action<JsonObject>? progress)
    {
        if (proc == null || proc.HasExited)
            return Task.FromException<JsonNode?>(new BackendError("The launcher's background process is not running."));
        int id = Interlocked.Increment(ref nextId);
        var tcs = new TaskCompletionSource<JsonNode?>(TaskCreationOptions.RunContinuationsAsynchronously);
        pending[id] = (tcs, progress);
        var msg = new JsonObject
        {
            ["id"] = id,
            ["method"] = method,
            ["params"] = args == null ? new JsonObject() : JsonSerializer.SerializeToNode(args),
        };
        try
        {
            lock (writeLock)
            {
                proc.StandardInput.WriteLine(msg.ToJsonString());
                proc.StandardInput.Flush();
            }
        }
        catch (Exception e)
        {
            pending.TryRemove(id, out _);
            return Task.FromException<JsonNode?>(new BackendError(e.Message));
        }
        return tcs.Task;
    }

    public void Dispose()
    {
        disposing = true;
        try { proc?.StandardInput.Close(); } catch { }
        try
        {
            if (proc != null && !proc.WaitForExit(1500))
                proc.Kill();
        }
        catch { }
    }
}
