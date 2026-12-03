using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.Json;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Threading;
using static AtlasRecomp.I18n;
using static AtlasRecomp.Ui;

namespace AtlasRecomp;

/// <summary>
/// Missing Python modules (lz4, numpy, ...): launcher/deps.py knows the list; the window offers to install the
/// missing ones with pip, at the start and whenever something fails with "No module named ...".
/// </summary>
public partial class MainWindow
{
    string VenvPython => Path.Combine(Repo, ".venv", "Scripts", "python.exe");
    bool depsDialogOpen;

    ProcessStartInfo DepsPsi(bool install)
    {
        var psi = new ProcessStartInfo(VenvPython)
        {
            WorkingDirectory = Repo, UseShellExecute = false, CreateNoWindow = true,
            RedirectStandardOutput = true, RedirectStandardError = true,
            StandardOutputEncoding = new UTF8Encoding(false), StandardErrorEncoding = new UTF8Encoding(false),
        };
        psi.ArgumentList.Add("-u");
        psi.ArgumentList.Add(Path.Combine(Repo, "launcher", "deps.py"));
        if (install) psi.ArgumentList.Add("--install");
        psi.Environment["PYTHONIOENCODING"] = "utf-8";
        return psi;
    }

    /// <summary>The pip packages that are missing (empty when all are there or the check cannot run).</summary>
    public async Task<List<string>> MissingModules()
    {
        if (!File.Exists(VenvPython)) return [];
        try
        {
            using var p = Process.Start(DepsPsi(false))!;
            var output = await p.StandardOutput.ReadToEndAsync();
            await p.WaitForExitAsync();
            var line = output.Split('\n').Select(l => l.Trim()).LastOrDefault(l => l.StartsWith('[')) ?? "[]";
            return JsonSerializer.Deserialize<List<string>>(line) ?? [];
        }
        catch { return []; }
    }

    static bool IsModuleError(string text) =>
        text.Contains("No module named", StringComparison.Ordinal) || text.Contains("ModuleNotFoundError", StringComparison.Ordinal);

    /// <summary>After an error: when it is a missing module and deps.py knows what is missing, offer to install it.
    /// True when they were installed.</summary>
    public async Task<bool> OfferModulesAfter(string error)
    {
        if (!IsModuleError(error) || depsDialogOpen) return false;
        var miss = await MissingModules();
        return miss.Count > 0 && await OfferModules(miss, true);
    }

    /// <summary>Starts the launcher again (after modules were installed while the backend could not run).</summary>
    void Restart()
    {
        var exe = Environment.ProcessPath;
        if (exe == null) return;
        var psi = new ProcessStartInfo(exe) { UseShellExecute = false, WorkingDirectory = Environment.CurrentDirectory };
        psi.Environment["ATLAS_RESTART"] = "1";     // Program.cs waits for this window's lock instead of quitting
        Process.Start(psi);
        Close();
    }

    /// <summary>The dialog: what is missing, and an Install button that runs pip with its output shown live.</summary>
    public Task<bool> OfferModules(List<string> pkgs, bool afterError)
    {
        var done = new TaskCompletionSource<bool>();
        depsDialogOpen = true;
        var body = Modal(640);
        body.Children.Add(Text(T("Python modules missing"), "h2"));
        body.Children.Add(Text(afterError
            ? T("That failed because Python modules are missing. Install them now?")
            : T("Atlas Recomp needs these Python modules, and they are not installed yet:")));
        var tags = new WrapPanel();
        foreach (var p in pkgs)
        {
            var t = Tag(p, "warn");
            t.Margin = new Thickness(0, 0, 6, 6);
            tags.Children.Add(t);
        }
        body.Children.Add(tags);
        body.Children.Add(Text(T("They come from PyPI (pip) and go into the project's own Python environment (.venv); nothing else on the PC changes."), "muted", "small"));

        var log = new SelectableTextBlock { FontFamily = new FontFamily("Cascadia Mono, Consolas, monospace"), FontSize = 12, TextWrapping = TextWrapping.Wrap };
        var logScroll = new ScrollViewer { Content = log, Height = 190, IsVisible = false };
        var logBox = new Border { Background = new SolidColorBrush(Color.Parse("#55000000")), CornerRadius = new CornerRadius(10), Padding = new Thickness(10, 8), Child = logScroll, IsVisible = false };
        body.Children.Add(logBox);
        var status = Text("", "muted");
        body.Children.Add(status);

        Button? install = null, later = null;
        bool installed = false;
        ModalClosed = () =>                         // closed by any way (button, ✕, a click beside it): report
        {
            depsDialogOpen = false;
            done.TrySetResult(installed);
        };
        later = Btn(T("Later"), "link", CloseModal);
        install = Btn(T("Install"), "gold", async () =>
        {
            install!.IsEnabled = false;
            later!.IsEnabled = false;
            logBox.IsVisible = logScroll.IsVisible = true;
            status.Text = "⏳ " + T("Installing…");
            var lines = new List<string>();
            void Add(string? l)
            {
                if (l == null) return;
                Dispatcher.UIThread.Post(() =>
                {
                    lines.Add(l);
                    if (lines.Count > 300) lines.RemoveAt(0);
                    log.Text = string.Join("\n", lines);
                    logScroll.ScrollToEnd();
                });
            }
            int code;
            try
            {
                using var p = Process.Start(DepsPsi(true))!;
                p.OutputDataReceived += (_, e) => Add(e.Data);
                p.ErrorDataReceived += (_, e) => Add(e.Data);
                p.BeginOutputReadLine();
                p.BeginErrorReadLine();
                await p.WaitForExitAsync();
                code = p.ExitCode;
            }
            catch (Exception e)
            {
                Add(e.Message);
                code = -1;
            }
            await Task.Delay(200);
            var left = await MissingModules();
            if (code == 0 && left.Count == 0)
            {
                status.Text = "✓ " + T("Installed. Everything is there now.");
                status.Classes.Set("good", true);
                Toast(T("Python modules installed"));
                installed = true;
                later.Content = T("Continue");
                later.IsEnabled = true;
                install.IsVisible = false;
            }
            else
            {
                status.Text = T("Not everything could be installed (is the internet reachable?). Still missing: {0}", string.Join(", ", left.Count > 0 ? left : pkgs));
                status.Classes.Set("bad", true);
                install.Content = T("Try again");
                install.IsEnabled = later.IsEnabled = true;
            }
        });
        var row = H(8, later, install);
        row.HorizontalAlignment = HorizontalAlignment.Right;
        body.Children.Add(row);
        return done.Task;
    }
}
