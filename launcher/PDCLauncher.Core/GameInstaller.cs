using System.Diagnostics;

namespace PDCLauncher.Core;

/// <summary>
/// Installs the game into a user-chosen folder: copies the runtime payload (pdc_protour.exe +
/// DLLs + extract-xiso.exe) and puts the game data in &lt;install&gt;\assets (extracted from a
/// disc image or copied from an extracted folder). Updates only refresh the payload binaries;
/// the installed assets and cache are left untouched.
/// </summary>
public static class GameInstaller
{
    public const string AssetsFolder = "assets";

    public static string PayloadDir
    {
        get
        {
            var env = Environment.GetEnvironmentVariable("PDC_LAUNCHER_PAYLOAD");
            if (!string.IsNullOrWhiteSpace(env)) return env;
            return Path.Combine(AppContext.BaseDirectory, "payload");
        }
    }

    public static bool HasPayload =>
        File.Exists(Path.Combine(PayloadDir, "pdc_protour.exe")) &&
        File.Exists(Path.Combine(PayloadDir, "extract-xiso.exe"));

    public static string DefaultInstallDir()
    {
        var docs = Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments);
        return Path.Combine(docs, "PDC Pro Tour Recomp");
    }

    /// <summary>Resolve the playable layout: installed folder first, then dev-repo fallback.</summary>
    public static (string? Exe, string? Data) Resolve(LauncherSettings settings)
    {
        if (!string.IsNullOrWhiteSpace(settings.InstallDir))
        {
            var exe = Path.Combine(settings.InstallDir, "pdc_protour.exe");
            var assets = Path.Combine(settings.InstallDir, AssetsFolder);
            if (File.Exists(exe) && File.Exists(Path.Combine(assets, "default.xex")))
                return (exe, assets);
            return (null, null); // an install dir was chosen but is incomplete: run setup again
        }
        // Development fallback when running from the repository (no install dir configured).
        var data = GameData.Resolve(settings.GameDataDir);
        var devExe = GameLauncher.FindGameExe(settings.GameExe);
        return data != null && devExe != null ? (devExe, data) : (null, null);
    }

    public static async Task InstallAsync(string sourcePath, string installDir, IProgress<string> progress,
        CancellationToken ct = default)
    {
        var check = GameData.Validate(sourcePath);
        if (!check.Ok) throw new ServerException(check.Message);
        if (!HasPayload)
            throw new ServerException("Launcher payload folder is missing (extract the whole release zip).");

        var src = check.Path;
        installDir = Path.GetFullPath(installDir);
        Directory.CreateDirectory(installDir);

        progress.Report("Copying game binaries...");
        CopyPayload(installDir, progress, ct);

        var assets = Path.Combine(installDir, AssetsFolder);
        if (Directory.Exists(src))
        {
            if (!string.Equals(Path.GetFullPath(src).TrimEnd('\\'), assets.TrimEnd('\\'), StringComparison.OrdinalIgnoreCase))
            {
                var files = Directory.GetFiles(src, "*", SearchOption.AllDirectories);
                Directory.CreateDirectory(assets);
                for (var i = 0; i < files.Length; i++)
                {
                    ct.ThrowIfCancellationRequested();
                    var rel = Path.GetRelativePath(src, files[i]);
                    var dst = Path.Combine(assets, rel);
                    Directory.CreateDirectory(Path.GetDirectoryName(dst)!);
                    File.Copy(files[i], dst, true);
                    if (i % 32 == 0 || i == files.Length - 1)
                        progress.Report($"Copying game files... {i + 1}/{files.Length}");
                }
            }
        }
        else
        {
            progress.Report("Extracting game image...");
            var extract = Path.Combine(PayloadDir, "extract-xiso.exe");
            Directory.CreateDirectory(assets);
            await RunExtractXisoAsync(extract, src, assets, progress, ct).ConfigureAwait(false);
        }

        if (!File.Exists(Path.Combine(assets, "default.xex")))
            throw new ServerException("Install finished but default.xex was not found in the install folder.");
        if (!File.Exists(Path.Combine(installDir, "pdc_protour.exe")))
            throw new ServerException("Install finished but pdc_protour.exe is missing.");
        progress.Report("Game installed.");
    }

    /// <summary>Update only the runtime binaries (playable updates); leaves assets and cache alone.</summary>
    public static void SyncPayload(string installDir, Action<string>? log = null)
    {
        if (!HasPayload || string.IsNullOrWhiteSpace(installDir) || !Directory.Exists(installDir)) return;
        CopyPayloadFiles(installDir, log, CancellationToken.None);
    }

    private static void CopyPayload(string installDir, IProgress<string> progress, CancellationToken ct)
        => CopyPayloadFiles(installDir, m => progress.Report(m), ct);

    private static void CopyPayloadFiles(string installDir, Action<string>? log, CancellationToken ct)
    {
        foreach (var file in Directory.GetFiles(PayloadDir))
        {
            ct.ThrowIfCancellationRequested();
            var name = Path.GetFileName(file);
            var dst = Path.Combine(installDir, name);
            var srcInfo = new FileInfo(file);
            var dstInfo = new FileInfo(dst);
            if (dstInfo.Exists && dstInfo.Length == srcInfo.Length &&
                dstInfo.LastWriteTimeUtc >= srcInfo.LastWriteTimeUtc)
                continue;
            File.Copy(file, dst, true);
            log?.Invoke($"Installing {name}...");
        }
    }

    private static async Task RunExtractXisoAsync(string extractExe, string isoPath, string assetsDir,
        IProgress<string> progress, CancellationToken ct)
    {
        if (!File.Exists(extractExe)) throw new ServerException("extract-xiso.exe is missing from the payload.");
        var psi = new ProcessStartInfo
        {
            FileName = extractExe,
            UseShellExecute = false,
            CreateNoWindow = true,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
        };
        psi.ArgumentList.Add("-x");
        psi.ArgumentList.Add("-d");
        psi.ArgumentList.Add(assetsDir);
        psi.ArgumentList.Add(isoPath);

        using var proc = Process.Start(psi) ?? throw new ServerException("Could not start extract-xiso.");
        var counter = 0;
        var reader = Task.Run(async () =>
        {
            while (await proc.StandardOutput.ReadLineAsync().ConfigureAwait(false) is { } line)
            {
                if (++counter % 20 == 0) progress.Report($"Extracting... {line.Trim()}");
            }
        }, ct);
        var errTask = proc.StandardError.ReadToEndAsync(ct);
        try
        {
            await proc.WaitForExitAsync(ct).ConfigureAwait(false);
        }
        catch (OperationCanceledException)
        {
            try { proc.Kill(true); } catch { /* ignore */ }
            throw;
        }
        await reader.ConfigureAwait(false);
        var err = await errTask.ConfigureAwait(false);
        if (proc.ExitCode != 0)
            throw new ServerException($"extract-xiso failed (exit {proc.ExitCode}): {err.Trim()}");
    }
}
