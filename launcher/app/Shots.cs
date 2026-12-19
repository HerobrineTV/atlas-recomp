using System;
using System.IO;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Media.Imaging;

namespace AtlasRecomp;

public partial class MainWindow
{
    /// <summary>
    /// A check of every page for development: with ATLAS_SHOTS=&lt;folder&gt; the window goes through the pages by itself,
    /// saves a picture of each one into that folder and closes. Nothing is changed (no button that writes is pressed).
    /// </summary>
    async Task ShotAndClose(string dir, string name)
    {
        Directory.CreateDirectory(dir);
        await Task.Delay(1500);
        using var bmp = new RenderTargetBitmap(new PixelSize((int)Bounds.Width, (int)Bounds.Height));
        bmp.Render(this);
        bmp.Save(Path.Combine(dir, name + ".png"));
        Close();
    }

    /// <summary>One picture of the window into the ATLAS_SHOTS folder (for dialogs that show before the pages).</summary>
    async Task SaveShot(string name, int wait = 1500)
    {
        var dir = Environment.GetEnvironmentVariable("ATLAS_SHOTS");
        if (string.IsNullOrEmpty(dir)) return;
        Directory.CreateDirectory(dir);
        await Task.Delay(wait);
        using var bmp = new RenderTargetBitmap(new PixelSize((int)Bounds.Width, (int)Bounds.Height));
        bmp.Render(this);
        bmp.Save(Path.Combine(dir, name + ".png"));
    }

    async Task TakeShots(string dir)
    {
        Directory.CreateDirectory(dir);
        async Task Shot(string name, int wait = 1800)
        {
            await Task.Delay(wait);
            var size = new PixelSize((int)Bounds.Width, (int)Bounds.Height);
            using var bmp = new RenderTargetBitmap(size);
            bmp.Render(this);
            bmp.Save(Path.Combine(dir, name + ".png"));
        }
        await Shot("01-start", 2500);
        Nav("mods", "browse"); await Shot("02-mods-browse", 6000);
        Nav("mods", "installed"); await Shot("03-mods-installed");
        Nav("mods", "dev"); await Shot("04-mods-dev");
        Nav("save"); await Task.Delay(1200); await SaveLoad(); await Shot("05-save-overview");
        saveTab = "all"; SetSeg(saveTabs, "all"); RenderSave(); await Shot("06-save-all");
        saveTab = "achievements"; SetSeg(saveTabs, "achievements"); RenderSave(); await Shot("07-save-achievements", 3000);
        saveTab = "backups"; SetSeg(saveTabs, "backups"); RenderSave(); await Shot("08-save-backups");
        Nav("coop"); await Shot("09-coop");
        Nav("news"); await Shot("10-news");
        int i = 11;
        foreach (var (id, _, _) in SetSections)
        {
            Nav("settings", id);
            await Shot($"{i++}-settings-{id}");
            if (id == "controls")                              // a long page: its end too
            {
                foreach (var v in Avalonia.VisualTree.VisualExtensions.GetVisualDescendants(this)) if (v is ScrollViewer sv) sv.ScrollToEnd();
                await Shot("settings-controls-end", 900);
            }
        }
        await SetupDialog(true); await Shot($"{i++}-setup-dialog");
        UpdateDialog(System.Text.Json.Nodes.JsonNode.Parse("{\"latest\":\"0.6.1\",\"current\":\"0.6.0\",\"notes\":\"- Example: a note of the release\"}")!);
        await Shot($"{i++}-update-available");
        await AfterUpdateOffer(System.Text.Json.Nodes.JsonNode.Parse("{\"from\":\"0.6.0\",\"to\":\"0.6.1\",\"notes\":\"- Example: a note of the release\",\"game_files\":\"D:/Games/Example\"}")!);
        await Shot($"{i++}-after-update");
        CloseModal();
        // the controller path (Gamepad.cs PadPress, as a pad would call it): down x4 on the start page, then RB, then B
        Nav("start"); await Task.Delay(600);
        var trail = new System.Text.StringBuilder();
        for (int k = 0; k < 4; k++)
        {
            PadPress(1); await Task.Delay(150);
            var f = FocusManager?.GetFocusedElement() as Control;
            trail.AppendLine($"{k}: {f?.GetType().Name} {(f as ContentControl)?.Content} {f?.Bounds}");
        }
        File.WriteAllText(Path.Combine(dir, "pad-focus.txt"), trail.ToString());
        await Shot($"{i++}-pad-focus", 900);
        PadPress(7); await Shot($"{i++}-pad-rb", 1500);
        Close();
    }
}
