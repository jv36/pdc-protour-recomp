using System.Diagnostics;

namespace PDCLauncher.Core;

public static class GameLauncher
{
    /// <summary>Locate pdc_protour.exe: explicit path, then walk up from the launcher to the repo root.</summary>
    public static string? FindGameExe(string configured)
    {
        if (!string.IsNullOrWhiteSpace(configured) && File.Exists(configured))
            return configured;

        var envDir = Environment.GetEnvironmentVariable("PDC_GAME_DIR");
        if (!string.IsNullOrWhiteSpace(envDir))
        {
            var found = ProbeDir(envDir);
            if (found != null) return found;
        }

        var dir = new DirectoryInfo(AppContext.BaseDirectory);
        for (var i = 0; i < 8 && dir != null; i++, dir = dir.Parent)
        {
            var found = ProbeDir(dir.FullName);
            if (found != null) return found;
        }
        return null;
    }

    private static string? ProbeDir(string root)
    {
        foreach (var cfg in new[] { "Debug", "Release" })
        {
            var p = Path.Combine(root, "out", "build", "win-amd64", cfg, "pdc_protour.exe");
            if (File.Exists(p)) return p;
        }
        var direct = Path.Combine(root, "pdc_protour.exe");
        return File.Exists(direct) ? direct : null;
    }

    /// <summary>Game root is the directory containing "assets" (repo root for the dev build).</summary>
    private static string? FindGameRoot(string exePath)
    {
        var dir = new DirectoryInfo(Path.GetDirectoryName(exePath)!);
        for (var i = 0; i < 8 && dir != null; i++, dir = dir.Parent)
        {
            if (Directory.Exists(Path.Combine(dir.FullName, "assets")))
                return dir.FullName;
        }
        return Path.GetDirectoryName(exePath);
    }

    private static ProcessStartInfo CreateStartInfo(string configuredExe)
    {
        var exe = FindGameExe(configuredExe) ?? throw new ServerException(
            "pdc_protour.exe not found (set game_exe in %APPDATA%\\PDCProTour\\launcher.json)");
        var root = FindGameRoot(exe);
        var psi = new ProcessStartInfo
        {
            FileName = exe,
            WorkingDirectory = root,
            UseShellExecute = false,
            Arguments = "--title.game_root=assets --hid.mnk_mode=true",
        };
        // Never inherit stale online switches from the calling shell.
        foreach (var key in psi.Environment.Keys.Where(k => k.StartsWith("PDC_ONLINE_", StringComparison.OrdinalIgnoreCase)).ToList())
            psi.Environment.Remove(key);
        return psi;
    }

    public static Process? Launch(string accountName, string xuid, string server, string token, string configuredExe)
    {
        var psi = CreateStartInfo(configuredExe);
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

    public static Process? LaunchOffline(string configuredExe)
    {
        return Process.Start(CreateStartInfo(configuredExe));
    }
}
