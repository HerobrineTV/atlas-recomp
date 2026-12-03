using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;
using static AtlasRecomp.I18n;
using static AtlasRecomp.Ui;

namespace AtlasRecomp;

public partial class MainWindow
{
    ComboBox? saveFile;
    List<string> saveFiles = new();
    Button? saveLoad, saveWrite;
    TextBlock? saveDirty;
    ContentControl saveBody = new();
    Control? saveTabs;
    string saveTab = "overview", saveFileName = "";
    JsonNode? saveTree;
    List<string> saveStrings = new();
    readonly Dictionary<string, JsonNode?> saveChanges = new();

    /// <summary>Fields of a 1.0.0 game file (checked on a real save): label, exact path.</summary>
    static readonly (string Label, string Path)[] Overview =
    [
        ("Coins", "^CoinNum$"), ("Coins total (statistics)", "^TotalCoinNum$"), ("Cap (costume)", "^CurrentCapName$"),
        ("Clothes (costume)", "^CurrentClothName$"), ("Current kingdom (no.)", "^WorldId$"), ("Current stage", "^StageName$"),
        ("Play time (internal)", "^PlayTimeTotal$"), ("Jumps", "^PlayerJumpCount$"), ("Cap throws", "^PlayerThrowCapCount$"),
        ("Extra hearts (Life-Up)", "^PlayerHitPointData/IsHaveMaxUpItem$"), ("Assist mode", "^IsKidsMode$"),
        ("Jump-rope record", "^JumpingRopeBestCount$"), ("Volleyball record", "^VolleyballBestCount$"),
        ("Ship level", "^GameProgressData/HomeLevel$"), ("Moons paid in Cap Kingdom", "^WorldInfo/0/PayShineNum$"),
    ];

    Control SavePage()
    {
        saveBody = new();
        saveFile = new ComboBox { MinWidth = 260 };
        saveLoad = Btn(T("Load save"), "gold", () => _ = SaveLoad());
        saveWrite = Btn(T("Write to game"), "glass", () => _ = SaveWrite());
        saveWrite.IsEnabled = false;
        saveDirty = Text("", "muted");
        saveDirty.VerticalAlignment = VerticalAlignment.Center;
        var bar = H(8, saveFile, saveLoad, saveWrite,
            Btn(T("Make backup"), "link", async () => { var r = await Try("save.backup"); if (r != null) Toast(T("Backup made: {0}", r.S("backup"))); }),
            Btn(T("Folder"), "link", () => OpenFolder("save")), saveDirty);
        saveTabs = Seg([("overview", "Overview"), ("all", "All values"), ("achievements", "Achievements"), ("backups", "Backups")], saveTab,
            v => { saveTab = v; RenderSave(); });
        saveBody.Content = Empty(T("Press Load save to edit the save the game uses, then Write to game. A backup is made before every write.") + "\n\n" +
                                 T("Everything happens locally. Values keep their type; the game must be closed while writing."));
        var head = V(12,
            H(12, Text(T("Save editor"), "h1"), Text(T("Coins, costumes, records and more"), "muted")),
            bar, saveTabs);
        ((StackPanel)head.Children[0]).Children[1].VerticalAlignment = VerticalAlignment.Bottom;
        head.Margin = new Thickness(0, 0, 0, 12);
        var page = new DockPanel();
        DockPanel.SetDock(head, Dock.Top);
        page.Children.Add(head);
        page.Children.Add(Card(saveBody, 14));
        return page;
    }

    async Task SaveInit()
    {
        var files = (await Try("save.files")).Arr().ToList();
        if (saveFile == null) return;
        var cur = saveFile.SelectedIndex >= 0 && saveFile.SelectedIndex < saveFiles.Count ? saveFiles[saveFile.SelectedIndex] : "";
        saveFiles = files.Select(f => f.S("name")).ToList();
        saveFile.ItemsSource = files.Count > 0
            ? files.Select(f => f.S("name") + " · " + FmtDate(f.D("mtime")) + (f["error"] != null ? " (" + T("unreadable") + ")" : "")).ToList()
            : new List<string> { T("No save yet") };
        saveFile.SelectedIndex = Math.Max(0, saveFiles.IndexOf(cur));
        saveLoad!.IsEnabled = files.Count > 0;
    }

    string CurrentSaveFile() => saveFile != null && saveFile.SelectedIndex >= 0 && saveFile.SelectedIndex < saveFiles.Count ? saveFiles[saveFile.SelectedIndex] : "";

    async Task SaveLoad()
    {
        saveFileName = CurrentSaveFile();
        if (saveFileName == "") return;
        try
        {
            var r = await B!.Call("save.tree", new { file = saveFileName });
            saveTree = r!["tree"];
            saveStrings = r.Arr("strings").Select(s => s.ToString()).ToList();
            saveChanges.Clear();
            Dirty();
            Toast(T("{0} loaded", saveFileName) + (r.B("crc_ok") ? "" : " " + T("(the checksum was wrong; it is fixed when writing)")));
            if (saveTab is "achievements" or "backups") { saveTab = "overview"; SetSeg(saveTabs, "overview"); }
            RenderSave();
        }
        catch (Exception e) { Toast(e.Message, true); }
    }

    static void SetSeg(Control? seg, string v)
    {
        if (seg is WrapPanel wp)
            foreach (var b in wp.Children.OfType<Button>()) b.Classes.Set("active", (string?)b.Tag == v);
    }

    async Task SaveWrite()
    {
        if (saveChanges.Count == 0) return;
        try
        {
            var changes = saveChanges.Select(kv => new { path = kv.Key, value = kv.Value }).ToList();
            var r = await B!.Call("save.write", new { file = saveFileName, changes });
            Toast(T("Saved. Backup: {0}", r.S("backup")));
            saveChanges.Clear();
            Dirty();
            await SaveLoad();
        }
        catch (Exception e) { Toast(e.Message, true); }
    }

    void Dirty()
    {
        saveDirty!.Text = saveChanges.Count > 0 ? T("{0} change(s) not written", saveChanges.Count) : "";
        saveWrite!.IsEnabled = saveChanges.Count > 0;
        saveWrite.Classes.Set("gold", saveChanges.Count > 0);
    }

    static void Leaves(JsonNode? n, List<JsonNode> outp)
    {
        if (n == null) return;
        if (n["children"] is JsonArray kids) foreach (var c in kids) Leaves(c, outp);
        else if (n.B("editable")) outp.Add(n);
    }

    /// <summary>The input for one value: a tick box, a list of the save's strings or a number field.</summary>
    Control ValueInput(JsonNode n, Border? rowBox)
    {
        string path = n.S("path"), type = n.S("type");
        var cur = saveChanges.TryGetValue(path, out var ch) ? ch : n["value"];
        void Changed(JsonNode? v)
        {
            saveChanges[path] = v;
            rowBox?.Classes.Set("changed", true);
            Dirty();
        }
        if (type == "bool")
        {
            var cb = new CheckBox { IsChecked = cur is JsonValue jv && jv.TryGetValue<bool>(out var b) && b };
            cb.IsCheckedChanged += (_, _) => Changed(JsonValue.Create(cb.IsChecked == true));
            return cb;
        }
        if (type == "string")
        {
            var list = saveStrings.ToList();
            var c = new ComboBox { ItemsSource = list, MinWidth = 220, MaxDropDownHeight = 360 };
            c.SelectedIndex = list.IndexOf(cur?.ToString() ?? "");
            c.SelectionChanged += (_, _) => { if (c.SelectedIndex >= 0) Changed(JsonValue.Create(list[c.SelectedIndex])); };
            return c;
        }
        var tb = new TextBox { Text = cur?.ToString() ?? "", MinWidth = 140 };
        bool isFloat = type is "float" or "double";
        tb.LostFocus += (_, _) =>
        {
            var s = (tb.Text ?? "").Trim().Replace(',', '.');
            if (s == (cur?.ToString() ?? "")) return;
            if (!double.TryParse(s, NumberStyles.Float, CultureInfo.InvariantCulture, out var num)) { Toast(T("Not a number"), true); return; }
            if (!isFloat && num != Math.Floor(num)) { Toast(T("A whole number is expected"), true); return; }
            Changed(isFloat ? JsonValue.Create(num) : JsonValue.Create((long)num));
        };
        return tb;
    }

    void RenderSave()
    {
        if (saveTab == "achievements") { _ = RenderAchievements(); return; }
        if (saveTab == "backups") { _ = RenderBackups(); return; }
        if (saveTree == null)
        {
            saveBody.Content = Empty(T("Press Load save to edit the save the game uses, then Write to game. A backup is made before every write."));
            return;
        }
        var all = new List<JsonNode>();
        Leaves(saveTree, all);
        if (saveTab == "overview")
        {
            var grid = new WrapPanel();
            var picked = new HashSet<JsonNode>();
            foreach (var (label, re) in Overview)
            {
                var n = all.FirstOrDefault(x => Regex.IsMatch(x.S("path"), re) && !picked.Contains(x));
                if (n == null) continue;
                picked.Add(n);
                var box = new Border { Width = 250, Margin = new Thickness(0, 0, 12, 12), Padding = new Thickness(12, 10), CornerRadius = new CornerRadius(12), Background = new SolidColorBrush(Color.Parse("#22FFFFFF")) };
                if (saveChanges.ContainsKey(n.S("path"))) box.Classes.Add("changed");
                var p = Text(n.S("path"), "muted", "small");
                p.TextTrimming = TextTrimming.CharacterEllipsis;
                p.TextWrapping = TextWrapping.NoWrap;
                box.Child = V(6, Text(T(label), "h3"), ValueInput(n, box), p);
                grid.Children.Add(box);
            }
            saveBody.Content = picked.Count > 0 ? Scroll(grid) : Empty(T("No known fields found; everything can be edited under All values."));
            return;
        }
        // all values: a search over path and value, the first 400 matches
        var list = new StackPanel { Spacing = 0 };
        var q = new TextBox { Watermark = T("Search a value or path (e.g. Coin, Shine, Costume)…") };
        void Draw()
        {
            var s = (q.Text ?? "").ToLowerInvariant();
            list.Children.Clear();
            var rows = all.Where(n => s == "" || n.S("path").ToLowerInvariant().Contains(s) || (n["value"]?.ToString() ?? "").ToLowerInvariant().Contains(s)).Take(400).ToList();
            foreach (var n in rows)
            {
                var g = new Grid { ColumnDefinitions = new ColumnDefinitions("*,Auto,70") };
                var box = new Border { Classes = { "row" }, Child = g };
                if (saveChanges.ContainsKey(n.S("path"))) box.Classes.Add("changed");
                var p = Text(n.S("path"));
                p.VerticalAlignment = VerticalAlignment.Center;
                g.Children.Add(p);
                var inp = ValueInput(n, box);
                Grid.SetColumn(inp, 1);
                g.Children.Add(inp);
                var t = Text(n.S("type"), "muted", "small");
                t.VerticalAlignment = VerticalAlignment.Center;
                t.Margin = new Thickness(12, 0, 0, 0);
                Grid.SetColumn(t, 2);
                g.Children.Add(t);
                list.Children.Add(box);
            }
            if (rows.Count == 400) list.Children.Add(Text(T("… only the first 400 matches; narrow the search."), "muted"));
        }
        q.TextChanged += (_, _) => Draw();
        Draw();
        var top = new Grid { ColumnDefinitions = new ColumnDefinitions("*,Auto"), Margin = new Thickness(0, 0, 0, 8) };
        top.Children.Add(q);
        var cnt = Text(T("{0} values", all.Count), "muted");
        cnt.VerticalAlignment = VerticalAlignment.Center;
        cnt.Margin = new Thickness(12, 0, 0, 0);
        Grid.SetColumn(cnt, 1);
        top.Children.Add(cnt);
        var d = new DockPanel();
        DockPanel.SetDock(top, Dock.Top);
        d.Children.Add(top);
        d.Children.Add(Scroll(list));
        saveBody.Content = d;
    }

    async Task RenderAchievements()
    {
        var file = CurrentSaveFile();
        if (file == "") { saveBody.Content = Empty(T("No save yet")); return; }
        saveBody.Content = Spinner(T("Loading…"));
        try
        {
            var list = (await B!.Call("achievements", new { file })).Arr().ToList();
            var p = V(0, Text(T("{0} of {1} unlocked in {2}. Pop-ups in the game: Settings → Game.", list.Count(a => a.D("unlocked") > 0), list.Count, file), "muted"));
            p.Children[0].Margin = new Thickness(0, 0, 0, 8);
            foreach (var a in list)
            {
                bool un = a.D("unlocked") > 0;
                var desc = a.S("description") + (a.D("target") > 1 ? $" · {a.D("progress")} / {a.D("target")}" : "");
                var g = new Grid { ColumnDefinitions = new ColumnDefinitions("*,Auto"), Opacity = un ? 1 : 0.55 };
                g.Children.Add(V(2, Text((un ? "🏆 " : "") + a.S("title"), "h3"), Text(desc, "muted", "small")));
                var dt = Text(un ? FmtDate(a.D("unlocked")) : "", "muted");
                dt.VerticalAlignment = VerticalAlignment.Center;
                Grid.SetColumn(dt, 1);
                g.Children.Add(dt);
                p.Children.Add(new Border { Classes = { "row" }, Child = g });
            }
            saveBody.Content = Scroll(p);
        }
        catch (Exception e) { saveBody.Content = Text(e.Message, "bad"); }
    }

    async Task RenderBackups()
    {
        saveBody.Content = Spinner(T("Loading…"));
        var bs = (await Try("save.backups")).Arr().ToList();
        if (bs.Count == 0) { saveBody.Content = Empty(T("No backups yet.")); return; }
        var p = V(0);
        foreach (var b in bs)
        {
            var name = b.S("name");
            var g = new Grid { ColumnDefinitions = new ColumnDefinitions("*,Auto,Auto") };
            g.Children.Add(Text(name, "h3"));
            var sz = Text(FmtSize(b.D("size")), "muted");
            sz.VerticalAlignment = VerticalAlignment.Center;
            sz.Margin = new Thickness(0, 0, 14, 0);
            Grid.SetColumn(sz, 1);
            g.Children.Add(sz);
            var rb = Btn(T("Restore"), "glass", async () =>
            {
                if (!await Confirm(T("Restore this backup? The current save is backed up first."), "Restore")) return;
                if (await Try("save.restore", new { name }) != null) Toast(T("Restored"));
            });
            Grid.SetColumn(rb, 2);
            g.Children.Add(rb);
            p.Children.Add(new Border { Classes = { "row" }, Child = g });
        }
        var folder = Btn(T("Backups…"), "link", () => OpenFolder("backups"));
        folder.HorizontalAlignment = HorizontalAlignment.Right;
        p.Children.Add(folder);
        saveBody.Content = Scroll(p);
    }
}
