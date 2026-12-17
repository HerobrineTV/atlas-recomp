using System;
using System.Linq;
using System.Text.Json.Nodes;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;
using static AtlasRecomp.I18n;
using static AtlasRecomp.Ui;

namespace AtlasRecomp;

/// <summary>
/// Updates of Atlas Recomp (launcher/updater.py: the GitHub repository's releases). At the start the window looks quietly
/// for a newer release; after an update it offers to build the game again, at once, with the folder used last time.
/// </summary>
public partial class MainWindow
{
    /// <summary>At the start, after the pages are up: the offer after an update, else a quiet look for a new release.</summary>
    async Task UpdatesAtStart()
    {
        var st = await Try("update.state");
        if (st != null && st.B("rebuild"))
        {
            await AfterUpdateOffer(st);
            return;
        }
        await SetupDialog(false);
        var info = await Quiet("update.check_start");   // off in Settings → Info: nothing is asked
        if (info != null && info.B("available") && !overlay.IsVisible)
            UpdateDialog(info);
    }

    /// <summary>A backend call whose failure is not worth a note (the quiet update check without internet).</summary>
    async Task<JsonNode?> Quiet(string method)
    {
        try { return await B!.Call(method); }
        catch { return null; }
    }

    Task AfterUpdateOffer(JsonNode st)
    {
        var body = Modal(620);
        body.Children.Add(Text(T("Atlas Recomp was updated"), "h2"));
        body.Children.Add(Text(T("Version {0} → {1}.", st.S("from"), st.S("to")), "muted"));
        var notes = st.S("notes");
        if (notes != "") body.Children.Add(NotesBox(notes));
        body.Children.Add(Text(T("The update can change the code the game is built from. Build the game again now, so it uses the new version: it takes a few minutes and only rebuilds what changed.")));
        var folder = st.S("game_files");
        if (folder != "") body.Children.Add(Text(T("Game files: {0}", folder), "muted", "small"));
        var later = Btn(T("Later"), "link", CloseModal);
        var skip = Btn(T("Not needed"), "link", async () => { await Try("update.done"); CloseModal(); });
        var go = Btn(T("Build the game again"), "gold", () => _ = SetupDialog(true, autoStart: true));
        var row = H(8, skip, later, go);
        row.HorizontalAlignment = HorizontalAlignment.Right;
        body.Children.Add(row);
        return Task.CompletedTask;
    }

    static Control NotesBox(string notes) => new Border
    {
        Background = new SolidColorBrush(Color.Parse("#33000000")), CornerRadius = new CornerRadius(10), Padding = new Thickness(12, 8),
        Child = new ScrollViewer { MaxHeight = 180, Content = new SelectableTextBlock { Text = notes.Trim(), TextWrapping = TextWrapping.Wrap, FontSize = 13 } },
    };

    /// <summary>A newer release: what is new, and a button that downloads and installs it with a bar, then restarts.</summary>
    public void UpdateDialog(JsonNode info)
    {
        var body = Modal(620);
        body.Children.Add(Text(T("Update available"), "h2"));
        body.Children.Add(Text(T("Atlas Recomp {0} is out (you have {1}).", info.S("latest"), info.S("current")), "muted"));
        var notes = info.S("notes");
        if (notes != "") body.Children.Add(NotesBox(notes));
        body.Children.Add(Text(T("Your settings, saves, mods, the Python environment and the built game stay as they are."), "muted", "small"));
        var bar = new ProgressBar { Minimum = 0, Maximum = 1, Height = 10, CornerRadius = new CornerRadius(5), IsVisible = false };
        var msg = Text("", "muted");
        body.Children.Add(bar);
        body.Children.Add(msg);
        Button? go = null;
        var later = Btn(T("Later"), "link", CloseModal);
        go = Btn(T("Update now"), "gold", async () =>
        {
            if (RunningGame())
            {
                msg.Text = T("Quit the game first.");
                return;
            }
            go!.IsEnabled = later.IsEnabled = false;
            bar.IsVisible = true;
            try
            {
                var r = await B!.CallWithProgress("update.install", null, o =>
                {
                    var args = o["args"] is JsonArray a ? a.Select(x => (object?)x?.ToString()).ToArray() : [];
                    msg.Text = T((string?)o["text"] ?? "", args);
                    if (o["frac"] is JsonNode f) bar.Value = f.GetValue<double>();
                });
                msg.Text = "✓ " + T("Installed. Atlas Recomp starts again…");
                msg.Classes.Set("good", true);
                await Task.Delay(1200);
                Restart();
            }
            catch (Exception e)
            {
                msg.Text = UpdateErr(e.Message);
                msg.Classes.Set("good", false);
                msg.Classes.Set("bad", true);
                go.IsEnabled = later.IsEnabled = true;
            }
        });
        var row = H(8, later, go);
        row.HorizontalAlignment = HorizontalAlignment.Right;
        body.Children.Add(row);
    }

    bool RunningGame() => St != null && St.B("running");

    /// <summary>Settings → Info: the version and a button that looks for a newer one.</summary>
    Control UpdateRow(string version) =>
        Row("Atlas Recomp", T("Version {0}", version), Btn(T("Check for updates"), "glass", async () =>
        {
            var info = await Try("update.check");
            if (info == null) return;
            if (info.B("available")) UpdateDialog(info);
            else Toast(info.S("error") != "" ? UpdateErr(info.S("error")) + (info.S("detail") != "" ? " (" + info.S("detail") + ")" : "")
                                             : T("Atlas Recomp is up to date ({0}).", info.S("current")));
        }));

    /// <summary>An updater error in the chosen language: its fixed text is translated, a detail in brackets at the end stays.</summary>
    static string UpdateErr(string m)
    {
        int i = m.EndsWith(')') ? m.LastIndexOf(" (", StringComparison.Ordinal) : -1;
        return i > 0 ? T(m[..i]) + m[i..] : T(m);
    }
}
