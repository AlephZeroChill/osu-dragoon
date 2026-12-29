namespace OpenSmash.Core;

public static class GameExitReport
{
    public static string Describe(int exitCode, string logPath)
    {
        string reason = unchecked((uint)exitCode) switch
        {
            0xC0000005 => "Windows reported an access violation (invalid memory access).",
            0xC000001D => "Windows reported an illegal CPU instruction.",
            0xC00000FD => "Windows reported a stack overflow.",
            0xC0000409 => "Windows reported a fail-fast termination.",
            126 => "The game program could not be executed (permission denied or incompatible binary).",
            127 => "The game could not start (missing program or shared library).",
            132 => "The game stopped with an illegal CPU instruction (SIGILL).",
            134 => "The game aborted unexpectedly (SIGABRT).",
            135 => "The game crashed with a bus error (SIGBUS).",
            136 => "The game crashed with an arithmetic error (SIGFPE).",
            137 => "The game was killed by the system (SIGKILL — often out of memory).",
            139 => "The game crashed with a segmentation fault (SIGSEGV).",
            143 => "The game was terminated by the system (SIGTERM).",
            _ => "The game did not report a specific cause."
        };
        try
        {
            using var input = new FileStream(logPath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            input.Seek(Math.Max(0, input.Length - 16384), SeekOrigin.Begin);
            using var reader = new StreamReader(input);
            string? error = reader.ReadToEnd().Split('\n').LastOrDefault(IsErrorLine);
            if (!string.IsNullOrWhiteSpace(error)) reason += " Last error logged: " + error.Trim()[..Math.Min(error.Trim().Length, 240)];
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException) { }
        return $"{reason} Exit code: {exitCode} (0x{unchecked((uint)exitCode):X8}). Open the logs for more details.";
    }

    static bool IsErrorLine(string line) =>
        line.Contains("fatal", StringComparison.OrdinalIgnoreCase) ||
        line.Contains("exception", StringComparison.OrdinalIgnoreCase) ||
        line.Contains("[error]", StringComparison.OrdinalIgnoreCase) ||
        line.Contains("error while loading shared libraries", StringComparison.OrdinalIgnoreCase) ||
        line.Contains("undefined symbol", StringComparison.OrdinalIgnoreCase) ||
        line.Contains("cannot open shared object", StringComparison.OrdinalIgnoreCase) ||
        line.Contains("[gfx] SDL could not start", StringComparison.OrdinalIgnoreCase) ||
        line.Contains("[gfx] cannot create the window", StringComparison.OrdinalIgnoreCase) ||
        line.Contains("[boot] cannot ", StringComparison.OrdinalIgnoreCase) ||
        line.Contains("[boot] the game's main module is", StringComparison.OrdinalIgnoreCase) ||
        line.Contains("No such file or directory", StringComparison.OrdinalIgnoreCase) ||
        line.Contains("Permission denied", StringComparison.OrdinalIgnoreCase);
}
