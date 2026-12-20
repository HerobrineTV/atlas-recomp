using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Net.Http;
using System.Text;
using System.Text.Json.Nodes;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Media.Imaging;
using Avalonia.Threading;
using static AtlasRecomp.I18n;

namespace AtlasRecomp;

/// <summary>Small builders for the launcher's controls, so the pages read like the layout they make.</summary>
public static class Ui
{
    public static IBrush Brush(string key) =>
        Application.Current!.TryGetResource(key, null, out var v) && v is IBrush b ? b : Brushes.White;

    /// <summary>The text without a symbol at its start that no font of this system has (Linux without an emoji font would
    /// draw an empty box). Windows has them all.</summary>
    public static string Sym(string text)
    {
        if (OperatingSystem.IsWindows() || text.Length < 2 || !Rune.TryGetRuneAt(text, 0, out var r) || r.Value < 0x2300) return text;
        if (!symbols.TryGetValue(r.Value, out var has))
            symbols[r.Value] = has = FontManager.Current.TryMatchCharacter(r.Value, FontStyle.Normal, FontWeight.Normal,
                FontStretch.Normal, null, null, out _);
        var rest = text[r.Utf16SequenceLength..].TrimStart();
        return has || rest == "" ? text : rest;
    }
    static readonly ConcurrentDictionary<int, bool> symbols = new();

    public static TextBlock Text(string text, params string[] classes)
    {
        var t = new TextBlock { Text = Sym(text), TextWrapping = TextWrapping.Wrap };
        foreach (var c in classes) t.Classes.Add(c);
        return t;
    }

    public static Button Btn(string text, string cls, Action onClick)
    {
        var b = new Button { Content = Sym(text) };
        foreach (var c in cls.Split(' ', StringSplitOptions.RemoveEmptyEntries)) b.Classes.Add(c);
        b.Click += (_, _) => onClick();
        return b;
    }

    public static Border Card(Control child, double pad = 16) =>
        new() { Classes = { "card" }, Child = child, Padding = new Thickness(pad) };

    public static StackPanel V(double spacing, params Control?[] kids)
    {
        var s = new StackPanel { Spacing = spacing };
        foreach (var k in kids) if (k != null) s.Children.Add(k);
        return s;
    }

    public static StackPanel H(double spacing, params Control?[] kids)
    {
        var s = new StackPanel { Orientation = Orientation.Horizontal, Spacing = spacing };
        foreach (var k in kids) if (k != null) s.Children.Add(k);
        return s;
    }

    /// <summary>A small coloured label (good / warn / bad / plain).</summary>
    public static Border Tag(string text, string kind = "")
    {
        var b = new Border { Classes = { "tag" }, Child = new TextBlock { Text = Sym(text) } };
        if (kind != "") b.Classes.Add(kind);
        return b;
    }

    /// <summary>A settings row: label (and a smaller line under it) on the left, the control on the right.</summary>
    public static Control Row(string label, string sub, Control control)
    {
        var g = new Grid { ColumnDefinitions = new ColumnDefinitions("*,Auto") };
        var left = V(2, Text(T(label), "h3"));
        left.Children[0].SetValue(TextBlock.FontSizeProperty, 14.5);
        if (!string.IsNullOrEmpty(sub)) left.Children.Add(Text(T(sub), "muted", "small"));
        left.Margin = new Thickness(0, 0, 18, 0);
        left.VerticalAlignment = VerticalAlignment.Center;
        control.VerticalAlignment = VerticalAlignment.Center;
        Grid.SetColumn(control, 1);
        g.Children.Add(left);
        g.Children.Add(control);
        return new Border { Classes = { "row" }, Child = g };
    }

    /// <summary>Segmented buttons: one of a few values.</summary>
    public static Control Seg(IEnumerable<(string Value, string Label)> opts, string current, Action<string> pick)
    {
        var p = new WrapPanel();
        var buttons = new List<Button>();
        foreach (var (v, l) in opts)
        {
            var b = new Button { Content = T(l), Classes = { "seg" }, Tag = v };
            if (v == current) b.Classes.Add("active");
            b.Click += (_, _) =>
            {
                foreach (var x in buttons) x.Classes.Set("active", x == b);
                pick(v);
            };
            buttons.Add(b);
            p.Children.Add(b);
        }
        return p;
    }

    public static ComboBox Combo(IEnumerable<(string Value, string Label)> opts, string current, Action<string> pick, bool translate = true)
    {
        var list = opts.ToList();
        var cb = new ComboBox { ItemsSource = list.Select(o => translate ? T(o.Label) : o.Label).ToList(), MinWidth = 190 };
        cb.SelectedIndex = Math.Max(0, list.FindIndex(o => o.Value == current));
        cb.SelectionChanged += (_, _) =>
        {
            if (cb.SelectedIndex >= 0) pick(list[cb.SelectedIndex].Value);
        };
        return cb;
    }

    public static ToggleSwitch Switch(bool on, Action<bool> toggled)
    {
        var s = new ToggleSwitch { IsChecked = on, OnContent = "", OffContent = "", MinWidth = 0 };
        s.IsCheckedChanged += (_, _) => toggled(s.IsChecked == true);
        return s;
    }

    /// <summary>A slider with its value shown next to it; the value is passed on when the slider rests.</summary>
    public static Control Range(double min, double max, double step, double value, Func<double, string> fmt, Action<double> commit)
    {
        var s = new Slider { Minimum = min, Maximum = max, SmallChange = step, LargeChange = step, TickFrequency = step,
                             IsSnapToTickEnabled = true, Value = value, Width = 200 };
        var o = new TextBlock { Text = fmt(value), MinWidth = 54, VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(10, 0, 0, 0) };
        var timer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(450) };
        timer.Tick += (_, _) => { timer.Stop(); commit(s.Value); };
        s.PropertyChanged += (_, e) =>
        {
            if (e.Property != RangeBase.ValueProperty) return;
            o.Text = fmt(s.Value);
            timer.Stop();
            timer.Start();
        };
        return H(0, s, o);
    }

    public static Control Spinner(string text) =>
        H(10, new TextBlock { Text = "⏳", IsVisible = Sym("⏳ x") != "x", VerticalAlignment = VerticalAlignment.Center }, Text(text, "muted"));

    public static Control Empty(string text) =>
        new Border { Padding = new Thickness(20, 34), Child = new TextBlock { Text = text, TextWrapping = TextWrapping.Wrap, TextAlignment = TextAlignment.Center, Classes = { "muted" } } };

    public static ScrollViewer Scroll(Control c) =>
        new() { Content = c, HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled, VerticalScrollBarVisibility = ScrollBarVisibility.Auto };

    // ------------------------------------------------------------ formats
    public static string FmtTime(double s)
    {
        long n = (long)Math.Round(s);
        long hh = n / 3600, mm = n % 3600 / 60;
        return hh > 0 ? T("{0} h {1} min", hh, mm) : T("{0} min", mm);
    }

    public static string FmtSize(double b) =>
        b > 1048576 ? (b / 1048576).ToString("0.0", CultureInfo.InvariantCulture) + " MB" : Math.Max(1, Math.Round(b / 1024)) + " KB";

    public static string FmtDate(double unix)
    {
        if (unix <= 0) return "–";
        var d = DateTimeOffset.FromUnixTimeSeconds((long)unix).ToLocalTime();
        return d.ToString("d MMM yyyy", CultureInfo.GetCultureInfo(Lang == "de" ? "de-DE" : "en-GB"));
    }

    // ------------------------------------------------------------ JSON
    public static string S(this JsonNode? n, string key, string def = "")
    {
        var v = n?[key];
        if (v == null) return def;
        return v is JsonValue jv && jv.TryGetValue<string>(out var s) ? s : v.ToJsonString().Trim('"');
    }

    public static double D(this JsonNode? n, string key, double def = 0)
    {
        var v = n?[key];
        if (v is JsonValue jv)
        {
            if (jv.TryGetValue<double>(out var d)) return d;
            if (jv.TryGetValue<string>(out var s) && double.TryParse(s, NumberStyles.Float, CultureInfo.InvariantCulture, out d)) return d;
            if (jv.TryGetValue<bool>(out var b)) return b ? 1 : 0;
        }
        return def;
    }

    public static bool B(this JsonNode? n, string key) =>
        n?[key] is JsonValue jv && (jv.TryGetValue<bool>(out var b) ? b : jv.TryGetValue<double>(out var d) && d != 0);

    public static IEnumerable<JsonNode> Arr(this JsonNode? n, string? key = null)
    {
        var a = key == null ? n as JsonArray : n?[key] as JsonArray;
        return a == null ? [] : a.Where(x => x != null).Select(x => x!);
    }

    // ------------------------------------------------------------ pictures
    static readonly HttpClient http = new() { Timeout = TimeSpan.FromSeconds(20) };
    static readonly ConcurrentDictionary<string, Task<Bitmap?>> pics = new();

    static Ui() => http.DefaultRequestHeaders.UserAgent.ParseAdd("AtlasRecompLauncher/1.0");

    public static Task<Bitmap?> Picture(string url, int width = 320) => pics.GetOrAdd(url + "|" + width, _ => Task.Run(async () =>
    {
        try
        {
            if (File.Exists(url))
            {
                using var f = File.OpenRead(url);
                return Bitmap.DecodeToWidth(f, width);
            }
            var u = new Uri(url);
            if (u.Scheme != "https") return null;
            var bytes = await http.GetByteArrayAsync(u);
            using var ms = new MemoryStream(bytes);
            return Bitmap.DecodeToWidth(ms, width);
        }
        catch
        {
            return null;
        }
    }));

    /// <summary>A picture box that fills in when the picture has loaded (or shows the fallback letter).</summary>
    public static Border Thumb(string url, double w, double h, string fallback = "")
    {
        var img = new Image { Stretch = Stretch.UniformToFill };
        var b = new Border
        {
            Width = w, Height = h, CornerRadius = new CornerRadius(12), ClipToBounds = true,
            Background = new SolidColorBrush(Color.Parse("#33000000")),
            Child = string.IsNullOrEmpty(url)
                ? new TextBlock { Text = fallback, FontSize = h / 2.4, FontWeight = FontWeight.Bold, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center }
                : img,
        };
        if (!string.IsNullOrEmpty(url))
            _ = Picture(url, (int)(w * 2)).ContinueWith(t =>
            {
                if (t.Result != null) Dispatcher.UIThread.Post(() => img.Source = t.Result);
            });
        return b;
    }
}
