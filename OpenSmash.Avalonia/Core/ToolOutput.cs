using System.Text.Json;

namespace OpenSmash.Core;

/// <summary>What a tool that failed (tools/os_mods.py and the others) says to the player. Its whole output was shown, from
/// the top: a dialog has room for the steps that went well, and what stopped it was below, cut off.</summary>
public static class ToolOutput
{
    const string Stopped = "LOG the build stopped (";   // (tools/skyline.py run_logged: then that program's last lines)

    public static string Error(string output)
    {
        string[] lines = output.Split('\n', StringSplitOptions.TrimEntries | StringSplitOptions.RemoveEmptyEntries);
        string? said = Said(lines.LastOrDefault(l => l.StartsWith("RESULT "))?[7..])   // (most commands)
            ?? Said(lines.LastOrDefault(l => l.StartsWith('{')))                       // (os_mods.py status)
            ?? lines.LastOrDefault(l => l.StartsWith("error: "))?[7..];                // (hdr.py)
        if (string.IsNullOrWhiteSpace(said)) return string.Join("\n", lines.TakeLast(6).Select(Plain));
        int stopped = Array.FindLastIndex(lines, l => l.StartsWith(Stopped));
        string? why = stopped < 0 ? null : lines[(stopped + 1)..].LastOrDefault(l => l.StartsWith("LOG "));
        return why == null ? said : said + "\n\n" + Plain(why);
    }

    /// <summary>Whether the output has more to say than its error, worth a file.</summary>
    public static bool HasSteps(string output) => output.Split('\n').Any(l => l.StartsWith("LOG ") && !l.StartsWith("LOG percent "));

    /// <summary>Whether a build in it stopped: its reason alone seldom says enough.</summary>
    public static bool BuildStopped(string output) => output.Split('\n').Any(l => l.StartsWith(Stopped));

    static string Plain(string line) => line.StartsWith("LOG ") ? line[4..].Trim() : line;

    static string? Said(string? json)
    {
        if (json == null) return null;
        try
        {
            using var doc = JsonDocument.Parse(json);
            return doc.RootElement.ValueKind == JsonValueKind.Object && doc.RootElement.TryGetProperty("error", out var error)
                && error.ValueKind == JsonValueKind.String ? error.GetString() : null;
        }
        catch (JsonException) { return null; }
    }
}
