using System.Buffers.Binary;
using System.Text;

namespace PDCLauncher.Core;

/// <summary>
/// Game data resolution and validation. The recompiled game can boot directly from an Xbox 360
/// disc image (.iso, GDFX/xiso) via --title.game_root, or from an extracted folder containing
/// default.xex. Nothing is copied: the launcher just remembers the path.
/// </summary>
public static class GameData
{
    private const long SectorSize = 2048;
    private const long MagicSector = 32;
    private const string Magic = "MICROSOFT*XBOX*MEDIA";
    private const long ExpectedXexSize = 7_417_856; // EU 4F4707D1 default.xex
    private static readonly long[] GameOffsets = [0x00000000, 0x0000FB20, 0x00020600, 0x02080000, 0x0FD90000];

    public sealed record Result(bool Ok, string Path, string Message, bool Warning = false);

    /// <summary>Resolve the game data source: explicit setting, env override, then dev repo assets.</summary>
    public static string? Resolve(string? configured)
    {
        if (!string.IsNullOrWhiteSpace(configured))
        {
            var r = Validate(configured);
            return r.Ok ? r.Path : null;
        }
        var env = Environment.GetEnvironmentVariable("PDC_GAME_DATA_DIR");
        if (env != null)
        {
            if (string.IsNullOrWhiteSpace(env)) return null;
            var r = Validate(env);
            return r.Ok ? r.Path : null;
        }
        // Development fallback: assets/ in the repository root (walk up from the launcher).
        var dir = new DirectoryInfo(AppContext.BaseDirectory);
        for (var i = 0; i < 8 && dir != null; i++, dir = dir.Parent)
        {
            var assets = Path.Combine(dir.FullName, "assets");
            if (File.Exists(Path.Combine(assets, "default.xex"))) return assets;
        }
        return null;
    }

    public static Result Validate(string path)
    {
        if (string.IsNullOrWhiteSpace(path)) return new Result(false, path, "No game files selected.");
        if (Directory.Exists(path))
        {
            var full = Path.GetFullPath(path);
            var direct = Path.Combine(full, "default.xex");
            if (File.Exists(direct)) return CheckExtracted(direct, full);
            var sub = Path.Combine(full, "assets");
            if (File.Exists(Path.Combine(sub, "default.xex"))) return CheckExtracted(Path.Combine(sub, "default.xex"), sub);
            return new Result(false, full, "default.xex was not found in that folder.");
        }
        if (File.Exists(path)) return ValidateIso(Path.GetFullPath(path));
        return new Result(false, path, "Path not found.");
    }

    private static Result CheckExtracted(string xexPath, string folder)
    {
        var size = new FileInfo(xexPath).Length;
        var magicOk = HasXex2Magic(xexPath);
        if (!magicOk) return new Result(false, folder, "default.xex is not a valid XEX2 executable.");
        if (size != ExpectedXexSize)
            return new Result(true, folder,
                $"Extracted folder OK, but default.xex is {size:N0} bytes (expected {ExpectedXexSize:N0} for the EU release). It may not boot.",
                Warning: true);
        return new Result(true, folder, "Extracted game folder OK (default.xex found).");
    }

    private static bool HasXex2Magic(string file)
    {
        try
        {
            Span<byte> head = stackalloc byte[4];
            using var fs = new FileStream(file, FileMode.Open, FileAccess.Read, FileShare.Read);
            return fs.Read(head) == 4 && head[0] == (byte)'X' && head[1] == (byte)'E' && head[2] == (byte)'X' && head[3] == (byte)'2';
        }
        catch
        {
            return false;
        }
    }

    private static Result ValidateIso(string isoPath)
    {
        try
        {
            using var fs = new FileStream(isoPath, FileMode.Open, FileAccess.Read, FileShare.Read);
            var gameOffset = FindGameOffset(fs);
            if (gameOffset < 0)
                return new Result(false, isoPath, "Not an Xbox 360 disc image (MICROSOFT*XBOX*MEDIA not found).");

            var volume = gameOffset + MagicSector * SectorSize;
            var rootSector = ReadU32(fs, volume + 20);
            var rootSize = ReadU32(fs, volume + 24);
            if (rootSize < 13 || rootSize > 32 * 1024 * 1024 || volume + 24 + 4 > fs.Length)
                return new Result(false, isoPath, "Disc image volume descriptor is invalid.");

            var rootOffset = gameOffset + (long)rootSector * SectorSize;
            if (rootOffset + rootSize > fs.Length)
                return new Result(false, isoPath, "Disc image root directory is outside the file.");

            var table = new byte[rootSize];
            fs.Seek(rootOffset, SeekOrigin.Begin);
            fs.ReadExactly(table);

            (uint Sector, uint Size)? entry = null;
            var visited = new HashSet<int>();
            void Walk(int ordinal)
            {
                if (entry != null || ordinal * 4 + 14 > table.Length || !visited.Add(ordinal)) return;
                var o = ordinal * 4;
                var left = BinaryPrimitives.ReadUInt16LittleEndian(table.AsSpan(o));
                var right = BinaryPrimitives.ReadUInt16LittleEndian(table.AsSpan(o + 2));
                var sector = BinaryPrimitives.ReadUInt32LittleEndian(table.AsSpan(o + 4));
                var size = BinaryPrimitives.ReadUInt32LittleEndian(table.AsSpan(o + 8));
                var nameLen = table[o + 13];
                if (o + 14 + nameLen > table.Length) return;
                var name = Encoding.ASCII.GetString(table, o + 14, nameLen);
                if (name.Equals("default.xex", StringComparison.OrdinalIgnoreCase))
                {
                    entry = (sector, size);
                    return;
                }
                if (right != 0) Walk(right);
                if (left != 0) Walk(left);
            }
            Walk(0);

            if (entry == null)
                return new Result(false, isoPath, "This disc image has no default.xex (wrong disc?).");
            var (xexSector, xexSize) = entry.Value;
            var xexOffset = gameOffset + (long)xexSector * SectorSize;
            Span<byte> head = stackalloc byte[4];
            fs.Seek(xexOffset, SeekOrigin.Begin);
            if (fs.Read(head) != 4 || head[0] != (byte)'X' || head[1] != (byte)'E' || head[2] != (byte)'X' || head[3] != (byte)'2')
                return new Result(false, isoPath, "default.xex in the image is not a valid XEX2 executable.");

            if (xexSize != ExpectedXexSize)
                return new Result(true, isoPath,
                    $"Xbox 360 image OK, but default.xex is {xexSize:N0} bytes (expected {ExpectedXexSize:N0} for the EU release). It may not boot.",
                    Warning: true);
            return new Result(true, isoPath, "Xbox 360 disc image OK (default.xex found).");
        }
        catch (Exception ex)
        {
            return new Result(false, isoPath, "Could not read the disc image: " + ex.Message);
        }
    }

    private static long FindGameOffset(FileStream fs)
    {
        var magic = Encoding.ASCII.GetBytes(Magic);
        Span<byte> buf = stackalloc byte[magic.Length];
        foreach (var offset in GameOffsets)
        {
            var pos = offset + MagicSector * SectorSize;
            if (pos + magic.Length > fs.Length) continue;
            fs.Seek(pos, SeekOrigin.Begin);
            if (fs.Read(buf) == magic.Length && buf.SequenceEqual(magic)) return offset;
        }
        return -1;
    }

    private static uint ReadU32(FileStream fs, long pos)
    {
        Span<byte> b = stackalloc byte[4];
        fs.Seek(pos, SeekOrigin.Begin);
        fs.ReadExactly(b);
        return BinaryPrimitives.ReadUInt32LittleEndian(b);
    }
}
