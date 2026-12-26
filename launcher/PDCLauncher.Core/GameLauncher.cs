using System.Diagnostics;

namespace PDCLauncher.Core;

public static class GameLauncher
{
    /// <summary>
    /// Locate pdc_protour.exe: explicit path, then next to the launcher (release layout:
    /// game\pdc_protour.exe or ./pdc_protour.exe), then walk up to the dev repo's out/build.
    /// </summary>
    public static string? FindGameExe(string configured)
    {
        if (!string.IsNullOrWhiteSpace(configured) && File.Exists(configured))
            return configured;

        var launcherDir = AppContext.BaseDirectory;
        foreach (var rel in new[] { Path.Combine("game", "pdc_protour.exe"), "pdc_protour.exe" })
        {
            var p = Path.Combine(launcherDir, rel);
            if (File.Exists(p)) return p;
        }

        var envDir = Environment.GetEnvironmentVariable("PDC_GAME_DIR");
        if (!string.IsNullOrWhiteSpace(envDir))
        {
            var found = ProbeDir(envDir);
            if (found != null) return found;
        }

        var dir = new DirectoryInfo(launcherDir);
        for (var i = 0; i < 8 && dir != null; i++, dir = dir.Parent)
        {
            var found = ProbeDir(dir.FullName);
            if (found != null) return found;
        }
        return null;
    }

    private static string? ProbeDir(string root)
    {
        foreach (var cfg in new[] { "Release", "Debug" })
        {
            var p = Path.Combine(root, "out", "build", "win-amd64", cfg, "pdc_protour.exe");
            if (File.Exists(p)) return p;
        }
        var direct = Path.Combine(root, "pdc_protour.exe");
        return File.Exists(direct) ? direct : null;
    }

    private static ProcessStartInfo CreateStartInfo(string configuredExe, string gameDataPath)
    {
        var exe = FindGameExe(configuredExe) ?? throw new ServerException(
            "pdc_protour.exe not found (run from the release folder or set game_exe in %APPDATA%\\PDCProTour\\launcher.json)");
        var psi = new ProcessStartInfo
        {
            FileName = exe,
            WorkingDirectory = Path.GetDirectoryName(exe)!,
            UseShellExecute = false,
            // --title.game_root accepts an extracted folder or an Xbox 360 disc image directly.
            Arguments = $"--title.game_root=\"{gameDataPath}\" --hid.mnk_mode=true",
        };
        // Never inherit stale online switches from the calling shell.
        foreach (var key in psi.Environment.Keys.Where(k => k.StartsWith("PDC_ONLINE_", StringComparison.OrdinalIgnoreCase)).ToList())
            psi.Environment.Remove(key);
        return psi;
    }

    public static Process? Launch(string accountName, string xuid, string server, string token, string configuredExe, string gameDataPath)
    {
        var psi = CreateStartInfo(configuredExe, gameDataPath);
        var sessionDir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData),
            "PDCProTour", "session");
        Directory.CreateDirectory(sessionDir);

        psi.Environment["PDC_ONLINE_EXPERIMENT"] = "1";
        psi.Environment["PDC_ONLINE_SERVER"] = server;
        psi.Environment["PDC_ONLINE_TOKEN"] = token;
        psi.Environment["PDC_ONLINE_NAME"] = accountName;
        psi.Environment["PDC_ONLINE_XUID"] = xuid;
        psi.Environment["PDC_ONLINE_DL"] = "zeros";
        psi.Environment["PDC_ONLINE_FRIENDS"] = "ok";
        psi.Environment["PDC_ONLINE_DIR"] = sessionDir;
        return Process.Start(psi);
    }

    public static Process? LaunchOffline(string configuredExe, string gameDataPath)
    {
        return Process.Start(CreateStartInfo(configuredExe, gameDataPath));
    }
}
