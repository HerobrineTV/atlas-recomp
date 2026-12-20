using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Threading;
using static AtlasRecomp.I18n;
using static AtlasRecomp.Ui;

namespace AtlasRecomp;

public partial class MainWindow
{
    string modsCur = "browse", modCat = "", modQuery = "", modSort = "popular";
    int modPage = 1;
    bool catsLoaded;
    Control? modsSeg;
    ContentControl modsBody = new();
    WrapPanel catChips = new();
    StackPanel modList = new() { Spacing = 10 };
    TextBlock? pageLabel;
    Button? nextBtn;
    Control? browseView, installedView, devView;
    StackPanel instList = new() { Spacing = 10 };
    TextBlock? instCount;
    StackPanel docIndex = new() { Spacing = 2 };
    StackPanel docBody = new() { Spacing = 8 };
    ScrollViewer? docScroll;
    DispatcherTimer? searchTimer;

    static readonly Dictionary<string, string> CatName = new()
    {
        ["Game files"] = "Game files", ["Skins"] = "Skins", ["Maps"] = "Levels", ["GUIs"] = "Interface", ["Sounds"] = "Sound",
        ["Audio"] = "Sound", ["Textures"] = "Textures", ["Effects"] = "Effects", ["Models"] = "Models", ["Other/Misc"] = "Other",
    };
    static string Cat(string c) => T(CatName.TryGetValue(c, out var n) ? n : c);

    Control ModsPage()
    {
        catsLoaded = false;
        modsBody = new(); catChips = new(); modList = new() { Spacing = 10 }; instList = new() { Spacing = 10 };
        docIndex = new() { Spacing = 2 }; docBody = new() { Spacing = 8 };
        modsSeg = Seg([("browse", "Browse"), ("installed", "Installed"), ("dev", "For developers")], modsCur, ModsView);
        var head = new Grid { ColumnDefinitions = new ColumnDefinitions("*,Auto"), Margin = new Thickness(0, 0, 0, 12) };
        head.Children.Add(Text(T("Mods"), "h1"));
        Grid.SetColumn(modsSeg, 1);
        modsSeg.VerticalAlignment = VerticalAlignment.Center;
        head.Children.Add(modsSeg);

        // browse
        var search = new TextBox { Watermark = T("Search…"), Width = 240 };
        search.TextChanged += (_, _) =>
        {
            searchTimer?.Stop();
            searchTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(450) };
            searchTimer.Tick += (_, _) => { searchTimer!.Stop(); modQuery = (search.Text ?? "").Trim(); modPage = 1; _ = LoadBrowse(); };
            searchTimer.Start();
        };
        var sort = Combo([("popular", "Popular"), ("new", "New"), ("updated", "Updated")], modSort, v => { modSort = v; modPage = 1; _ = LoadBrowse(); });
        sort.MinWidth = 130;
        var filter = new Grid { ColumnDefinitions = new ColumnDefinitions("*,Auto") };
        filter.Children.Add(catChips);
        var sr = H(8, search, sort);
        Grid.SetColumn(sr, 1);
        filter.Children.Add(sr);
        pageLabel = Text(T("Page {0}", 1), "muted");
        pageLabel.VerticalAlignment = VerticalAlignment.Center;
        nextBtn = Btn(T("Next ›"), "glass", () => { modPage++; _ = LoadBrowse(); });
        var pager = H(12, Btn(T("‹ Back"), "glass", () => { if (modPage > 1) { modPage--; _ = LoadBrowse(); } }), pageLabel, nextBtn);
        pager.HorizontalAlignment = HorizontalAlignment.Center;
        browseView = new DockPanel();
        var top = V(10, filter, Text(T("Mods come from GameBanana. Mods that replace game files are installed (RomFS: skins, levels, interface, sound). Switch code mods (exefs, Starlight) are converted for the PC when they are installed."), "muted", "small"));
        top.Margin = new Thickness(0, 0, 0, 10);
        DockPanel.SetDock(top, Dock.Top);
        DockPanel.SetDock(pager, Dock.Bottom);
        pager.Margin = new Thickness(0, 10, 0, 0);
        ((DockPanel)browseView).Children.Add(top);
        ((DockPanel)browseView).Children.Add(pager);
        ((DockPanel)browseView).Children.Add(Scroll(modList));

        // installed
        instCount = Text("", "muted");
        instCount.VerticalAlignment = VerticalAlignment.Center;
        var tb = new Grid { ColumnDefinitions = new ColumnDefinitions("*,Auto") };
        tb.Children.Add(instCount);
        var of = Btn(T("Open mods folder"), "glass", () => OpenFolder("mods"));
        Grid.SetColumn(of, 1);
        tb.Children.Add(of);
        var itop = V(8, tb, Text(T("Order = priority: files further down win when two mods change the same file. Changes apply at the next start."), "muted", "small"));
        itop.Margin = new Thickness(0, 0, 0, 10);
        installedView = new DockPanel();
        DockPanel.SetDock(itop, Dock.Top);
        ((DockPanel)installedView).Children.Add(itop);
        ((DockPanel)installedView).Children.Add(Scroll(instList));

        // for developers
        var dg = new Grid { ColumnDefinitions = new ColumnDefinitions("240,*") };
        var idx = Card(Scroll(docIndex), 10);
        idx.Margin = new Thickness(0, 0, 12, 0);
        dg.Children.Add(idx);
        docScroll = Scroll(docBody);
        var bodyCard = Card(docScroll, 22);
        Grid.SetColumn(bodyCard, 1);
        dg.Children.Add(bodyCard);
        devView = dg;

        var page = new DockPanel();
        DockPanel.SetDock(head, Dock.Top);
        page.Children.Add(head);
        page.Children.Add(modsBody);
        return page;
    }

    void ModsView(string v)
    {
        modsCur = v;
        if (modsSeg is WrapPanel wp)
            foreach (var b in wp.Children.OfType<Button>()) b.Classes.Set("active", (string?)b.Tag == v);
        modsBody.Content = v switch { "installed" => installedView, "dev" => devView, _ => browseView };
        if (v == "browse") { _ = LoadCats(); _ = LoadBrowse(); }
        if (v == "installed") _ = LoadInstalled();
        if (v == "dev") _ = LoadDoc("README.md");
    }

    async Task LoadCats()
    {
        if (catsLoaded) return;
        catChips.Children.Clear();
        var all = new List<(string, string)> { ("", "All") };
        try
        {
            var cats = await B!.Call("mods.categories");
            catsLoaded = true;
            all.AddRange(cats.Arr().Select(c => (c.S("id"), CatName.TryGetValue(c.S("name"), out var n) ? n : c.S("name"))));
        }
        catch { /* offline: "All" stays */ }
        catChips.Children.Clear();
        catChips.Children.Add(Seg(all, modCat, c => { modCat = c; modPage = 1; _ = LoadBrowse(); }));
    }

    async Task LoadBrowse()
    {
        modList.Children.Clear();
        modList.Children.Add(Spinner(T("Loading mods…")));
        pageLabel!.Text = T("Page {0}", modPage);
        try
        {
            var r = await B!.Call("mods.browse", new { page = modPage, cat = modCat, q = modQuery, sort = modSort });
            modList.Children.Clear();
            var items = r.Arr("items").ToList();
            if (items.Count == 0) { modList.Children.Add(Empty(T("No mods found."))); return; }
            foreach (var m in items) modList.Children.Add(ModCard(m));
            nextBtn!.IsEnabled = items.Count >= 15 || modQuery != "";
        }
        catch (Exception e)
        {
            modList.Children.Clear();
            modList.Children.Add(Empty(T("GameBanana cannot be reached.") + "\n" + e.Message));
        }
    }

    Control ModCard(JsonNode m)
    {
        int id = (int)m.D("id");
        bool codeLikely = m.S("category") == "Game files";
        var actions = new Grid { ColumnDefinitions = new ColumnDefinitions("Auto,Auto,*,Auto") };
        actions.Children.Add(Btn("ⓘ " + T("Details"), "link", () => _ = ModDetails(id, false)));
        var pg = Btn("↗ " + T("Mod page"), "link", () => _ = Try("url", new { url = m.S("page") }));
        Grid.SetColumn(pg, 1);
        actions.Children.Add(pg);
        Control right = !string.IsNullOrEmpty(m.S("installed"))
            ? Tag("✓ " + T("Installed"), "good")
            : Btn("⭳ " + T("Install"), "gold", () => _ = ModDetails(id, true));
        Grid.SetColumn(right, 3);
        actions.Children.Add(right);
        var info = V(4,
            H(8, Text(m.S("name"), "h3"), Text(m.S("version"), "muted", "small")),
            Text(T("By {0}", m.S("author")) + " · ♥ " + m.D("likes") + " · " + Cat(m.S("category")), "muted", "small"),
            new WrapPanel { Children = { codeLikely ? Tag(T("Often a code mod"), "warn") : Tag(T("Game files"), "good") } },
            actions);
        var g = new Grid { ColumnDefinitions = new ColumnDefinitions("Auto,*") };
        var th = Thumb(m.S("image"), 150, 92);
        th.Margin = new Thickness(0, 0, 16, 0);
        g.Children.Add(th);
        Grid.SetColumn(info, 1);
        g.Children.Add(info);
        return Card(g, 12);
    }

    async Task ModDetails(int id, bool install)
    {
        var body = Modal(720);
        body.Children.Add(Spinner(T("Loading details…")));
        JsonNode? d;
        try { d = await B!.Call("mods.details", new { id }); }
        catch (Exception e)
        {
            body.Children.Clear();
            body.Children.Add(Text(T("Error"), "h2"));
            body.Children.Add(Text(e.Message));
            return;
        }
        body.Children.Clear();
        body.Children.Add(H(10, Text(d.S("name"), "h2"), Text(d.S("version"), "muted")));
        body.Children.Add(Text(T("By {0}", d.S("author")) + " · ♥ " + d.D("likes") + " · " + Cat(d.S("category")), "muted"));
        if (!string.IsNullOrEmpty(d.S("image")))
        {
            var pic = Thumb(d.S("image"), 660, 300);
            pic.Margin = new Thickness(0, 6);
            body.Children.Add(pic);
        }
        if (!string.IsNullOrEmpty(d.S("description"))) body.Children.Add(Text(d.S("description")));
        var txt = d.S("text");
        if (txt.Length > 0) body.Children.Add(Text(txt.Length > 700 ? txt[..700] + "…" : txt, "muted", "small"));
        body.Children.Add(Text(T("Files"), "h3"));
        var status = Text("", "muted");
        var fileButtons = new List<Button>();
        var files = d.Arr("files").ToList();
        if (files.Count == 0) body.Children.Add(Text(T("No files."), "muted"));
        foreach (var f in files)
        {
            var check = f["check"];
            var left = V(3, Text(f.S("name"), "h3"), Text(FmtSize(f.D("size")) + " " + f.S("description"), "muted", "small"));
            if (check != null)
            {
                var args = check.Arr("args").Select(a => (object?)a.ToString()).ToArray();
                var st = check.S("state");
                left.Children.Add(new WrapPanel { Children = { Tag(T(check.S("text"), args), st == "ok" ? "good" : st == "warn" ? "warn" : "bad") } });
            }
            Control? right = null;
            if (check == null || check.S("state") == "ok")
            {
                if (f.B("zip"))
                {
                    int fid = (int)f.D("id");
                    var b = Btn(T("Install"), "gold", () => _ = InstallMod((int)d.D("id"), fid, status, fileButtons));
                    fileButtons.Add(b);
                    right = b;
                }
                else right = Tag(T("not a ZIP: install by hand"), "warn");
            }
            var row = new Grid { ColumnDefinitions = new ColumnDefinitions("*,Auto") };
            row.Children.Add(left);
            if (right != null) { Grid.SetColumn(right, 1); right.VerticalAlignment = VerticalAlignment.Center; row.Children.Add(right); }
            body.Children.Add(new Border { Classes = { "row" }, Child = row });
        }
        body.Children.Add(status);
        var usable = files.Where(f => f.B("zip") && (f["check"] == null || f["check"].S("state") == "ok")).ToList();
        if (install && usable.Count == 1) await InstallMod((int)d.D("id"), (int)usable[0].D("id"), status, fileButtons);
    }

    async Task InstallMod(int mod, int file, TextBlock status, List<Button> buttons)
    {
        foreach (var b in buttons) b.IsEnabled = false;
        status.Classes.Set("bad", false);
        status.Text = Sym("⏳ " + T("Installing…"));
        try
        {
            var r = await B!.Call("mods.install", new { mod, file }, x => status.Text = Sym("⏳ " + x));
            status.Text = "✓ " + T("Installed ({0} files). Active at the next start.", r.D("files"));
            status.Classes.Set("good", true);
            Toast(T("Mod installed"));
            _ = LoadBrowse();
            _ = RefreshState();
        }
        catch (Exception e)
        {
            status.Text = e.Message;
            status.Classes.Set("bad", true);
            foreach (var b in buttons) b.IsEnabled = true;
        }
    }

    async Task LoadInstalled()
    {
        instList.Children.Clear();
        var mods = (await Try("mods.installed")).Arr().ToList();
        instCount!.Text = T("{0} mod(s), {1} active", mods.Count, mods.Count(m => m.B("enabled")));
        if (mods.Count == 0)
        {
            instList.Children.Add(Empty(T("No mods installed yet. Find some under Browse, or put a mod folder into the mods folder.")));
            return;
        }
        for (int i = 0; i < mods.Count; i++)
        {
            var m = mods[i];
            int idx = i;
            var tags = new WrapPanel();
            if (m.B("romfs")) tags.Children.Add(Tag(T("RomFS · {0} files", m.D("files")), "good"));
            if (m.B("code")) tags.Children.Add(Tag(T("Code mod (API)"), "warn"));
            if (m.B("exefs")) tags.Children.Add(Tag(T("Switch code (converted)"), "warn"));
            if (!m.B("romfs") && !m.B("code") && !m.B("exefs")) tags.Children.Add(Tag(T("empty"), "bad"));
            foreach (var t in m.Arr("tags")) tags.Children.Add(Tag(T(t.ToString())));
            // the same card as in Browse: picture, name and version, author line, tags, a row of links, the controls on the right
            var who = string.IsNullOrEmpty(m.S("author")) ? m.S("id") : T("By {0}", m.S("author"));
            if (!string.IsNullOrEmpty(m.S("license"))) who += " · " + T("License") + ": " + m.S("license");
            if (m.D("installed") > 0) who += " · " + T("installed {0}", FmtDate(m.D("installed")));

            async Task Move(int dir)
            {
                var ids = mods.Select(x => x.S("id")).ToList();
                (ids[idx], ids[idx + dir]) = (ids[idx + dir], ids[idx]);
                await Try("mods.order", new { ids });
                await LoadInstalled();
            }
            var links = new WrapPanel();
            int gb = (int)m.D("gamebanana", 0);
            if (gb > 0) links.Children.Add(Btn("ⓘ " + T("Details"), "link", () => _ = ModDetails(gb, false)));
            if (!string.IsNullOrEmpty(m.S("page"))) links.Children.Add(Btn("↗ " + T("Mod page"), "link", () => _ = Try("url", new { url = m.S("page") })));
            links.Children.Add(Btn("📁 " + T("Folder"), "link", () => OpenFolder("mods", m.S("id"))));
            links.Children.Add(Btn("🗑 " + T("Delete"), "link", async () =>
            {
                if (!await Confirm(T("Delete \"{0}\"? Its files in the mods folder are removed.", m.S("name")), "Delete")) return;
                await Try("mods.delete", new { id = m.S("id") });
                await LoadInstalled();
                _ = RefreshState();
            }));

            var up = Btn("▲", "glass", () => _ = Move(-1)); up.IsEnabled = i > 0;
            var down = Btn("▼", "glass", () => _ = Move(1)); down.IsEnabled = i < mods.Count - 1;
            ToolTip.SetTip(up, T("Earlier (lower priority)"));
            ToolTip.SetTip(down, T("Later (higher priority)"));
            var right = H(6, up, down);
            if (m.B("can_net"))
            {
                var net = Btn(m.B("online") ? T("Internet: on") : T("Internet: off"), "glass", async () =>
                {
                    await Try("mods.network", new { id = m.S("id"), enabled = !m.B("online") });
                    await LoadInstalled();
                });
                ToolTip.SetTip(net, T("Lets the mod connect to servers on the internet (online play). Off: only this PC."));
                right.Children.Add(net);
            }
            var sw = Switch(m.B("enabled"), async on => { await Try("mods.toggle", new { id = m.S("id"), enabled = on }); _ = RefreshState(); });
            ToolTip.SetTip(sw, T("On / off"));
            right.Children.Add(sw);
            right.VerticalAlignment = VerticalAlignment.Bottom;

            var actions = new Grid { ColumnDefinitions = new ColumnDefinitions("*,Auto") };
            actions.Children.Add(links);
            Grid.SetColumn(right, 1);
            actions.Children.Add(right);
            var info = V(4,
                H(8, Text(m.S("name"), "h3"), Text(m.S("version"), "muted", "small")),
                Text(who, "muted", "small"),
                tags,
                actions);
            var g = new Grid { ColumnDefinitions = new ColumnDefinitions("Auto,*") };
            var th = Thumb(m.S("image"), 150, 92, m.S("name").Length > 0 ? m.S("name")[..1] : "?");
            th.Margin = new Thickness(0, 0, 16, 0);
            g.Children.Add(th);
            Grid.SetColumn(info, 1);
            g.Children.Add(info);
            instList.Children.Add(Card(g, 12));
        }
    }

    // ------------------------------------------------------------------ docs (markdown)
    static readonly (string File, string Title)[] DocTitles =
    [
        ("README.md", "Overview"), ("content-mods.md", "File mods (RomFS)"), ("code-mods.md", "Code mods (DLL)"),
        ("switch-code-mods.md", "Switch code mods (exefs)"), ("api-reference.md", "API reference"), ("hooking-guide.md", "Hooks & game code"),
        ("examples.md", "Examples"), ("faq.md", "FAQ & problems"),
    ];

    async Task LoadDoc(string name)
    {
        try
        {
            var d = await B!.Call("docs", new { name });
            docIndex.Children.Clear();
            var all = d.Arr("all").Select(x => x.ToString()).OrderBy(f => { int i = Array.FindIndex(DocTitles, t => t.File == f); return i < 0 ? 99 : i; });
            foreach (var f in all)
            {
                var title = DocTitles.FirstOrDefault(t => t.File == f).Title ?? f;
                var b = new Button { Content = T(title), Classes = { "side" } };
                if (f == name) b.Classes.Add("active");
                b.Click += (_, _) => _ = LoadDoc(f);
                docIndex.Children.Add(b);
            }
            docIndex.Children.Add(new Border { Height = 10 });
            docIndex.Children.Add(Btn(T("Docs folder"), "link", () => OpenFolder("docs")));
            docIndex.Children.Add(Btn(T("SDK folder (header, examples)"), "link", () => OpenFolder("sdk")));
            Markdown(docBody, d.S("text"));
            docScroll!.Offset = new Vector(0, 0);
        }
        catch (Exception e)
        {
            docBody.Children.Clear();
            docBody.Children.Add(Text(e.Message));
        }
    }

    /// <summary>A plain reading of the modding docs: headings, paragraphs, lists, quotes, code and tables.</summary>
    static void Markdown(StackPanel into, string src)
    {
        into.Children.Clear();
        var lines = src.Replace("\r", "").Split('\n');
        static string Inline(string s) => Regex.Replace(Regex.Replace(Regex.Replace(s, @"\[([^\]]+)\]\(([^)]+)\)", "$1"), @"\*\*([^*]+)\*\*", "$1"), @"`([^`]+)`", "‘$1’");
        int i = 0;
        while (i < lines.Length)
        {
            var l = lines[i];
            if (l.StartsWith("```"))
            {
                var code = new List<string>();
                i++;
                while (i < lines.Length && !lines[i].StartsWith("```")) code.Add(lines[i++]);
                i++;
                into.Children.Add(new Border
                {
                    Background = new SolidColorBrush(Color.Parse("#55000000")), CornerRadius = new CornerRadius(10), Padding = new Thickness(12, 10),
                    Child = new SelectableTextBlock { Text = string.Join("\n", code), FontFamily = new FontFamily("Cascadia Mono, Consolas, monospace"), FontSize = 12.5 },
                });
                continue;
            }
            var hm = Regex.Match(l, @"^(#{1,4})\s+(.*)");
            if (hm.Success)
            {
                var h = Text(Inline(hm.Groups[2].Value), hm.Groups[1].Length == 1 ? "h1" : hm.Groups[1].Length == 2 ? "h2" : "h3");
                h.Margin = new Thickness(0, 8, 0, 0);
                into.Children.Add(h);
                i++;
                continue;
            }
            if (l.StartsWith('|'))
            {
                var rows = new List<string[]>();
                while (i < lines.Length && lines[i].StartsWith('|'))
                {
                    var cells = lines[i++].Split('|').Skip(1).SkipLast(1).Select(c => Inline(c.Trim())).ToArray();
                    if (!cells.All(c => Regex.IsMatch(c, @"^:?-+:?$"))) rows.Add(cells);
                }
                int cols = rows.Max(r => r.Length);
                var g = new Grid();
                for (int c = 0; c < cols; c++) g.ColumnDefinitions.Add(new ColumnDefinition(c == cols - 1 ? GridLength.Star : GridLength.Auto));
                for (int r = 0; r < rows.Count; r++)
                {
                    g.RowDefinitions.Add(new RowDefinition(GridLength.Auto));
                    for (int c = 0; c < rows[r].Length; c++)
                    {
                        var t = Text(rows[r][c], r == 0 ? "h3" : "");
                        if (r == 0) t.FontSize = 13.5;
                        var cell = new Border { Child = t, Padding = new Thickness(0, 4, 18, 4), BorderBrush = Brush("LineSoft"), BorderThickness = new Thickness(0, 0, 0, 1) };
                        Grid.SetRow(cell, r);
                        Grid.SetColumn(cell, c);
                        g.Children.Add(cell);
                    }
                }
                into.Children.Add(g);
                continue;
            }
            if (Regex.IsMatch(l, @"^\s*([-*]|\d+\.)\s"))
            {
                while (i < lines.Length && Regex.IsMatch(lines[i], @"^\s*([-*]|\d+\.)\s"))
                {
                    var m = Regex.Match(lines[i++], @"^(\s*)([-*]|\d+\.)\s(.*)");
                    var t = Text((m.Groups[2].Value is "-" or "*" ? "•  " : m.Groups[2].Value + "  ") + Inline(m.Groups[3].Value));
                    t.Margin = new Thickness(12 + m.Groups[1].Length * 6, 0, 0, 0);
                    into.Children.Add(t);
                }
                continue;
            }
            if (l.StartsWith('>'))
            {
                var q = new List<string>();
                while (i < lines.Length && lines[i].StartsWith('>')) q.Add(Regex.Replace(lines[i++], @"^>\s?", ""));
                into.Children.Add(new Border { BorderBrush = Brush("Gold"), BorderThickness = new Thickness(3, 0, 0, 0), Padding = new Thickness(12, 4), Child = Text(Inline(string.Join(" ", q)), "muted") });
                continue;
            }
            if (string.IsNullOrWhiteSpace(l)) { i++; continue; }
            var p = new List<string>();
            while (i < lines.Length && !string.IsNullOrWhiteSpace(lines[i]) && !Regex.IsMatch(lines[i], @"^(#|```|\||>|\s*[-*]\s|\s*\d+\.\s)")) p.Add(lines[i++]);
            into.Children.Add(Text(Inline(string.Join(" ", p))));
        }
    }
}
