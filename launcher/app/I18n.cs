using System.Collections.Generic;
using System.IO;
using System.Text.Json;

namespace AtlasRecomp;

/// <summary>
/// Launcher languages. The texts in the code are English; launcher/i18n_de.json maps them to German.
/// T("text {0}", x) gives the text in the chosen language with {0}, {1}, ... filled in.
/// </summary>
public static class I18n
{
    public static string Lang { get; private set; } = "en";
    static Dictionary<string, string> de = new();

    public static void Load(string repo, string lang)
    {
        Lang = lang == "de" ? "de" : "en";
        try
        {
            var p = Path.Combine(repo, "launcher", "i18n_de.json");
            de = JsonSerializer.Deserialize<Dictionary<string, string>>(File.ReadAllText(p)) ?? new();
        }
        catch
        {
            de = new();
        }
    }

    public static string T(string s, params object?[] a)
    {
        var r = Lang == "de" && de.TryGetValue(s, out var g) ? g : s;
        for (int i = 0; i < a.Length; i++)
            r = r.Replace("{" + i + "}", a[i]?.ToString() ?? "");
        return r;
    }
}
