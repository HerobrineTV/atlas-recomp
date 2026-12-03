using System;
using System.Threading;
using Avalonia;

namespace AtlasRecomp;

internal static class Program
{
    [STAThread]
    public static int Main(string[] args)
    {
        // one launcher at a time: a second start only brings nothing up twice
        using var single = new Mutex(true, @"Local\AtlasRecompLauncher", out bool first);
        bool check = !string.IsNullOrEmpty(Environment.GetEnvironmentVariable("ATLAS_SHOTS"));     // page checks run beside it
        if (!first && Environment.GetEnvironmentVariable("ATLAS_RESTART") == "1")
        {
            // started again by the launcher itself: wait until the old window has closed
            Environment.SetEnvironmentVariable("ATLAS_RESTART", null);
            try { first = single.WaitOne(TimeSpan.FromSeconds(15)); }
            catch (AbandonedMutexException) { first = true; }
        }
        if (!first && !check)
            return 0;
        return BuildAvaloniaApp().StartWithClassicDesktopLifetime(args);
    }

    public static AppBuilder BuildAvaloniaApp() =>
        AppBuilder.Configure<App>().UsePlatformDetect().WithInterFont().LogToTrace();
}
