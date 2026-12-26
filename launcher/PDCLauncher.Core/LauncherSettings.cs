using System.Text.Json;

namespace PDCLauncher.Core;

public sealed class LauncherSettings
{
    public string Server { get; set; } = "darts.joaovicente.dev:27020";
    public string GameExe { get; set; } = "";
    public string InstallDir { get; set; } = "";
    public string GameDataDir { get; set; } = "";
    public string Token { get; set; } = "";
    public string LastUser { get; set; } = "";

    // Game display / start options.
    public string DisplayMode { get; set; } = "Borderless";   // Borderless | Exclusive | Windowed
    public string Resolution { get; set; } = "";              // WxH; empty means desktop resolution
    public string RenderQuality { get; set; } = "Balanced";   // Performance | Balanced | High | Ultra
    public bool VSync { get; set; } = true;
    public bool SkipIntro { get; set; } = false;

    private static string FilePath =>
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData),
            "PDCProTour", "launcher.json");

    public static LauncherSettings Load()
    {
        try
        {
            if (File.Exists(FilePath))
                return JsonSerializer.Deserialize<LauncherSettings>(File.ReadAllText(FilePath)) ?? new();
        }
        catch
        {
            // fall back to defaults
        }
        return new LauncherSettings();
    }

    public void Save()
    {
        try
        {
            Directory.CreateDirectory(Path.GetDirectoryName(FilePath)!);
            File.WriteAllText(FilePath, JsonSerializer.Serialize(this, new JsonSerializerOptions { WriteIndented = true }));
        }
        catch
        {
            // settings persistence is best-effort
        }
    }
}
