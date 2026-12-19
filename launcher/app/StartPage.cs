using System;
using System.IO;
using System.Linq;
using System.Text.Json.Nodes;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Media.Imaging;
using Avalonia.Platform.Storage;
using static AtlasRecomp.I18n;
using static AtlasRecomp.Ui;

namespace AtlasRecomp;

public partial class MainWindow
{
    const string LegalNintendo = "Unofficial fan project, not affiliated with or endorsed by Nintendo. It contains no game code, no game assets and no keys: you need your own, legally obtained copy of the game.";
    const string LegalValve = "Multiplayer uses Valve's public Steamworks test app (AppID 480, \"Spacewar\") for lobbies and networking. This project has no Steam app of its own and is not affiliated with or endorsed by Valve. Steam will show you as playing \"Spacewar\". This will be removed upon request by Valve.";

    Button? playBtn, stopBtn;
    TextBlock? playTitle, playSub;
    WrapPanel? stamps;
    bool playBusy;

    // ------------------------------------------------------------------ START
    Control StartPage()
    {
        var col = new StackPanel { Spacing = 18, Margin = new Thickness(0, 10, 0, 10) };
        // the emblem (launcher/web/img/logo.png, our own) and the name as lettering
        var shadow = new DropShadowEffect { BlurRadius = 18, OffsetX = 0, OffsetY = 6, Color = Color.Parse("#AA000000") };
        var logo = H(14,
            new TextBlock { Text = "Atlas", FontSize = 68, FontWeight = FontWeight.Black, Foreground = Brush("Ink"), Effect = shadow },
            new TextBlock { Text = "Recomp", FontSize = 68, FontWeight = FontWeight.Black, Foreground = Brush("Gold"), Effect = shadow });
        try
        {
            var emblem = new Image { Source = new Bitmap(Img("logo.png")), Width = 96, Height = 96, Effect = shadow, VerticalAlignment = VerticalAlignment.Center };
            logo.Children.Insert(0, emblem);
            foreach (var t in logo.Children.OfType<TextBlock>()) t.VerticalAlignment = VerticalAlignment.Center;
        }
        catch { }
        logo.HorizontalAlignment = HorizontalAlignment.Center;
        logo.Margin = new Thickness(0, 34, 0, 18);
        col.Children.Add(logo);

        playTitle = new TextBlock { Text = T("LET'S GO"), FontSize = 22, FontWeight = FontWeight.Black, LetterSpacing = 1.5 };
        playSub = new TextBlock { Text = T("Start the journey"), FontSize = 13, Opacity = 0.9 };
        var ring = new Border
        {
            Width = 54, Height = 54, CornerRadius = new CornerRadius(27), Background = Brush("Gold"),
            Child = new TextBlock { Text = "▶", FontSize = 24, Foreground = Brush("GoldInk"), HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(4, 0, 0, 2) },
        };
        playBtn = new Button { Classes = { "play" }, Content = H(14, ring, V(0, playTitle, playSub)) };
        ((StackPanel)playBtn.Content).Children[1].VerticalAlignment = VerticalAlignment.Center;
        playBtn.Click += async (_, _) => await Play();
        stopBtn = Btn(T("Quit game"), "glass", async () => { await Try("stop"); await Task.Delay(600); await RefreshState(); });
        stopBtn.IsVisible = false;
        stopBtn.VerticalAlignment = VerticalAlignment.Center;
        var playRow = H(14, playBtn, stopBtn);
        playRow.HorizontalAlignment = HorizontalAlignment.Center;
        col.Children.Add(playRow);

        stamps = new WrapPanel { HorizontalAlignment = HorizontalAlignment.Center };
        col.Children.Add(stamps);
        var legal = Text(T(LegalNintendo), "legal");
        legal.TextAlignment = TextAlignment.Center;
        legal.MaxWidth = 760;
        legal.HorizontalAlignment = HorizontalAlignment.Center;
        col.Children.Add(legal);

        var news = News();
        var cards = new Grid { ColumnDefinitions = new ColumnDefinitions("*,*,*"), Margin = new Thickness(0, 8, 0, 0) };
        cards.Children.Add(Postcard("CO-OP", T("Travel together"), T("Invite friends over Steam, everyone with their own character. In progress."), "coop", 0, true));
        for (int i = 0; i < 2 && i < news.Count; i++)
            cards.Children.Add(Postcard(FmtDate(news[i].Date), news[i].Title, news[i].Text, "news", i + 1, false));
        col.Children.Add(cards);
        StartRefresh();
        return Scroll(col);
    }

    Control Postcard(string stamp, string title, string text, string target, int column, bool feature)
    {
        var st = new Border
        {
            BorderBrush = Brush("Red"), BorderThickness = new Thickness(2), CornerRadius = new CornerRadius(6), Padding = new Thickness(6, 1),
            HorizontalAlignment = HorizontalAlignment.Right, RenderTransform = new RotateTransform(4),
            Child = new TextBlock { Text = stamp, Foreground = Brush("Red"), FontWeight = FontWeight.Bold, FontSize = 11.5 },
        };
        var body = V(6, st, Text(title, "h3"), Text(text));
        body.Children[1].SetValue(TextBlock.ForegroundProperty, feature ? Brush("Red") : Brush("PaperInk"));
        var card = new Border { Classes = { "postcard" }, Child = body, Margin = new Thickness(column == 0 ? 0 : 8, 0, column == 2 ? 0 : 8, 0),
                                RenderTransform = new RotateTransform(column == 1 ? 0.6 : -0.6) };
        card.PointerPressed += (_, _) => Nav(target);
        Grid.SetColumn(card, column);
        return card;
    }

    Border Stamp(string label, string value, string color, double angle) => new()
    {
        Margin = new Thickness(7), Padding = new Thickness(14, 8), CornerRadius = new CornerRadius(10), MinWidth = 120,
        BorderBrush = new SolidColorBrush(Color.Parse(color)), BorderThickness = new Thickness(2.5),
        Background = new SolidColorBrush(Color.Parse("#E8FFF4DC")), RenderTransform = new RotateTransform(angle),
        Child = V(1,
            new TextBlock { Text = label.ToUpperInvariant(), FontSize = 10.5, FontWeight = FontWeight.Bold, LetterSpacing = 1, Foreground = new SolidColorBrush(Color.Parse(color)), HorizontalAlignment = HorizontalAlignment.Center },
            new TextBlock { Text = value, FontSize = 17, FontWeight = FontWeight.Bold, Foreground = Brush("PaperInk"), HorizontalAlignment = HorizontalAlignment.Center }),
    };

    void StartRefresh()
    {
        if (St == null || playBtn == null || playTitle == null || playSub == null || stamps == null) return;
        bool running = St.B("running"), builtOk = St.B("built");
        playBtn.Classes.Set("running", running);
        if (!playBusy)
        {
            playTitle.Text = running ? T("ON THE ROAD") : T("LET'S GO");
            int mods = (int)St.D("mods_enabled");
            playSub.Text = running ? T("The game is running")
                : builtOk ? T("Version {0}", St.S("version")) + (mods > 0 ? " · " + T("{0} mod(s)", mods) : "")
                : T("This version is not built");
            playBtn.IsEnabled = builtOk && !running;
        }
        stopBtn!.IsVisible = running;
        double cache = St.D("cache_mb", -1);
        stamps.Children.Clear();
        stamps.Children.Add(Stamp(T("Play time"), FmtTime(St.D("playtime_s")), "#D7263D", -3));
        stamps.Children.Add(Stamp(T("Mods active"), $"{St.D("mods_enabled")} / {St.D("mods_total")}", "#2F5DA8", 2));
        stamps.Children.Add(Stamp(T("Shader cache"), cache < 0 ? "…" : cache > 0 ? cache + " MB" : T("empty"), "#2E7D5B", -1));
        stamps.Children.Add(Stamp(T("Controls"), T("Mouse · Pad"), "#8A5A2B", 3));
        stamps.Children.Add(Stamp(T("Version"), St.S("version"), "#6B3FA0", -2));
    }

    async Task Play()
    {
        if (St == null || St.B("running") || playBusy) return;
        playBusy = true;
        playBtn!.IsEnabled = false;
        int mods = (int)St.D("mods_enabled");
        playTitle!.Text = T("TAKE-OFF…");
        playSub!.Text = mods > 0 ? T("Preparing mods") : T("The game is starting");
        var r = await Try("play");
        if (r != null)
        {
            Toast(mods > 0 ? T("Game starts with {0} mod(s)", mods) : T("Game starts"));
            if ((await Try("settings"))?["launcher"].B("close_on_play") == true)
            {
                await Task.Delay(1500);
                Close();
            }
        }
        playBusy = false;
        await Task.Delay(800);
        await RefreshState();
    }

    // ------------------------------------------------------------------ CO-OP
    Control CoopPage()
    {
        Control List(params string[] items) => V(4, items.Select(i => (Control?)Text("•  " + T(i))).ToArray());
        var how = Card(V(12,
            Text(T("Play together"), "h2"),
            Text(T("Co-op is in the game itself: in the title menu choose Online, or press F4 (X on the controller). Host a game and invite friends over Steam, or play over your network (LAN) without Steam. Everyone controls their own character.")),
            Text(T("Everyone needs the same game version, Atlas Recomp version and mods as the host. If something differs, the game says what, and the list of games shows each game's version and mods.")),
            Text(T("F9 opens the console: \"coop help\" lists every command, also for a game over an IP address.")),
            Text(T(LegalValve), "legal")), 24);
        var shared = Card(V(10,
            Text(T("Shared by all players"), "h3"),
            List("The other players as their own characters, with their name, costume and captures",
                 "The enemies in the level",
                 "Moons, purple and gold coins, broken blocks and checkpoint flags",
                 "The Odyssey: its repairs, its level and the kingdoms it can fly to",
                 "The host's save: your own save is backed up and comes back afterwards",
                 "Everyone follows the host to another kingdom (the host can turn this off)")), 24);
        var next = Card(V(10,
            Text(T("Game modes"), "h3"),
            List("Hide & seek: seekers find the others by touching them",
                 "Prop hunt: hide as an object of the kingdom, Cappy finds you",
                 "Tag: whoever is \"it\" when the time is up loses",
                 "Free roam: everyone on their own save, anywhere",
                 "The host changes the mode and its settings in the game: pause menu, then X. The Kingdoms tab there takes everyone to another kingdom")), 24);
        var cards = V(16, how, shared, next);           // one column, all cards as wide as the widest
        cards.MaxWidth = 820;
        cards.HorizontalAlignment = HorizontalAlignment.Left;
        return Scroll(V(16, Text(T("Co-op"), "h1"), cards));
    }

    // ------------------------------------------------------------------ LOGBOOK
    record NewsItem(string Title, double Date, string Text, string[] Items);

    System.Collections.Generic.List<NewsItem> News()
    {
        try
        {
            var arr = JsonNode.Parse(File.ReadAllText(Path.Combine(Repo, "launcher", "news.json")));
            return arr.Arr().Select(n => new NewsItem(T(n.S("title")),
                DateTimeOffset.TryParse(n.S("date"), out var d) ? d.ToUnixTimeSeconds() : 0,
                T(n.S("text")), n.Arr("items").Select(i => T(i.ToString())).ToArray())).ToList();
        }
        catch { return []; }
    }

    Control NewsPage()
    {
        var list = V(14, Text(T("Logbook"), "h1"));
        foreach (var n in News())
        {
            var items = V(3, n.Items.Select(i => (Control?)Text("•  " + i)).ToArray());
            var c = Card(V(6, Text(n.Title, "h3"), Text(FmtDate(n.Date), "muted", "small"), Text(n.Text), items), 20);
            c.MaxWidth = 900;
            c.HorizontalAlignment = HorizontalAlignment.Left;
            list.Children.Add(c);
        }
        return Scroll(list);
    }

    // ------------------------------------------------------------------ first start: where are the game files?
    static string BuildStepName(string step) => step switch
    {
        "extract" => T("Reading the game code"),
        "romfs" => T("Copying the game data"),
        "manual" => T("Copying the help pages"),
        "fonts" => T("Fonts"),
        "functions" => T("Finding the functions"),
        "names" => T("Matching the functions to the base version"),
        "lift" => T("Translating the code for the PC"),
        "compile" => T("Compiling"),
        "tables" => T("Writing tables"),
        "sdk" => T("Translating the system parts"),
        "link" => T("Putting the program together"),
        _ => step,
    };

    /// <summary>"about 12 min left", rounded so it does not jump every second.</summary>
    static string FmtLeft(int secs)
    {
        if (secs < 60) return T("less than a minute left");
        if (secs < 3600) return T("about {0} min left", Math.Max(1, (int)Math.Round(secs / 60.0)));
        return T("about {0} h {1} min left", secs / 3600, (secs % 3600) / 60);
    }

    /// <param name="autoStart">build at once with the folder used last time (the offer after an update); without a
    /// saved folder that still exists the dialog waits for one as usual</param>
    public async Task SetupDialog(bool force, bool autoStart = false)
    {
        var s = await Try("setup");
        if (s == null || (!force && (s.B("built") || s.B("asked")))) return;
        var body = Modal(660);
        body.Children.Add(Text(T("Your game files"), "h2"));
        body.Children.Add(Text(T("The game is built on this PC from your own, legally obtained copy. Choose the folder with its already decrypted game files.")));
        body.Children.Add(new Border
        {
            Classes = { "card" }, Padding = new Thickness(14, 10), BorderBrush = Brush("Gold"), BorderThickness = new Thickness(4, 1, 1, 1),
            Child = V(4, Text(T("Before you start, make sure this folder contains both:"), "h3"),
                      Text("•  " + T("ExeFS – with the files main, sdk and subsdk0")),
                      Text("•  " + T("RomFS – with the folders ObjectData, StageData, SystemData, …"))),
        });
        var path = new TextBox { Text = s.S("game_files"), Watermark = OperatingSystem.IsWindows() ? "D:\\Games\\…" : "~/Games/…" };
        var pick = Btn(T("Browse…"), "glass", async () =>
        {
            var r = await StorageProvider.OpenFolderPickerAsync(new FolderPickerOpenOptions { Title = T("Folder with the decrypted game files (ExeFS and RomFS)"), AllowMultiple = false });
            var p = r.FirstOrDefault()?.TryGetLocalPath();
            if (p != null) path.Text = p;
        });
        var pathRow = new Grid { ColumnDefinitions = new ColumnDefinitions("*,Auto") };
        pathRow.Children.Add(path);
        pick.Margin = new Thickness(8, 0, 0, 0);
        Grid.SetColumn(pick, 1);
        pathRow.Children.Add(pick);
        body.Children.Add(pathRow);
        var msg = Text("", "muted");
        msg.MinHeight = 22;
        // the build: a bar with the step it is on and about how long it still takes
        var bar = new ProgressBar { Minimum = 0, Maximum = 1, Height = 10, CornerRadius = new CornerRadius(5), IsVisible = false };
        var stepText = Text("", "h3");
        var etaText = Text("", "muted");
        etaText.HorizontalAlignment = HorizontalAlignment.Right;
        var barHead = new Grid { ColumnDefinitions = new ColumnDefinitions("*,Auto"), IsVisible = false };
        barHead.Children.Add(stepText);
        Grid.SetColumn(etaText, 1);
        barHead.Children.Add(etaText);
        body.Children.Add(barHead);
        body.Children.Add(bar);
        body.Children.Add(msg);
        Button? go = null;
        var later = Btn(T("Later"), "link", async () => { await Try("setup.later"); CloseModal(); });
        async Task Build()
        {
            var p = (path.Text ?? "").Trim();
            go!.IsEnabled = false;
            try
            {
                var c = await B!.Call("setup.check", new { path = p });
                msg.Text = T("Found game version(s): {0}", string.Join(", ", c.Arr("versions").Select(v => v.ToString())));
                bar.IsVisible = barHead.IsVisible = true;
                bar.Value = 0;
                stepText.Text = T("Preparing…");
                etaText.Text = T("estimating the time…");
                await B.CallWithProgress("setup.build", new { path = p }, o =>
                {
                    msg.Text = (string?)o["text"] ?? "";
                    if (o["frac"] is JsonNode f) bar.Value = f.GetValue<double>();
                    var step = (string?)o["step"] ?? "";
                    if (step != "") stepText.Text = BuildStepName(step) + $"  ·  {bar.Value * 100:0}%";
                    etaText.Text = o["eta"] is JsonNode e && e.GetValueKind() == System.Text.Json.JsonValueKind.Number
                        ? FmtLeft(e.GetValue<int>()) : T("estimating the time…");
                });
                bar.Value = 1;
                stepText.Text = T("Done");
                etaText.Text = "";
                msg.Text = "✓ " + T("Built. Have fun!");
                msg.Classes.Set("good", true);
                later.Content = T("Close");
                await Try("update.done");             // an offer to build again after an update is answered
                await RefreshState();
            }
            catch (Exception e)
            {
                msg.Text = e.Message;
                msg.Classes.Set("bad", true);
                go.IsEnabled = true;
                // a build that broke off for a missing Python module: offer it, then this dialog again
                if (await OfferModulesAfter(e.Message)) await SetupDialog(true);
            }
        }
        go = Btn(T("Check and build"), "gold", () => _ = Build());
        var buttons = H(8, later, go);
        buttons.HorizontalAlignment = HorizontalAlignment.Right;
        body.Children.Add(buttons);
        body.Children.Add(Text(T("Nothing of the game comes with this project and nothing leaves your PC: the files are only read and built under build\\."), "legal"));
        if (autoStart && !string.IsNullOrWhiteSpace(path.Text) && Directory.Exists(path.Text.Trim()))
            await Build();
        else if (autoStart)
            msg.Text = T("The folder used last time is gone: choose it again.");
    }
}
