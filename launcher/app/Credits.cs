using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;
using static AtlasRecomp.I18n;
using static AtlasRecomp.Ui;

namespace AtlasRecomp;

/// <summary>Settings → Credits: who made Atlas Recomp, and the projects and tools it would not exist without.</summary>
public partial class MainWindow
{
    // name, what it gave, licence (as the project states it)
    static readonly (string Name, string What, string Licence)[] Foundations =
    [
        ("Coz-0 – smo-recomp", "The static recompilation this project is built on: lifter, runtime, renderer", "GPL-3.0"),
        ("Denkishi – ssbu-recomp", "The design and runtime smo-recomp builds on", ""),
        ("nmqx – smo-recomp fork", "Frame generation (frame interpolation with the GPU's optical flow)", "GPL-3.0"),
        ("OdysseyDecomp", "Function names for the optional comparison with the decompilation", ""),
    ];

    static readonly (string Name, string What)[] Tools =
    [
        ("LLVM / clang", "compiles the translated code"),
        ("xwin (Jake Shadle)", "fetches just Microsoft's C runtime and Windows SDK for the build"),
        ("Vulkan SDK, glslang / shaderc", "graphics and shader translation"),
        ("SDL3", "window, input and audio"),
        ("Unicorn, Capstone", "CPU emulation and disassembly for the checks"),
        ("Avalonia, .NET", "this launcher window"),
        ("Python", "tools and the launcher's background process"),
        ("lz4, zstandard, NumPy, Pillow, PyYAML", "reading your own game files"),
        ("Microsoft WebView2", "the in-game help pages"),
        ("Steamworks SDK", "lobbies and networking for co-op"),
    ];

    Control CreditsView()
    {
        var name = new TextBlock
        {
            Text = "HerobrineTVv", FontSize = 52, FontWeight = FontWeight.Black, Foreground = Brush("Gold"),
            HorizontalAlignment = HorizontalAlignment.Center,
        };
        var hero = new Border
        {
            Classes = { "card" }, Padding = new Thickness(24, 26), BorderBrush = Brush("Gold"), BorderThickness = new Thickness(2),
            Child = V(6,
                Centered(Text(T("Atlas Recomp is made by"), "muted")),
                name,
                Centered(Text(T("PC port, launcher, co-op, modding API and everything around it"), "h3"))),
        };

        var found = new StackPanel { Spacing = 0 };
        foreach (var (n, what, lic) in Foundations)
            found.Children.Add(Row(n, what, lic == "" ? new Control() : Tag(lic, "")));

        var tools = new StackPanel { Spacing = 0 };
        foreach (var (n, what) in Tools)
            tools.Children.Add(Row(n, what, new Control()));

        return V(14,
            hero,
            Group("Without them it would not have been possible", found),
            Group("Tools and libraries", tools),
            Group("Thank you", new Border
            {
                Padding = new Thickness(6, 8),
                Child = V(8,
                    Text(T("To everyone who tested builds, sent logs and screenshots and waited through the first shader preparation.")),
                    Text(T("Atlas Recomp is free software under the GNU GPL 3.0 (see LICENSE): you may use, change and share it under its terms. The licences of the tools above apply to them."), "legal")),
            }));
    }

    static Control Centered(Control c)
    {
        c.HorizontalAlignment = HorizontalAlignment.Center;
        if (c is TextBlock t) t.TextAlignment = TextAlignment.Center;
        return c;
    }
}
