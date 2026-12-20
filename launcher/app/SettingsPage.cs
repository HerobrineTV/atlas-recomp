using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text.Json.Nodes;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Layout;
using Avalonia.Media;
using static AtlasRecomp.I18n;
using static AtlasRecomp.Ui;

namespace AtlasRecomp;

public partial class MainWindow
{
    public JsonNode? S;                       // all settings from the backend (graphics.ini, controllers.ini, launcher)
    string setCur = "display";
    ContentControl setBody = new();
    StackPanel setNav = new() { Spacing = 2 };
    Button? listening;                        // the key binding waiting for a key

    static readonly (string Id, string Icon, string Label)[] SetSections =
    [
        ("display", "🖥", "Display"), ("graphics", "🎨", "Graphics"), ("audio", "🔊", "Audio"), ("controls", "🎮", "Controls"),
        ("saves", "💾", "Saves"), ("game", "🌐", "Game & language"), ("info", "ⓘ", "Info"), ("credits", "★", "Credits"),
    ];

    Control SettingsPage()
    {
        setNav = new() { Spacing = 2 };
        setBody = new();
        foreach (var (id, icon, label) in SetSections)
        {
            var b = new Button { Content = Sym(icon + "   " + T(label)), Classes = { "side" }, Tag = id };
            b.Click += (_, _) => SettingsView(id);
            setNav.Children.Add(b);
        }
        var g = new Grid { ColumnDefinitions = new ColumnDefinitions("220,*") };
        var nav = Card(setNav, 10);
        nav.VerticalAlignment = VerticalAlignment.Top;
        nav.Margin = new Thickness(0, 0, 14, 0);
        g.Children.Add(nav);
        Grid.SetColumn(setBody, 1);
        g.Children.Add(setBody);
        var page = new DockPanel();
        var h = Text(T("Settings"), "h1");
        h.Margin = new Thickness(0, 0, 0, 12);
        DockPanel.SetDock(h, Dock.Top);
        page.Children.Add(h);
        page.Children.Add(g);
        SettingsView(setCur);
        return page;
    }

    async Task Set(string group, string key, string value)
    {
        try
        {
            await B!.Call("set", new { group, key, value });
            if (S?[group] is JsonObject o) o[key] = value;
        }
        catch (Exception e) { Toast(e.Message, true); }
    }

    string G(string group, string key) => S?[group].S(key) ?? "";
    static bool OnOff(string v) => v.ToLowerInvariant() is "on" or "true" or "1" or "yes";

    Control Group(string title, params Control[] rows)
    {
        var t = Text(T(title).ToUpperInvariant(), "group");
        t.Margin = new Thickness(4, 6, 0, 6);
        return V(0, t, Card(V(0, rows), 6 ));
    }

    Control SegSet(string g, string k, params (string, string)[] opts) => Seg(opts, G(g, k), v => _ = Set(g, k, v));
    Control SelSet(string g, string k, params (string, string)[] opts) => Combo(opts, G(g, k), v => _ = Set(g, k, v));
    Control SwSet(string g, string k, string on = "on", string off = "off") => Switch(OnOff(G(g, k)), v => _ = Set(g, k, v ? on : off));

    static string FmtRange(string k, double v) => k switch
    {
        "volume" => Math.Round(v) + " %",
        "sensitivity" => v.ToString("0.0", CultureInfo.InvariantCulture),
        "deadzone" or "rumble_strength" => Math.Round(v * 100) + " %",
        _ => v.ToString("0.##", CultureInfo.InvariantCulture),
    };

    /// <summary>Which controller is player 1: the ones the game has seen (config\pads.txt, written by the game).</summary>
    Control PadChoice()
    {
        var opts = new List<(string, string)> { ("auto", T("Automatic")) };
        if (S?["pads"] is JsonArray pads)
            foreach (var p in pads)
                if (p?["guid"]?.GetValue<string>() is string g && g.Length > 0)
                    opts.Add((g, p?["name"]?.GetValue<string>() ?? g));
        var cur = G("players", "player1");
        if (cur.Length == 0) cur = "auto";
        if (!opts.Any(o => string.Equals(o.Item1, cur, StringComparison.OrdinalIgnoreCase))) opts.Add((cur, T("Not seen yet") + " (" + cur[..Math.Min(8, cur.Length)] + "…)"));
        return Combo(opts, cur, v => _ = Set("players", "player1", v), false);
    }

    Control RangeSet(string g, string k, double min, double max, double step)
    {
        double.TryParse(G(g, k), NumberStyles.Float, CultureInfo.InvariantCulture, out var v);
        return Range(min, max, step, v, x => FmtRange(k, x), x => _ = Set(g, k, x.ToString(CultureInfo.InvariantCulture)));
    }

    async void SettingsView(string v)
    {
        setCur = v;
        foreach (var b in setNav.Children.OfType<Button>()) b.Classes.Set("active", (string?)b.Tag == v);
        if (S == null)
        {
            setBody.Content = Spinner(T("Loading…"));
            try { S = await B!.Call("settings"); }
            catch (Exception e) { setBody.Content = Text(e.Message, "bad"); return; }
        }
        if (setCur != v) return;
        const string Gr = "graphics";
        Control body;
        switch (v)
        {
            case "display":
            {
                var sizes = new[] { (1280, 720), (1600, 900), (1920, 1080), (2560, 1440), (3840, 2160) };
                var cur = G(Gr, "width") + "x" + G(Gr, "height");
                var ws = Combo(sizes.Select(s => ($"{s.Item1}x{s.Item2}", $"{s.Item1} x {s.Item2}")), cur, async val =>
                {
                    var p = val.Split('x');
                    await Set(Gr, "width", p[0]);
                    await Set(Gr, "height", p[1]);
                }, false);
                var fgCur = G(Gr, "frame_interpolation") == "off" ? "off" : G(Gr, "frame_interpolation_multiplier");
                var fg = Combo([("off", "Off (60 fps)"), ("2", "x2 (120 fps)"), ("3", "x3 (180 fps)"), ("4", "x4 (240 fps)"), ("display", "Match display")], fgCur, async val =>
                {
                    if (val == "off") await Set(Gr, "frame_interpolation", "off");
                    else { await Set(Gr, "frame_interpolation", "optical_flow"); await Set(Gr, "frame_interpolation_multiplier", val); }
                    Toast(T("Applies at the next start"));
                });
                body = V(14,
                    Group("Picture",
                        Row("Window", "F11 switches in the game", SegSet(Gr, "window", ("windowed", "Window"), ("borderless_window", "Borderless"), ("borderless_fullscreen", "Fullscreen"))),
                        Row("Window size", "", ws),
                        Row("Render resolution", "Internal; 1.0 = 1920 x 1080 like the Switch", SelSet(Gr, "resolution_scale", ("1.0", "100 % (1080p)"), ("0.75", "75 %"), ("0.5", "50 % (weak GPU)"), ("0.25", "25 %")))),
                    Group("Frame rate",
                        Row("VSync", "Clock: lowest latency (default)", SegSet(Gr, "vsync", ("clock", "Clock"), ("on", "On"), ("off", "Off"), ("mailbox", "Mailbox"))),
                        Row("Frame generation", "Pictures made between the game's 60 a second (NVIDIA RTX 30 and later). Match display = one per refresh of your monitor; x2 has the least delay.", fg),
                        Row("Engine interpolation (experimental)", "More pictures really rendered by the game, the logic stays at 60 (game speed unchanged); the camera is blended between steps. Turns frame generation off while on.",
                            SelSet("launcher", "engine_hz", ("0", "Off"), ("120", "120 fps"), ("144", "144 fps"), ("165", "165 fps"), ("240", "240 fps"))),
                        Row("Performance overlay", "Also in the game: F1 opens the debug menu", SegSet(Gr, "performance_overlay", ("off", "Off"), ("fps", "FPS"), ("detailed", "Detailed"))),
                        Row("Overlay position", "", SelSet(Gr, "overlay_corner", ("top_left", "Top left"), ("top_right", "Top right"), ("bottom_left", "Bottom left"), ("bottom_right", "Bottom right")))));
                break;
            }
            case "graphics":
            {
                var gpu = new TextBox { Text = G(Gr, "gpu"), Width = 190 };
                gpu.LostFocus += (_, _) => { if ((gpu.Text ?? "") != G(Gr, "gpu")) _ = Set(Gr, "gpu", gpu.Text ?? "auto"); };
                var reset = Btn(T("Reset graphics"), "glass", async () => { await Try("reset", new { which = "graphics" }); S = null; SettingsView("graphics"); Toast(T("Graphics reset")); });
                body = V(14,
                    Group("Graphics",
                        Row("Renderer", "Vulkan recommended", SegSet(Gr, "renderer", ("vulkan", "Vulkan"), ("opengl", "OpenGL"))),
                        Row("Anisotropic filtering", "Sharper textures at flat angles", SelSet(Gr, "anisotropic_filtering", ("game", "Like the game"), ("2", "2x"), ("4", "4x"), ("8", "8x"), ("16", "16x"))),
                        Row("When a shader is missing", "Wait = correct picture; Skip = no stutter, an object is missing briefly", SegSet(Gr, "shader_wait", ("hold", "Wait"), ("skip", "Skip"))),
                        Row("Profile", "Low = 50 % resolution for weak GPUs", SegSet(Gr, "profile", ("custom", "Custom"), ("low", "Low"))),
                        Row("Graphics card", "auto, a number or part of the name", gpu)),
                    reset);
                break;
            }
            case "audio":
                body = V(14, Group("Audio",
                    Row("Volume", "Applies at the next start; F1 in the game changes it live", RangeSet("launcher", "volume", 0, 100, 5)),
                    Row("In the background", "When another program has the focus or the window is minimised", SegSet(Gr, "unfocused", ("run", "Keep running"), ("run_muted", "Run muted"), ("pause", "Pause")))));
                break;
            case "controls":
                body = ControlsSettings();
                break;
            case "saves":
                body = V(14, Group("Saves",
                    Row("Save folder", "build\\userdata\\save", Btn(T("Open"), "glass", () => OpenFolder("save"))),
                    Row("Make a backup now", "A copy of every save", Btn(T("Backup"), "glass", async () => { var r = await Try("save.backup"); if (r != null) Toast(T("Backup made: {0}", r.S("backup"))); })),
                    Row("Backups", "Restore them in the save editor → Backups", Btn(T("Folder"), "glass", () => OpenFolder("backups")))));
                break;
            case "game":
            {
                var langs = new (string, string)[] { ("en-US", "English (US)"), ("en-GB", "English (UK)"), ("de", "Deutsch"), ("fr", "Français"), ("fr-CA", "Français (Canada)"),
                    ("es", "Español"), ("es-419", "Español (Latinoamérica)"), ("it", "Italiano"), ("nl", "Nederlands"), ("ru", "Русский"), ("ja", "日本語"),
                    ("zh-Hans", "简体中文"), ("zh-Hant", "繁體中文"), ("system", T("Like Windows")) };
                var ui = Combo([("en", "English"), ("de", "Deutsch")], Lang, async val =>
                {
                    if (val == Lang) return;
                    await Set("launcher", "ui_language", val);
                    I18n.Load(Repo, val);
                    Rebuild();
                }, false);
                body = V(14,
                    Group("Language",
                        Row("Launcher language", "", ui),
                        Row("Game language", "Texts and voices of the game", Combo(langs, G(Gr, "language"), val => _ = Set(Gr, "language", val), false))),
                    Group("Game",
                        Row("Skip videos", "Cutscene videos end at once", SwSet("launcher", "skip_movies", "true", "false")),
                        Row("Achievement pop-ups", "A note in the game when you unlock an achievement (the list: Save editor → Achievements)", SwSet(Gr, "achievement_popups")),
                        Row("In the background", "When another program has the focus or the window is minimised", SegSet(Gr, "unfocused", ("run", "Keep running"), ("run_muted", "Run muted"), ("pause", "Pause"))),
                        Row("Mode", "What the game sees as its operation mode", SegSet(Gr, "console_mode", ("docked", "TV"), ("handheld", "Handheld"))),
                        Row("Close the launcher when the game starts", "", SwSet("launcher", "close_on_play", "true", "false"))));
                break;
            }
            case "credits":
                body = CreditsView();
                break;
            default:
            {
                await RefreshState();
                double cache = St.D("cache_mb", -1);
                body = V(14,
                    Group("Shaders & cache",
                        Row("Shader cache", "Filled and saved while playing: places that were loaded once load almost at once afterwards.", Text(cache < 0 ? "…" : cache + " MB", "h3")),
                        Row("Clear cache", "Only needed for graphics errors after a driver update", Btn(T("Clear"), "glass", async () =>
                        {
                            if (!await Confirm(T("Clear the shader cache? The next start loads slower again."), "Clear")) return;
                            if (await Try("cache.clear") != null) { Toast(T("Cache cleared")); SettingsView("info"); }
                        })),
                        Row("Cache folder", "", Btn(T("Open"), "glass", () => OpenFolder("cache"))),
                        Row("Game files", "The folder with your decrypted game files; build the game from it again", Btn(T("Choose…"), "glass", () => _ = SetupDialog(true)))),
                    Group("About this project", new Border { Padding = new Thickness(6, 8), Child = V(8, Text(T(LegalNintendo), "legal"), Text(T(LegalValve), "legal")) }),
                    Group("Info",
                        UpdateRow(St.S("launcher_version")),
                        Row("Look for updates at the start", "Asks GitHub for the newest release; without internet the launcher simply starts", SwSet("launcher", "update_check", "true", "false")),
                        Row("Game version", "", Text(St.S("version"), "h3")),
                        Row("Play time", T("{0} sessions, last played {1}", St.D("sessions"), FmtDate(St.D("last_played"))), Text(FmtTime(St.D("playtime_s")), "h3")),
                        Row("Game log", "What the game wrote at its last start (shaders, loading pauses, errors); the start before is play.prev.log",
                            H(8, Btn(T("Show"), "glass", () => OpenFolder("gamelog")), Btn(T("Folder"), "link", () => OpenFolder("logs")))),
                        Row("Modding API", "Docs, header, examples", Btn(T("Open"), "glass", () => Nav("mods", "dev")))));
                break;
            }
        }
        var sc = Scroll(body);
        body.Margin = new Thickness(0, 0, 10, 10);
        setBody.Content = sc;
    }

    // ------------------------------------------------------------------ controls and key bindings
    static readonly (string Key, string Label)[] KeyLabels =
    [
        ("A", "A – jump / confirm"), ("B", "B – back / jump"), ("Y", "Y – throw cap"), ("X", "X – throw cap"), ("ZL", "ZL – crouch / roll"), ("ZR", "ZR – crouch"),
        ("L", "L – camera behind the character"), ("R", "R"), ("PLUS", "+ – pause"), ("MINUS", "− – map"), ("LSTICK_UP", "Move forward"), ("LSTICK_DOWN", "Move back"),
        ("LSTICK_LEFT", "Move left"), ("LSTICK_RIGHT", "Move right"), ("UP", "D-pad up"), ("DOWN", "D-pad down"), ("LEFT", "D-pad left"), ("RIGHT", "D-pad right"),
        ("STICK_L", "Press left stick"), ("STICK_R", "Press right stick (first person)"), ("RSTICK_UP", "Camera up (key)"), ("RSTICK_DOWN", "Camera down (key)"),
        ("RSTICK_LEFT", "Camera left (key)"), ("RSTICK_RIGHT", "Camera right (key)"), ("SHAKE", "Shake (motion)"), ("SPIN", "Spin throw"),
    ];

    static readonly Dictionary<string, string> KeyNiceMap = new()
    {
        ["SPACE"] = "Space", ["ESC"] = "Esc", ["ENTER"] = "Enter", ["BACKSPACE"] = "⌫", ["TAB"] = "Tab", ["SHIFT"] = "Shift", ["CTRL"] = "Ctrl", ["ALT"] = "Alt",
        ["MOUSE1"] = "Left click", ["MOUSE2"] = "Right click", ["MOUSE3"] = "Wheel click", ["MOUSE4"] = "Mouse 4", ["MOUSE5"] = "Mouse 5",
        ["LEFT"] = "←", ["RIGHT"] = "→", ["UP"] = "↑", ["DOWN"] = "↓", ["none"] = "—",
    };
    static string KeyNice(string k) => KeyNiceMap.TryGetValue(k, out var n) ? T(n) : k;

    Button Keycap(string group, string key, string shown)
    {
        var b = new Button { Content = shown, Classes = { "keycap" } };
        b.Tag = (group, key);
        b.Click += (_, _) =>
        {
            listening?.Classes.Set("listen", false);
            listening = b;
            b.Classes.Set("listen", true);
            b.Content = T("Press a key…");
        };
        return b;
    }

    Control ControlsSettings()
    {
        var kb = S!["keyboard"];
        var keys = KeyLabels.Select(kl => Row(kl.Label, "", Keycap("keyboard", kl.Key, KeyNice(kb.S(kl.Key))))).ToArray();
        var hot = S["hotkeys"];
        var parts = new List<Control>
        {
            Group("Mouse",
                Row("Mouse moves the camera", "The pointer is hidden in the game; hold Alt to get it back", SwSet("mouse", "camera")),
                Row("Sensitivity", "", RangeSet("mouse", "sensitivity", 0.2, 10, 0.1)),
                Row("Invert Y axis", "", SwSet("mouse", "invert_y"))),
            V(0, Text(T("click a field, then press a key or mouse button (Del = none)"), "muted", "small"), Group("Keyboard", keys)),
            Group("Controller",
                Row("Controller for player 1", "Automatic: the first controller that is connected, also while playing. F1 in the game changes it live.", PadChoice()),
                Row("Keyboard is player", "With a controller: both control player 1", SelSet("keyboard", "player", ("1", "Player 1"), ("2", "Player 2"), ("auto", "Automatic"), ("none", "Off"))),
                Row("Button prompts in the game", "Auto: your keys when you play with the keyboard, the controller's buttons when a controller is connected", SegSet("launcher", "button_prompts", ("auto", "Auto"), ("keyboard", "Keyboard"), ("controller", "Controller"))),
                Row("Button layout", "Positions: the right button is A, as on Nintendo pads", SegSet("pad", "layout", ("auto", "Auto"), ("positional", "Positions"), ("labels", "Labels"))),
                Row("Stick dead zone", "", RangeSet("pad", "deadzone", 0, 0.4, 0.01)),
                Row("Rumble", "", SwSet("pad", "rumble")),
                Row("Rumble strength", "", RangeSet("pad", "rumble_strength", 0, 2, 0.1))),
            Group("Shortcuts in the game",
                Row("Debug menu", "Performance overlay and live settings", Keycap("hotkeys", "debug_menu", KeyNice(hot.S("debug_menu")))),
                Row("amiibo menu", "", Keycap("hotkeys", "amiibo_menu", KeyNice(hot.S("amiibo_menu")))),
                Row("Key overview", "Shows every binding in the game", Keycap("hotkeys", "keys_overlay", KeyNice(hot.S("keys_overlay")))),
                Row("Console", "Log and commands in a window of its own", Keycap("hotkeys", "console", KeyNice(hot.S("console"))))),
            Group("Prop hunt (online)",
                Row("Another object: key", "The hider's key; the game shows it on screen", Keycap("hotkeys", "prop_change", KeyNice(hot.S("prop_change")))),
                Row("Another object: controller", "Names as on a Nintendo controller", SelSet("hotkeys", "prop_change_pad",
                    ("Y", "Y"), ("X", "X"), ("L", "L"), ("R", "R"), ("ZL", "ZL"), ("ZR", "ZR"), ("UP", "D-pad up"), ("DOWN", "D-pad down"), ("LEFT", "D-pad left"), ("RIGHT", "D-pad right"),
                    ("STICK_L", "Press left stick"), ("STICK_R", "Press right stick"), ("none", "Off")))),
        };
        if (S["modkeys"] is JsonObject mk)
            foreach (var (id, m) in mk)
            {
                var rows = (m?["buttons"] as JsonObject)?.Select(kv =>
                {
                    var val = kv.Value?.ToString() ?? "";
                    var shown = val.StartsWith("key:", StringComparison.OrdinalIgnoreCase) ? KeyNice(val[4..]) : T("Button {0}", val);
                    return Row(T("Mod reads {0}", kv.Key), "", Keycap("modkeys:" + id, kv.Key, shown));
                }).ToArray() ?? [];
                parts.Add(Group(T("Mod buttons") + ": " + m.S("name") + (m.B("enabled") ? "" : " (" + T("off") + ")"), rows));
            }
        parts.Add(H(10,
            Btn(T("Reset controls (PC layout)"), "glass", async () => { await Try("reset", new { which = "controls" }); S = null; SettingsView("controls"); Toast(T("Controls reset")); }),
            Btn(T("Config folder"), "link", () => OpenFolder("config"))));
        return V(14, parts.ToArray());
    }

    /// <summary>Key names as controllers.ini has them.</summary>
    static string? IniKey(Key k)
    {
        if (k >= Key.A && k <= Key.Z) return k.ToString();
        if (k >= Key.D0 && k <= Key.D9) return ((int)(k - Key.D0)).ToString();
        if (k >= Key.NumPad0 && k <= Key.NumPad9) return "NUM" + (int)(k - Key.NumPad0);
        if (k >= Key.F1 && k <= Key.F12) return k.ToString();
        return k switch
        {
            Key.Space => "SPACE", Key.Enter => "ENTER", Key.Back => "BACKSPACE", Key.Tab => "TAB", Key.Escape => "ESC",
            Key.LeftShift or Key.RightShift => "SHIFT", Key.LeftCtrl or Key.RightCtrl => "CTRL", Key.LeftAlt or Key.RightAlt => "ALT",
            Key.Left => "LEFT", Key.Right => "RIGHT", Key.Up => "UP", Key.Down => "DOWN", Key.Delete => "none",
            _ => null,
        };
    }

    async Task Bind(string k)
    {
        var b = listening!;
        listening = null;
        b.Classes.Set("listen", false);
        var (group, key) = ((string, string))b.Tag!;
        await Set(group, key, k);
        b.Content = group.StartsWith("modkeys:") && k == "none" ? T("Button {0}", key) : KeyNice(k);
    }

    void OnKeyCapture(object? sender, KeyEventArgs e)
    {
        if (listening == null) return;
        e.Handled = true;
        var k = IniKey(e.Key);
        if (k != null) _ = Bind(k);
    }

    void OnPointerCapture(object? sender, PointerPressedEventArgs e)
    {
        if (listening == null) return;
        // the click that started listening ended before it was set: the next mouse button is the binding
        var p = e.GetCurrentPoint(this).Properties;
        string? k = p.IsLeftButtonPressed ? "MOUSE1" : p.IsRightButtonPressed ? "MOUSE2" : p.IsMiddleButtonPressed ? "MOUSE3"
                  : p.IsXButton1Pressed ? "MOUSE4" : p.IsXButton2Pressed ? "MOUSE5" : null;
        if (k == null) return;
        e.Handled = true;
        _ = Bind(k);
    }
}
