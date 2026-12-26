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
