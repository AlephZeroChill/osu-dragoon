using System.Text.Json;
using System.Text.RegularExpressions;

namespace OpenSmash.Core;

public enum HdrPhase { NotInstalled, Installing, Ready, UpdateAvailable, Incomplete, Error }

/// <summary>HDR (HewDraw Remix) as the PLAY page's card shows it, read from the project's files: no process started, no network
/// (as OpenSmash.Launcher/LauncherForm.Hdr.cs HdrStatus). Version: the installed one, as the game's title shows it. Pinned: the
/// one OpenSmash installs (tools/hdr_pin.json), Bytes its download, 0 when there is none to do.</summary>
public sealed record HdrInstall(HdrPhase Phase, string? Version, string? Pinned, long Bytes)
{
    public static readonly string[] Mods = ["hdr", "hdr-assets", "hdr-stages"];
    static readonly string[] Folders = [.. Mods, "hdr-motion", ".hdr-shares"];

    /// <summary>tools/hdr.py's journal while it swaps HDR's folders: stopped there, HDR is incomplete until its next run</summary>
    public static string Journal(Project p) => p.PathIn("dump", "hdr", "replace.json");

    public bool Installed => Phase is HdrPhase.Ready or HdrPhase.UpdateAvailable;

    /// <summary>Matches tools/shader_aot.py hdr_stamp: written to dump/shadercache/complete.txt as "hdr &lt;stamp&gt;" so
    /// the launcher knows when HDR was installed or updated after the last shader preparation; null if HDR is not installed.</summary>
    public static string? ShaderStamp(Project p)
    {
        if (!Mods.All(m => Directory.Exists(p.PathIn("mods", m)))) return null;
        string record = p.PathIn("dump", "hdr", "installed.json");
        string? ver = Text(record, "version")?.Trim();
        if (string.IsNullOrEmpty(ver) || ver.Equals("incomplete", StringComparison.OrdinalIgnoreCase)) return null;
        ver = Regex.Replace(ver, @"\s+", "_");
        string? sha = (Text(record, "sha256") ?? Text(record, "pin"))?.Trim().ToLowerInvariant();
        if (!string.IsNullOrEmpty(sha) && sha.Length > 12) sha = sha[..12];
        return !string.IsNullOrEmpty(sha) ? $"{ver}:{sha}" : ver;
    }

    public static HdrInstall Read(Project p)
    {
        var (pinned, size, sha) = Pin(p);
        string record = p.PathIn("dump", "hdr", "installed.json");
        bool folders = Mods.All(m => Directory.Exists(p.PathIn("mods", m)));
        string? have = folders ? Text(record, "version") : null;
        if (File.Exists(Journal(p)) || have == null && File.Exists(record)) return new(HdrPhase.Incomplete, null, pinned, size);
        if (have == null) return new(HdrPhase.NotInstalled, null, pinned, size);
        // (the pinned one: the same number and, where the install kept it, the same package - tools/hdr.py check)
        bool current = pinned == null || Same(have, pinned) && (sha == null || Text(record, "pin") is not { } pin || pin.Equals(sha, StringComparison.OrdinalIgnoreCase));
        return new(current ? HdrPhase.Ready : HdrPhase.UpdateAvailable, Shown(p, have), pinned, current ? 0 : size);
    }

    /// <summary>Something of HDR's is set for the next start - its mode (mods.json), its lobby code or netplay version (dump/hdr),
    /// or its folders in the list that the game mounts: a start without HDR takes it back first (os_mods.py hdr-only off).</summary>
    public static bool InUse(Project p)
    {
        if (HdrQueue.Set(p.Root) || File.Exists(p.PathIn("dump", "hdr", "protocol.json"))) return true;
        try
        {
            string index = p.PathIn("mods", "mods.json"), listed = p.PathIn("dump", "skyline", "mods.txt");
            if (File.Exists(index))
            {
                using var doc = JsonDocument.Parse(File.ReadAllText(index));
                if (doc.RootElement.ValueKind == JsonValueKind.Object &&
                    (doc.RootElement.TryGetProperty("hdr_only", out var only) && only.ValueKind == JsonValueKind.Object ||
                     doc.RootElement.TryGetProperty("hdr_in_play", out var play) && play.ValueKind == JsonValueKind.True)) return true;
            }
            return File.Exists(listed) && File.ReadLines(listed).Any(l => Folders.Contains(l.Trim().Split('/')[0], StringComparer.OrdinalIgnoreCase));
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or JsonException) { return false; }
    }

    static (string? Version, long Size, string? Sha) Pin(Project p)
    {
        try
        {
            using var doc = JsonDocument.Parse(File.ReadAllText(p.PathIn("tools", "hdr_pin.json")));
            var package = doc.RootElement.GetProperty("package");
            return (doc.RootElement.GetProperty("version").GetString(), package.GetProperty("size").GetInt64(),
                package.TryGetProperty("sha256", out var sha) ? sha.GetString() : null);
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or JsonException or KeyNotFoundException or InvalidOperationException) { return default; }
    }

    static string? Text(string file, string name)
    {
        try
        {
            if (!File.Exists(file)) return null;
            using var doc = JsonDocument.Parse(File.ReadAllText(file));
            return doc.RootElement.TryGetProperty(name, out var value) && value.ValueKind == JsonValueKind.String ? value.GetString() : null;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or JsonException or InvalidOperationException) { return null; }
    }

    // (the release is tagged "v0.50.12", HDR's own label says "v0.50.12-beta": the label, when its number is the release's)
    static string Shown(Project p, string installed)
    {
        try
        {
            string file = p.PathIn("mods", "hdr", "ui", "hdr_version.txt");
            string label = File.Exists(file) ? (File.ReadLines(file).FirstOrDefault() ?? "").Trim().TrimStart('\uFEFF') : "";
            if (label.Length is > 0 and <= 32 && Same(label, installed)) return label;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
        return installed;
    }

    /// <summary>as tools/hdr.py version_key: the first four numbers; none: never the same</summary>
    static bool Same(string a, string b)
    {
        static string Key(string v) => string.Join(".", Regex.Matches(v, @"\d+").Take(4).Select(m => m.Value.TrimStart('0').PadLeft(1, '0')));
        return Key(a) is { Length: > 0 } key && key == Key(b);
    }
}
