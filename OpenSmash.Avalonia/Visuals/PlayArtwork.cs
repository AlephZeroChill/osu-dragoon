// The PLAY page, as main's LauncherForm.PlayMenu.cs: PLAY (the header's and the home page's) opens it, and its cards start
// the game without mods, with them or with HDR (HdrArtwork.cs), hand over to SSBU Arena (Windows only), or host / join a private room.
using System.Drawing;
using Avalonia.Input;
using OpenSmash.Core;

namespace OpenSmash.Visuals;

public sealed partial class ClassicSurface
{
    internal bool ArenaSupported = OperatingSystem.IsWindows();   // (SSBU Arena has no Linux or macOS build)

    string[] PlayTop => HdrSupported ? ["play:vanilla", "play:mods", "play:hdr"] : ["play:vanilla", "play:mods"];
    string[] PlayBottom => CompetitiveOn ? ["play:arena", "play:hostjoin"] : ["play:hostjoin"];
    string[] PlayChoices => [.. PlayTop, .. PlayBottom];

    void OpenPlayPage()
    {
        if (!_built || Busy) return;
        if (ArenaSupported) Community.ArenaExe = ArenaEdition.Find();
        Navigate("play");
        _sel = Math.Max(0, Array.IndexOf(PlayChoices, "play:" + _launchMode));   // (the last one started)
    }

    bool ActivatePlayHit(string id)
    {
        switch (id)
        {
            case "play:vanilla":
            case "play:mods":
                if (!Busy) { SetLaunchMode(id == "play:vanilla" ? "vanilla" : "mods"); ActionRequested?.Invoke("play"); }
                return true;
            case "play:hdr": ActivateHdrCard(); return true;
            case "hdr:skip": if (!Busy) { SetLaunchMode("hdr"); ActionRequested?.Invoke("play"); } return true;
            case "play:arena": if (ArenaSupported) ActionRequested?.Invoke("community:arena"); return true;
            case "play:hostjoin": if (!Busy) ActionRequested?.Invoke("hostjoin"); return true;
            default: return false;
        }
    }

    /// <summary>build/launch_mode.txt: the last card played. None yet: HDR if installed; vanilla on a finished package with no mods.</summary>
    static string SavedLaunchMode(Project project)
    {
        string file = project.PathIn("build", "launch_mode.txt"), saved = File.Exists(file) ? File.ReadAllText(file).Trim() : "";
        bool hdr = saved is "hdr" or "" && project.Platform != DesktopPlatform.MacOS && HdrInstall.Read(project).Installed;
        if (hdr) return "hdr";
        if (saved == "vanilla") return "vanilla";
        if (saved == "" && project.IsFinished)
        {
            string mods = project.PathIn("mods");
            if (!Directory.Exists(mods) || !Directory.EnumerateDirectories(mods).Any()) return "vanilla";
        }
        return "mods";
    }

    // Remembered in build/launch_mode.txt.
    internal void SetLaunchMode(string mode)
    {
        if (PrivatePlay != null) return;   // (Host / Join starts with the mods, and the choice stays)
        _launchMode = mode;
        if (Project == null) return;
        try
        {
            Directory.CreateDirectory(Project.PathIn("build"));
            File.WriteAllText(Project.PathIn("build", "launch_mode.txt"), _launchMode + "\n");
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }   // (not remembered; still plays)
    }

    bool HandlePlayKey(Key key)
    {
        var choices = PlayChoices;
        int n = choices.Length, top = PlayTop.Length, bottom = n - top;
        switch (key)
        {
            case Key.Left: _sel = (_sel + n - 1) % n; break;
            case Key.Right: _sel = (_sel + 1) % n; break;
            case Key.Up: if (_sel >= top) _sel = (_sel - top) * top / bottom; break;
            case Key.Down: if (_sel < top) _sel = top + _sel * bottom / top; break;
            case Key.Enter: Activate(OnPlayCard ? _hover : choices[Math.Min(_sel, n - 1)]); return true;
            case Key.Back: Navigate("home"); return true;
            default: return false;
        }
        _keys = true; _hover = "";
        return true;
    }

    bool OnPlayCard => _hover.StartsWith("play:") || _hover.StartsWith("hdr:");

    void PaintPlayPage(Graphics g, int W, int H)
    {
        float s = _s, x = Gutter * s, y = ContentTop * s;
        float gap = 18 * s, ch = 186 * s;
        PaintSectionHead(g, "01 / PLAY", "PLAY");
        var choices = PlayChoices;
        int top = PlayTop.Length;
        for (int i = 0; i < choices.Length; i++)
        {
            string id = choices[i];
            int columns = i < top ? top : 2, column = i < top ? i : i - top;
            float cw = (W - 2 * x - (columns - 1) * gap) / columns, cx = x + column * (cw + gap), cy = y + 16 * s + (i < top ? 0 : ch + gap);
            bool selected = _keys && i == _sel && !OnPlayCard;
            if (id == "play:hdr") { PaintHdrCard(g, cx, cy, cw, ch, i, selected); continue; }
            var (badge, title, desc) = id switch
            {
                "play:vanilla" => ("VANILLA", "PLAY VANILLA", "The game as it is: your mods stay off."),
                "play:mods" => ("MODS", "PLAY MODDED", "The game with your enabled mods."),
                "play:arena" => ("SSBU ARENA", "COMPETITIVE",
                    !ArenaSupported ? "Ranked and tournament play. Not available on this system yet."
                    : Community.ArenaExe != null ? "Ranked and tournament play. Opens SSBU Arena."
                    : "Ranked and tournament play. Opens its download page."),
                _ => ("FRIENDS", "HOST / JOIN", "A private room by code, with your mods."),
            };
            bool live = id == "play:arena" ? ArenaSupported : !Busy;
            PaintCard(g, live ? id : "", cx, cy, cw, ch, i, selected,
                badge, id == "play:mods" ? ArtworkTheme.Accent : Color.Empty, ArtworkTheme.Text, title, desc);
        }
    }
}
