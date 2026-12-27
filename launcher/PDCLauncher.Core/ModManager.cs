using System.Diagnostics;
using System.IO.Compression;
using System.Text;
using System.Text.Json;

namespace PDCLauncher.Core;

public sealed class ModEntry
{
    public string Name { get; init; } = "";
    public string Path { get; init; } = "";
    public bool Enabled { get; init; }
    public string Version { get; init; } = "";
    public string Author { get; init; } = "";
    public string Description { get; init; } = "";
    public bool HasSetBreakSong { get; init; }

    public string Details
    {
        get
        {
            var parts = new List<string>();
            if (!string.IsNullOrWhiteSpace(Version)) parts.Add("v" + Version);
            if (!string.IsNullOrWhiteSpace(Author)) parts.Add("by " + Author);
            if (HasSetBreakSong) parts.Add("between-sets song");
            var meta = string.Join(" - ", parts);
            if (!string.IsNullOrWhiteSpace(Description) && !string.IsNullOrWhiteSpace(meta))
                return meta + ": " + Description;
            if (!string.IsNullOrWhiteSpace(Description)) return Description;
            if (!string.IsNullOrWhiteSpace(meta)) return meta;
            return Enabled ? "Enabled" : "Disabled";
        }
    }
}

/// <summary>
/// Manages the game's mods/ folder (same layout as tools/pdcmod.py and the game's VFS overlay
/// loader): one subfolder per mod with a mirrored asset tree, optional mod.json, and an optional
/// active.txt listing enabled mods in priority order (first line wins).
/// </summary>
public static class ModManager
{
    public const string ActiveFileName = "active.txt";

    public static string? ResolveModsRoot(LauncherSettings settings, string? gameDataPath)
    {
        if (!string.IsNullOrWhiteSpace(settings.InstallDir))
            return System.IO.Path.Combine(settings.InstallDir, "mods");

        if (!string.IsNullOrWhiteSpace(gameDataPath))
        {
            if (Directory.Exists(gameDataPath) &&
                File.Exists(System.IO.Path.Combine(gameDataPath, "default.xex")))
            {
                var parent = Directory.GetParent(System.IO.Path.GetFullPath(gameDataPath).TrimEnd('\\', '/'));
                if (parent != null) return System.IO.Path.Combine(parent.FullName, "mods");
            }
            else
            {
                var exe = GameLauncher.FindGameExe(settings.GameExe);
                if (!string.IsNullOrWhiteSpace(exe))
                    return System.IO.Path.Combine(System.IO.Path.GetDirectoryName(exe)!, "mods");
            }
        }
        return System.IO.Path.Combine(AppContext.BaseDirectory, "mods");
    }

    private static bool IsModFolder(string path)
    {
        var name = System.IO.Path.GetFileName(path);
        return !string.IsNullOrEmpty(name) && !name.StartsWith('.') && !name.StartsWith('_');
    }

    private static List<string> ListModFolders(string root)
    {
        var names = new List<string>();
        if (!Directory.Exists(root)) return names;
        foreach (var dir in Directory.GetDirectories(root))
        {
            if (IsModFolder(dir)) names.Add(System.IO.Path.GetFileName(dir)!);
        }
        names.Sort(StringComparer.OrdinalIgnoreCase);
        return names;
    }

    private static List<string> ReadActiveNames(string root)
    {
        var activePath = System.IO.Path.Combine(root, ActiveFileName);
        var names = new List<string>();
        if (!File.Exists(activePath)) return names;
        try
        {
            foreach (var raw in File.ReadAllLines(activePath))
            {
                var line = raw;
                var hash = line.IndexOf('#');
                if (hash >= 0) line = line[..hash];
                line = line.Trim();
                if (line.Length > 0 && !names.Contains(line, StringComparer.OrdinalIgnoreCase))
                    names.Add(line);
            }
        }
        catch
        {
            // Ignore unreadable active.txt and fall back to no active entries.
        }
        return names;
    }

    private static string? FindFolder(string root, string name)
    {
        var candidate = System.IO.Path.Combine(root, name);
        if (Directory.Exists(candidate)) return candidate;
        if (!Directory.Exists(root)) return null;
        foreach (var dir in Directory.GetDirectories(root))
        {
            if (string.Equals(System.IO.Path.GetFileName(dir), name, StringComparison.OrdinalIgnoreCase))
                return dir;
        }
        return null;
    }

    private static void WriteActiveNames(string root, IEnumerable<string> names)
    {
        Directory.CreateDirectory(root);
        var sb = new StringBuilder();
        sb.AppendLine("# PDC Pro Tour mod load order (first line wins)");
        foreach (var name in names) sb.AppendLine(name);
        File.WriteAllText(System.IO.Path.Combine(root, ActiveFileName), sb.ToString(), new UTF8Encoding(false));
    }

    private static ModEntry ReadEntry(string root, string name, bool enabled)
    {
        var folder = FindFolder(root, name) ?? System.IO.Path.Combine(root, name);
        string version = "", author = "", description = "";
        var hasSetBreakSong = false;
        var manifest = System.IO.Path.Combine(folder, "mod.json");
        if (File.Exists(manifest))
        {
            try
            {
                using var doc = JsonDocument.Parse(File.ReadAllText(manifest));
                if (doc.RootElement.ValueKind == JsonValueKind.Object)
                {
                    var obj = doc.RootElement;
                    version = GetString(obj, "version");
                    author = GetString(obj, "author");
                    description = GetString(obj, "description");
                    hasSetBreakSong = !string.IsNullOrWhiteSpace(GetString(obj, "set_break_song")) ||
                                      !string.IsNullOrWhiteSpace(GetString(obj, "180_song"));
                }
            }
            catch
            {
                // A malformed manifest should not hide the mod; show it with empty metadata.
            }
        }
        return new ModEntry
        {
            Name = System.IO.Path.GetFileName(folder),
            Path = folder,
            Enabled = enabled,
            Version = version,
            Author = author,
            Description = description,
            HasSetBreakSong = hasSetBreakSong,
        };
    }

    private static string GetString(JsonElement obj, string name)
    {
        foreach (var prop in obj.EnumerateObject())
        {
            if (string.Equals(prop.Name, name, StringComparison.OrdinalIgnoreCase) &&
                prop.Value.ValueKind == JsonValueKind.String)
                return prop.Value.GetString() ?? "";
        }
        return "";
    }

    public static List<ModEntry> List(string root)
    {
        var result = new List<ModEntry>();
        if (string.IsNullOrWhiteSpace(root)) return result;
        var folders = ListModFolders(root);
        var activePath = System.IO.Path.Combine(root, ActiveFileName);
        var hasActive = File.Exists(activePath);
        var activeNames = hasActive
            ? ReadActiveNames(root).Where(n => folders.Contains(n, StringComparer.OrdinalIgnoreCase)).ToList()
            : new List<string>(folders);
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (var name in activeNames)
        {
            var folder = FindFolder(root, name);
            if (folder == null) continue;
            var actual = System.IO.Path.GetFileName(folder);
            if (!seen.Add(actual)) continue;
            result.Add(ReadEntry(root, actual, enabled: true));
        }
        foreach (var name in folders)
        {
            if (seen.Add(name)) result.Add(ReadEntry(root, name, enabled: false));
        }
        return result;
    }

    public static void SetEnabled(string root, string name, bool enabled)
    {
        var folders = ListModFolders(root);
        var actual = folders.FirstOrDefault(f => string.Equals(f, name, StringComparison.OrdinalIgnoreCase));
        if (actual == null) return;
        var activePath = System.IO.Path.Combine(root, ActiveFileName);
        var order = File.Exists(activePath)
            ? ReadActiveNames(root).Where(n => folders.Contains(n, StringComparer.OrdinalIgnoreCase))
                .Select(n => folders.First(f => string.Equals(f, n, StringComparison.OrdinalIgnoreCase))).ToList()
            : new List<string>(folders);
        if (enabled)
        {
            if (!order.Contains(actual, StringComparer.OrdinalIgnoreCase)) order.Add(actual);
        }
        else
        {
            order.RemoveAll(n => string.Equals(n, actual, StringComparison.OrdinalIgnoreCase));
        }
        WriteActiveNames(root, order);
    }

    public static bool Move(string root, string name, int delta)
    {
        var folders = ListModFolders(root);
        var actual = folders.FirstOrDefault(f => string.Equals(f, name, StringComparison.OrdinalIgnoreCase));
        if (actual == null || delta == 0) return false;
        var activePath = System.IO.Path.Combine(root, ActiveFileName);
        var order = File.Exists(activePath)
            ? ReadActiveNames(root).Where(n => folders.Contains(n, StringComparer.OrdinalIgnoreCase))
                .Select(n => folders.First(f => string.Equals(f, n, StringComparison.OrdinalIgnoreCase))).ToList()
            : new List<string>(folders);
        var index = order.FindIndex(n => string.Equals(n, actual, StringComparison.OrdinalIgnoreCase));
        if (index < 0) return false;
        var target = index + delta;
        if (target < 0 || target >= order.Count) return false;
        (order[index], order[target]) = (order[target], order[index]);
        WriteActiveNames(root, order);
        return true;
    }

    private static string SanitizeModName(string name)
    {
        var invalid = System.IO.Path.GetInvalidFileNameChars();
        var chars = name.Trim().Select(c => invalid.Contains(c) || c == ' ' ? '_' : c).ToArray();
        var result = new string(chars).Trim('.', '_');
        return string.IsNullOrWhiteSpace(result) ? "mod" : result;
    }

    public static string InstallZip(string root, string zipPath)
    {
        if (!File.Exists(zipPath)) throw new ServerException("Mod archive not found.");
        var name = SanitizeModName(System.IO.Path.GetFileNameWithoutExtension(zipPath));
        Directory.CreateDirectory(root);
        var dest = System.IO.Path.GetFullPath(System.IO.Path.Combine(root, name));
        if (Directory.Exists(dest)) throw new ServerException($"A mod named '{name}' is already installed. Remove it first.");

        using var archive = ZipFile.OpenRead(zipPath);
        var entries = archive.Entries.Where(e => !string.IsNullOrEmpty(e.Name)).ToList();
        if (entries.Count == 0) throw new ServerException("The archive is empty.");

        string StripPrefix = "";
        var normalized = entries.Select(e => e.FullName.Replace('\\', '/').TrimStart('/')).ToList();
        if (!normalized.Any(p => string.Equals(p, "mod.json", StringComparison.OrdinalIgnoreCase)))
        {
            // Support archives zipped with a single top-level folder (e.g. Windows "Send to zip").
            var firstParts = normalized.Select(p => p.Split('/')[0]).Distinct(StringComparer.OrdinalIgnoreCase).ToList();
            if (firstParts.Count == 1 &&
                normalized.Any(p => string.Equals(p, firstParts[0] + "/mod.json", StringComparison.OrdinalIgnoreCase)))
                StripPrefix = firstParts[0] + "/";
        }

        var staging = dest + ".installing";
        if (Directory.Exists(staging)) Directory.Delete(staging, true);
        Directory.CreateDirectory(staging);
        try
        {
            foreach (var entry in entries)
            {
                var rel = entry.FullName.Replace('\\', '/').TrimStart('/');
                if (StripPrefix.Length > 0 && rel.StartsWith(StripPrefix, StringComparison.OrdinalIgnoreCase))
                    rel = rel[StripPrefix.Length..];
                if (string.IsNullOrEmpty(rel)) continue;
                var target = System.IO.Path.GetFullPath(System.IO.Path.Combine(staging, rel));
                var stagingFull = staging.EndsWith(System.IO.Path.DirectorySeparatorChar)
                    ? staging
                    : staging + System.IO.Path.DirectorySeparatorChar;
                if (!target.StartsWith(stagingFull, StringComparison.OrdinalIgnoreCase))
                    throw new ServerException("The mod archive contains an unsafe path.");
                Directory.CreateDirectory(System.IO.Path.GetDirectoryName(target)!);
                entry.ExtractToFile(target, overwrite: true);
            }
            if (!File.Exists(System.IO.Path.Combine(staging, "mod.json")))
            {
                var manifest = System.Text.Json.JsonSerializer.Serialize(new
                {
                    name,
                    version = "1.0.0",
                    author = "",
                    description = "",
                }, new JsonSerializerOptions { WriteIndented = true });
                File.WriteAllText(System.IO.Path.Combine(staging, "mod.json"), manifest + "\n");
            }
            Directory.Move(staging, dest);
        }
        catch
        {
            if (Directory.Exists(staging)) Directory.Delete(staging, true);
            throw;
        }

        // Enable the new mod at highest priority if an explicit active list already exists.
        var activePath = System.IO.Path.Combine(root, ActiveFileName);
        if (File.Exists(activePath))
        {
            var order = ReadActiveNames(root);
            order.RemoveAll(n => string.Equals(n, name, StringComparison.OrdinalIgnoreCase));
            order.Insert(0, name);
            WriteActiveNames(root, order);
        }
        return name;
    }

    public static void Remove(string root, string name)
    {
        var folder = FindFolder(root, name);
        if (folder == null) return;
        var fullRoot = System.IO.Path.GetFullPath(root).TrimEnd('\\', '/') + System.IO.Path.DirectorySeparatorChar;
        var fullFolder = System.IO.Path.GetFullPath(folder);
        if (!fullFolder.StartsWith(fullRoot, StringComparison.OrdinalIgnoreCase))
            throw new ServerException("Refusing to remove a folder outside the mods directory.");
        Directory.Delete(fullFolder, true);
        var activePath = System.IO.Path.Combine(root, ActiveFileName);
        if (File.Exists(activePath))
        {
            var order = ReadActiveNames(root);
            order.RemoveAll(n => string.Equals(n, name, StringComparison.OrdinalIgnoreCase));
            WriteActiveNames(root, order);
        }
    }
}
