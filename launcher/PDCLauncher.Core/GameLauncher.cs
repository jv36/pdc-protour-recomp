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

    private static bool IsValidResolution(string? text)
    {
        if (string.IsNullOrWhiteSpace(text)) return false;
        var parts = text.Split('x', 'X');
        return parts.Length == 2
            && int.TryParse(parts[0], out var w) && int.TryParse(parts[1], out var h)
            && w >= 640 && w <= 4095 && h >= 480 && h <= 4095;
    }

    private static void AddSettingFlags(ProcessStartInfo psi, LauncherSettings settings)
    {
        // Settings from the launcher overlay the ReXGlue defaults. All flags are plain
        // ReXGlue runtime settings, so new options can be added as extra entries here.
        switch (settings.DisplayMode)
        {
            case "Windowed":
                psi.ArgumentList.Add("--no-ui.fullscreen");
                psi.ArgumentList.Add("--no-ui.fullscreen_exclusive");
                break;
            case "Exclusive":
                psi.ArgumentList.Add("--ui.fullscreen=true");
                psi.ArgumentList.Add("--ui.fullscreen_exclusive=true");
                break;
            default: // Borderless fullscreen (ReXGlue default)
                psi.ArgumentList.Add("--ui.fullscreen=true");
                psi.ArgumentList.Add("--no-ui.fullscreen_exclusive");
                break;
        }

        if (IsValidResolution(settings.Resolution))
        {
            // ui.resolution sets the video mode the title renders at and the window size
            // when running windowed.
            psi.ArgumentList.Add($"--ui.resolution={settings.Resolution}");
        }

        switch (settings.RenderQuality)
        {
            case "Performance":
                psi.ArgumentList.Add("--gpu.resolution_scale_x=1");
                psi.ArgumentList.Add("--gpu.resolution_scale_y=1");
                psi.ArgumentList.Add("--no-gpu.xenos.native_2x_msaa");
                psi.ArgumentList.Add("--gpu.xenos.swap_post_effect=none");
                break;
            case "High":
                psi.ArgumentList.Add("--gpu.resolution_scale_x=2");
                psi.ArgumentList.Add("--gpu.resolution_scale_y=2");
                psi.ArgumentList.Add("--gpu.xenos.swap_post_effect=fxaa");
                break;
            case "Ultra":
                psi.ArgumentList.Add("--gpu.resolution_scale_x=2");
                psi.ArgumentList.Add("--gpu.resolution_scale_y=2");
                psi.ArgumentList.Add("--gpu.xenos.swap_post_effect=fxaa_extreme");
                psi.ArgumentList.Add("--gpu.anisotropic_override=5");
                break;
            default: // Balanced = stock ReXGlue settings
                break;
        }

        if (!settings.VSync)
        {
            psi.ArgumentList.Add("--no-gpu.vsync");
        }
    }

    private static ProcessStartInfo CreateStartInfo(string configuredExe, string gameDataPath,
        LauncherSettings? settings)
    {
        settings ??= new LauncherSettings();
        var exe = FindGameExe(configuredExe) ?? throw new ServerException(
            "pdc_protour.exe not found (run from the release folder or set game_exe in %APPDATA%\\PDCProTour\\launcher.json)");
        var psi = new ProcessStartInfo
        {
            FileName = exe,
            WorkingDirectory = Path.GetDirectoryName(exe)!,
            UseShellExecute = false,
        };
        // --title.game_root accepts an extracted folder or an Xbox 360 disc image directly.
        psi.ArgumentList.Add($"--title.game_root={gameDataPath}");
        psi.ArgumentList.Add("--hid.mnk_mode=true");
        AddSettingFlags(psi, settings);

        // Never inherit stale online/intro/mod switches from the calling shell; the launcher
        // owns these (mods are selected through the mods/ folder + active.txt).
        foreach (var key in psi.Environment.Keys.Where(k =>
                     k.StartsWith("PDC_ONLINE_", StringComparison.OrdinalIgnoreCase) ||
                     string.Equals(k, "PDC_SKIP_INTRO", StringComparison.OrdinalIgnoreCase) ||
                     string.Equals(k, "PDC_MODS_DIR", StringComparison.OrdinalIgnoreCase) ||
                     string.Equals(k, "PDC_SET_BREAK_SONG", StringComparison.OrdinalIgnoreCase) ||
                     string.Equals(k, "PDC_180_SONG", StringComparison.OrdinalIgnoreCase) ||
                     string.Equals(k, "PDC_DUMP_IMAGE", StringComparison.OrdinalIgnoreCase)).ToList())
            psi.Environment.Remove(key);
        if (settings.SkipIntro)
        {
            psi.Environment["PDC_SKIP_INTRO"] = "1";
        }
        return psi;
    }

    public static Process? Launch(string accountName, string xuid, string server, string token,
        string configuredExe, string gameDataPath, LauncherSettings? settings = null,
        int? mode = null, int? sets = null, int? legs = null)
    {
        var psi = CreateStartInfo(configuredExe, gameDataPath, settings);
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
        if (mode.HasValue && mode.Value >= 0 && mode.Value <= 18)
            psi.Environment["PDC_ONLINE_MODE"] = mode.Value.ToString();
        if (sets.HasValue && sets.Value > 0)
            psi.Environment["PDC_ONLINE_SETS"] = sets.Value.ToString();
        if (legs.HasValue && legs.Value > 0)
            psi.Environment["PDC_ONLINE_LEGS"] = legs.Value.ToString();
        return Process.Start(psi);
    }

    public static Process? LaunchOffline(string configuredExe, string gameDataPath,
        LauncherSettings? settings = null)
    {
        return Process.Start(CreateStartInfo(configuredExe, gameDataPath, settings));
    }
}
