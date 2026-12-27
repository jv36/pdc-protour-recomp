using System.Diagnostics;
using System.IO;
using System.Text;

namespace PDCModCreator;

public sealed record ToolResult(bool Ok, string StdOut, string StdErr)
{
    public string Message => Ok
        ? StdOut.Trim()
        : (string.IsNullOrWhiteSpace(StdErr) ? StdOut.Trim() : StdErr.Trim());
}

/// <summary>
/// Calls the Python toolkit (tools/pdcmod.py) for asset decoding/editing operations, passing
/// through the selected game/mods folders. Keeps the WPF UI thin and consistent with the CLI.
/// </summary>
public sealed class ToolkitRunner
{
    public string ScriptPath { get; }
    public string GameDir { get; }
    public string ModsDir { get; }
    private readonly string? _pythonEnv;

    public ToolkitRunner(string scriptPath, string gameDir, string modsDir)
    {
        ScriptPath = scriptPath;
        GameDir = gameDir;
        ModsDir = modsDir;
        _pythonEnv = Environment.GetEnvironmentVariable("PDC_PYTHON");
    }

    public static string? FindScript(string? explicitPath = null)
    {
        if (!string.IsNullOrWhiteSpace(explicitPath) && File.Exists(explicitPath)) return Path.GetFullPath(explicitPath);
        var env = Environment.GetEnvironmentVariable("PDC_TOOLKIT");
        if (!string.IsNullOrWhiteSpace(env) && File.Exists(env)) return Path.GetFullPath(env);
        var dir = new DirectoryInfo(AppContext.BaseDirectory);
        for (var i = 0; i < 10 && dir != null; i++, dir = dir.Parent)
        {
            foreach (var rel in new[] { Path.Combine("tools", "pdcmod.py"), "pdcmod.py" })
            {
                var p = Path.Combine(dir.FullName, rel);
                if (File.Exists(p)) return p;
            }
        }
        return null;
    }

    private static (string FileName, string PrefixArgs) PythonCommand()
    {
        var explicitPython = Environment.GetEnvironmentVariable("PDC_PYTHON");
        if (!string.IsNullOrWhiteSpace(explicitPython)) return (explicitPython, "");
        return ("python", "");
    }

    private ProcessStartInfo CreateStartInfo(IEnumerable<string> args)
    {
        var (fileName, prefix) = PythonCommand();
        var psi = new ProcessStartInfo
        {
            FileName = fileName,
            UseShellExecute = false,
            CreateNoWindow = true,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            StandardOutputEncoding = Encoding.UTF8,
            StandardErrorEncoding = Encoding.UTF8,
        };
        if (!string.IsNullOrWhiteSpace(prefix)) psi.ArgumentList.Add(prefix);
        psi.ArgumentList.Add("-X");
        psi.ArgumentList.Add("utf8");
        psi.ArgumentList.Add(ScriptPath);
        psi.ArgumentList.Add("--game");
        psi.ArgumentList.Add(GameDir);
        psi.ArgumentList.Add("--mods-dir");
        psi.ArgumentList.Add(ModsDir);
        foreach (var a in args) psi.ArgumentList.Add(a);
        psi.Environment["PYTHONIOENCODING"] = "utf-8";
        return psi;
    }

    public async Task<ToolResult> RunAsync(params string[] args)
    {
        try
        {
            var psi = CreateStartInfo(args);
            using var proc = Process.Start(psi);
            if (proc == null) return new ToolResult(false, "", "Could not start Python.");
            var stdoutTask = proc.StandardOutput.ReadToEndAsync();
            var stderrTask = proc.StandardError.ReadToEndAsync();
            await proc.WaitForExitAsync().ConfigureAwait(false);
            var result = new ToolResult(proc.ExitCode == 0, await stdoutTask.ConfigureAwait(false),
                await stderrTask.ConfigureAwait(false));
            return result;
        }
        catch (System.ComponentModel.Win32Exception)
        {
            // Fallback to the Windows Python launcher if "python" is not on PATH.
            return await RunWithLauncherAsync(args).ConfigureAwait(false);
        }
        catch (Exception ex)
        {
            return new ToolResult(false, "", ex.Message);
        }
    }

    private async Task<ToolResult> RunWithLauncherAsync(string[] args)
    {
        try
        {
            var psi = CreateStartInfo(args);
            psi.FileName = "py";
            psi.ArgumentList.Clear();
            psi.ArgumentList.Add("-3");
            psi.ArgumentList.Add("-X");
            psi.ArgumentList.Add("utf8");
            psi.ArgumentList.Add(ScriptPath);
            psi.ArgumentList.Add("--game");
            psi.ArgumentList.Add(GameDir);
            psi.ArgumentList.Add("--mods-dir");
            psi.ArgumentList.Add(ModsDir);
            foreach (var a in args) psi.ArgumentList.Add(a);
            using var proc = Process.Start(psi);
            if (proc == null) return new ToolResult(false, "", "Python 3 was not found (install Python or set PDC_PYTHON).");
            var stdoutTask = proc.StandardOutput.ReadToEndAsync();
            var stderrTask = proc.StandardError.ReadToEndAsync();
            await proc.WaitForExitAsync().ConfigureAwait(false);
            return new ToolResult(proc.ExitCode == 0, await stdoutTask.ConfigureAwait(false),
                await stderrTask.ConfigureAwait(false));
        }
        catch (Exception ex)
        {
            return new ToolResult(false, "", "Python 3 was not found (install Python or set PDC_PYTHON): " + ex.Message);
        }
    }
}
