using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text.Json.Nodes;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Media.Imaging;
using Avalonia.Platform;
using Avalonia.Threading;
using Avalonia.VisualTree;
using static AtlasRecomp.I18n;
using static AtlasRecomp.Ui;

namespace AtlasRecomp;

/// <summary>The launcher window: a top bar with the pages, the page itself, notes (toasts) and dialogs over it.</summary>
public partial class MainWindow : Window
{
    public Backend? B;
    public string Repo = "";
    string Img(string name) => Path.Combine(Repo, "launcher", "web", "img", name);

    readonly Grid root = new();
    readonly ContentControl pageHost = new();
    readonly Panel overlay = new() { IsVisible = false };
    readonly Border toastBox = new();
    readonly StackPanel tabs = new() { Orientation = Orientation.Horizontal, VerticalAlignment = VerticalAlignment.Center };
    ComboBox? versionBox;
    DispatcherTimer? toastTimer, stateTimer;
    string page = "start";
    public JsonNode? St;                      // the last state from the backend
    readonly Dictionary<string, Func<Control>> pages = new();
    readonly Dictionary<string, Control> built = new();

    public MainWindow()
    {
        Title = "Atlas Recomp";
        Width = 1240;
        Height = 800;
        MinWidth = 980;
        MinHeight = 640;
        WindowStartupLocation = WindowStartupLocation.CenterScreen;
        Background = new SolidColorBrush(Color.Parse("#1B1F45"));
        ExtendClientAreaToDecorationsHint = true;
        ExtendClientAreaChromeHints = ExtendClientAreaChromeHints.PreferSystemChrome;
        ExtendClientAreaTitleBarHeightHint = 58;
        Content = root;
        Opened += async (_, _) => await StartUp();
        Closing += (_, _) => B?.Dispose();
        // an unexpected error in the window is shown as a note and written to the log; the launcher keeps running
        Dispatcher.UIThread.UnhandledException += (_, e) =>
        {
            e.Handled = true;
            try { File.AppendAllText(Path.Combine(Repo, "launcher", "data", "app-errors.log"), DateTime.Now.ToString("s") + " " + e.Exception + "\n\n"); } catch { }
            Toast(T("Something went wrong: {0}", e.Exception.Message), true);
        };
        AddHandler(KeyDownEvent, OnKeyCapture, Avalonia.Interactivity.RoutingStrategies.Tunnel);
        AddHandler(PointerPressedEvent, OnPointerCapture, Avalonia.Interactivity.RoutingStrategies.Tunnel);
    }

    // ------------------------------------------------------------------ start up
    async Task StartUp()
    {
        Repo = Backend.FindRepo() ?? "";
        if (Repo == "")
        {
            ShowFatal("The launcher's files were not found next to Atlas Recomp.exe (launcher\\backend.py).", false);
            return;
        }
        try { Icon = new WindowIcon(Img("icon.ico")); } catch { }
        I18n.Load(Repo, ReadUiLanguage());
        BuildShell();
        pageHost.Content = Center(Spinner(T("Starting…")));
        // missing Python modules (a pip install that broke off, a new module in an update): offer them first
        var shotsDir = Environment.GetEnvironmentVariable("ATLAS_SHOTS");
        var miss = await MissingModules();
        if (miss.Count > 0)
        {
            var dlg = OfferModules(miss, false);
            if (!string.IsNullOrEmpty(shotsDir)) { await SaveShot("00-modules-missing"); CloseModal(); }
            await dlg;
        }
        B = new Backend(Repo);
        B.Died += why => ShowFatal(T("The launcher's background process stopped.") + "\n\n" + why, true);
        if (!await B.StartAsync())
        {
            ShowFatal(B.StartError == "venv"
                ? T("The Python environment of Atlas Recomp is missing or does not fit this PC.")
                : T("The launcher's background process did not start.") + "\n\n" + B.StartError, true);
            return;
        }
        await RefreshState();
        Nav("start");
        stateTimer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(3) };
        stateTimer.Tick += async (_, _) => await RefreshState();
        stateTimer.Start();
        StartGamepad();                       // the launcher with a controller (Gamepad.cs)
        var shots = Environment.GetEnvironmentVariable("ATLAS_SHOTS");
        if (!string.IsNullOrEmpty(shots)) { await TakeShots(shots); return; }
        await UpdatesAtStart();         // the offer after an update, else the setup dialog and a quiet look for a release
    }

    /// <summary>The launcher language, read straight from launcher/data/settings.json (before the backend runs).</summary>
    string ReadUiLanguage()
    {
        var forced = Environment.GetEnvironmentVariable("ATLAS_LANG");          // for the page check (Shots.cs)
        if (!string.IsNullOrEmpty(forced)) return forced;
        try
        {
            var j = JsonNode.Parse(File.ReadAllText(Path.Combine(Repo, "launcher", "data", "settings.json")));
            return j.S("ui_language", "en");
        }
        catch { return "en"; }
    }

    static Control Center(Control c)
    {
        c.HorizontalAlignment = HorizontalAlignment.Center;
        c.VerticalAlignment = VerticalAlignment.Center;
        return c;
    }

    /// <summary>Linux: a shell script in a terminal window (the installer asks questions); without one, its folder opens.</summary>
    void RunInTerminal(string script)
    {
        if (!File.Exists(script)) return;
        foreach (var (term, args) in new[] { ("x-terminal-emulator", "-e"), ("gnome-terminal", "--"), ("konsole", "-e"),
                                             ("xfce4-terminal", "-x"), ("kitty", ""), ("alacritty", "-e"), ("xterm", "-e") })
        {
            try
            {
                var psi = new ProcessStartInfo(term) { UseShellExecute = false, WorkingDirectory = Repo };
                if (args != "") psi.ArgumentList.Add(args);
                psi.ArgumentList.Add("sh");
                psi.ArgumentList.Add(script);
                Process.Start(psi);
                return;
            }
            catch (System.ComponentModel.Win32Exception) { }       // that terminal is not installed
        }
        try { Process.Start(new ProcessStartInfo(Repo) { UseShellExecute = true }); } catch { }
    }

    /// <summary>A screen in place of the pages when the launcher cannot work (no Python environment, backend gone).</summary>
    void ShowFatal(string text, bool offerInstall)
    {
        stateTimer?.Stop();
        if (root.Children.Count == 0) BuildShell();
        tabs.IsVisible = false;                     // without the backend no page can work
        if (versionBox?.Parent is Control vp) vp.IsVisible = false;
        var box = V(14,
            Text(T("Atlas Recomp cannot start yet"), "h2"),
            Text(text),
            offerInstall ? Text(T(OperatingSystem.IsWindows() ? "Installieren.cmd sets it up (Python and the build tools); it can run again at any time."
                : "Installieren.sh sets it up (Python and the build tools); it can run again at any time."), "muted") : null);
        if (offerInstall && IsModuleError(text) && File.Exists(VenvPython))
            box.Children.Add(Btn(T("Install the missing Python modules"), "gold", async () =>
            {
                var miss = await MissingModules();
                if (miss.Count == 0) { Restart(); return; }
                if (await OfferModules(miss, false)) Restart();
            }));
        if (offerInstall)
            box.Children.Add(H(10,
                Btn(T("Run the installer"), "gold", () =>
                {
                    if (OperatingSystem.IsWindows())
                    {
                        var cmd = Path.Combine(Repo, "Installieren.cmd");
                        if (File.Exists(cmd)) Process.Start(new ProcessStartInfo(cmd) { UseShellExecute = true, WorkingDirectory = Repo });
                    }
                    else RunInTerminal(Path.Combine(Repo, "Installieren.sh"));
                    Close();
                }),
                Btn(T("Show the log"), "glass", () =>
                {
                    var log = Path.Combine(Repo, "launcher", "data", "backend.log");
                    if (File.Exists(log)) Process.Start(new ProcessStartInfo(log) { UseShellExecute = true });
                })));
        var card = Card(box, 26);
        card.MaxWidth = 640;
        pageHost.Content = Center(card);
        var shots = Environment.GetEnvironmentVariable("ATLAS_SHOTS");
        if (!string.IsNullOrEmpty(shots)) _ = ShotAndClose(shots, "00-cannot-start");
    }

    // ------------------------------------------------------------------ the shell
    void BuildShell()
    {
        root.Children.Clear();
        // the background picture with a dark veil over it, so text on it stays readable
        try
        {
            root.Children.Add(new Image { Source = new Bitmap(Img("bg.jpg")), Stretch = Stretch.UniformToFill });
        }
        catch { }
        root.Children.Add(new Border
        {
            Background = new LinearGradientBrush
            {
                StartPoint = new RelativePoint(0, 0, RelativeUnit.Relative),
                EndPoint = new RelativePoint(0, 1, RelativeUnit.Relative),
                GradientStops = { new GradientStop(Color.Parse("#E6141838"), 0), new GradientStop(Color.Parse("#99141838"), 0.35), new GradientStop(Color.Parse("#E6101330"), 1) },
            },
        });

        var dock = new DockPanel();
        dock.Children.Add(TopBar());
        DockPanel.SetDock(dock.Children[0], Dock.Top);
        pageHost.Margin = new Thickness(26, 8, 26, 18);
        dock.Children.Add(pageHost);
        root.Children.Add(dock);

        toastBox.IsVisible = false;
        toastBox.HorizontalAlignment = HorizontalAlignment.Center;
        toastBox.VerticalAlignment = VerticalAlignment.Bottom;
        toastBox.Margin = new Thickness(0, 0, 0, 26);
        toastBox.Padding = new Thickness(18, 10);
        toastBox.CornerRadius = new CornerRadius(12);
        toastBox.MaxWidth = 760;
        toastBox.BoxShadow = BoxShadows.Parse("0 8 24 0 #88000000");
        root.Children.Add(toastBox);
        root.Children.Add(overlay);
    }

    Control TopBar()
    {
        var bar = new Grid { Height = 58, ColumnDefinitions = new ColumnDefinitions("Auto,*,Auto"), Background = Brushes.Transparent };
        bar.PointerPressed += (_, e) =>
        {
            // only the bar's free space moves the window: a press on a control in it (the version list, a tab) is the
            // control's, or moving the window would swallow its click (the version list then did not open)
            for (var v = e.Source as Visual; v != null && v != bar; v = v.GetVisualParent())
                if (v is ComboBox or Button or TextBox) return;
            if (e.GetCurrentPoint(this).Properties.IsLeftButtonPressed)
            {
                if (e.ClickCount == 2) WindowState = WindowState == WindowState.Maximized ? WindowState.Normal : WindowState.Maximized;
                else BeginMoveDrag(e);
            }
        };
        Control logo;
        try { logo = brandLogo = new Image { Source = new Bitmap(gameIcon ?? Img("icon.png")), Width = 30, Height = 30 }; }
        catch { logo = new Border(); }
        var brand = new Button
        {
            Classes = { "tab" },
            Content = H(8, logo, new TextBlock { Text = "Atlas", FontSize = 17, VerticalAlignment = VerticalAlignment.Center },
                        new TextBlock { Text = "Recomp", FontSize = 17, FontWeight = FontWeight.Bold, Foreground = Brush("Gold"), VerticalAlignment = VerticalAlignment.Center }),
            Margin = new Thickness(14, 0, 10, 0),
            VerticalAlignment = VerticalAlignment.Center,
        };
        brand.Click += (_, _) => Nav("start");
        bar.Children.Add(brand);

        tabs.Children.Clear();
        foreach (var (id, label) in new[] { ("start", "Start"), ("mods", "Mods"), ("save", "Save file"), ("coop", "Co-op"), ("news", "Logbook"), ("settings", "Settings") })
        {
            var b = new Button { Content = T(label), Classes = { "tab" }, Tag = id };
            b.Click += (_, _) => Nav(id);
            tabs.Children.Add(b);
        }
        Grid.SetColumn(tabs, 1);
        bar.Children.Add(tabs);

        versionBox = new ComboBox { MinWidth = 120, VerticalAlignment = VerticalAlignment.Center };
        versionBox.SelectionChanged += async (_, _) => await VersionPicked();
        var right = H(8, new TextBlock { Text = T("Version"), VerticalAlignment = VerticalAlignment.Center, Classes = { "muted" } }, versionBox);
        right.Margin = new Thickness(0, 0, 150, 0);          // room for the window's own buttons (minimise, maximise, close)
        right.VerticalAlignment = VerticalAlignment.Center;
        Grid.SetColumn(right, 2);
        bar.Children.Add(right);
        return bar;
    }

    // ------------------------------------------------------------------ navigation
    public void Nav(string to, string? sub = null)
    {
        page = to;
        foreach (var c in tabs.Children.OfType<Button>()) c.Classes.Set("active", (string?)c.Tag == to);
        if (!built.TryGetValue(to, out var ctl))
        {
            ctl = to switch
            {
                "start" => StartPage(),
                "mods" => ModsPage(),
                "save" => SavePage(),
                "coop" => CoopPage(),
                "news" => NewsPage(),
                "settings" => SettingsPage(),
                _ => new Border(),
            };
            built[to] = ctl;
        }
        pageHost.Content = ctl;
        if (to == "mods" && sub != null) ModsView(sub);
        if (to == "mods" && sub == null) ModsView(modsCur);
        if (to == "save") _ = SaveInit();
        if (to == "settings" && sub != null) SettingsView(sub);
    }

    /// <summary>Everything is built again (after the launcher language changed).</summary>
    public void Rebuild()
    {
        built.Clear();
        S = null;
        BuildShell();
        _ = RefreshState();
        Nav(page);
    }

    // ------------------------------------------------------------------ state, version
    bool versionFilling;
    Image? brandLogo;
    string? gameIcon;                         // the game's own title icon, when the user's game files bring it

    /// <summary>The game's icon from the user's files (state "game_icon") as window icon and logo; ours otherwise.</summary>
    void ApplyGameIcon(string path)
    {
        if (path == "" || path == gameIcon || !File.Exists(path)) return;
        try
        {
            var bmp = new Bitmap(path);
            gameIcon = path;
            if (brandLogo != null) brandLogo.Source = bmp;
            Icon = new WindowIcon(path);
        }
        catch { }                             // not a picture after all: keep ours
    }

    public async Task RefreshState()
    {
        if (B == null) return;
        try { St = await B.Call("state"); }
        catch { return; }
        var vs = St.Arr("versions").ToList();
        if (versionBox != null && (versionBox.ItemCount != vs.Count || versionBox.SelectedItem == null))
        {
            versionFilling = true;
            versionBox.ItemsSource = vs.Select(v => v.S("id") + (v.B("built") ? "" : " (" + T("not built") + ")")).ToList();
            versionBox.SelectedIndex = vs.FindIndex(v => v.S("id") == St.S("version"));
            versionFilling = false;
        }
        ApplyGameIcon(St.S("game_icon"));
        StartRefresh();
    }

    async Task VersionPicked()
    {
        if (versionFilling || versionBox == null || St == null || versionBox.SelectedIndex < 0) return;
        var v = St.Arr("versions").ElementAt(versionBox.SelectedIndex).S("id");
        if (v == St.S("version")) return;
        try
        {
            await B!.Call("set", new { group = "launcher", key = "version", value = v });
            Toast(T("Version {0} chosen", v));
            S = null;
            built.Remove("save");
        }
        catch (Exception e)
        {
            Toast(e.Message, true);
        }
        versionBox.SelectedItem = null;
        await RefreshState();
    }

    // ------------------------------------------------------------------ notes and dialogs
    public void Toast(string text, bool err = false)
    {
        toastBox.Child = new TextBlock { Text = text, TextWrapping = TextWrapping.Wrap, Foreground = err ? Brushes.White : Brush("GoldInk"), FontWeight = FontWeight.SemiBold };
        toastBox.Background = err ? new SolidColorBrush(Color.Parse("#E0B3261E")) : Brush("Gold");
        toastBox.IsVisible = true;
        toastTimer?.Stop();
        toastTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(err ? 6500 : 3200) };
        toastTimer.Tick += (_, _) => { toastTimer.Stop(); toastBox.IsVisible = false; };
        toastTimer.Start();
    }

    /// <summary>A dialog over the page. Returns its body panel, to fill or change while it is open.</summary>
    /// <summary>Called once when the open dialog goes away (closed, or replaced by another dialog).</summary>
    public Action? ModalClosed;

    public StackPanel Modal(double width = 620)
    {
        var was = ModalClosed;
        ModalClosed = null;
        was?.Invoke();
        overlay.Children.Clear();
        var shade = new Border { Background = new SolidColorBrush(Color.Parse("#AA05071A")) };
        shade.PointerPressed += (_, _) => CloseModal();
        var body = new StackPanel { Spacing = 10 };
        var x = Btn("✕", "link", CloseModal);
        x.HorizontalAlignment = HorizontalAlignment.Right;
        x.VerticalAlignment = VerticalAlignment.Top;
        var g = new Grid();
        g.Children.Add(Scroll(body));
        g.Children.Add(x);
        var card = new Border
        {
            Classes = { "card" }, Padding = new Thickness(24, 20), Width = width, MaxHeight = Math.Max(300, Bounds.Height - 120),
            Background = new SolidColorBrush(Color.Parse("#F51B1F45")), Child = g,
            HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center,
            BoxShadow = BoxShadows.Parse("0 20 60 0 #AA000000"),
        };
        overlay.Children.Add(shade);
        overlay.Children.Add(card);
        overlay.IsVisible = true;
        return body;
    }

    public void CloseModal()
    {
        overlay.IsVisible = false;
        overlay.Children.Clear();
        var was = ModalClosed;
        ModalClosed = null;
        was?.Invoke();
    }

    public Task<bool> Confirm(string text, string yes = "OK")
    {
        var tcs = new TaskCompletionSource<bool>();
        var body = Modal(480);
        body.Children.Add(Text(text));
        var row = H(10, Btn(T("Cancel"), "glass", () => { CloseModal(); tcs.TrySetResult(false); }),
                        Btn(T(yes), "gold", () => { CloseModal(); tcs.TrySetResult(true); }));
        row.HorizontalAlignment = HorizontalAlignment.Right;
        row.Margin = new Thickness(0, 10, 0, 0);
        body.Children.Add(row);
        return tcs.Task;
    }

    /// <summary>Runs a backend call and shows its error as a note; null when it failed.</summary>
    public async Task<JsonNode?> Try(string method, object? args = null)
    {
        try { return await B!.Call(method, args) ?? new JsonObject(); }
        catch (Exception e)
        {
            Toast(e.Message, true);
            _ = OfferModulesAfter(e.Message);
            return null;
        }
    }

    public void OpenFolder(string what, string? id = null) => _ = Try("open", new { what, id });
}
