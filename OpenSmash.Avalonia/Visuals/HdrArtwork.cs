// The PLAY page's HDR card (as main's LauncherForm.PlayMenu.cs PaintHdrCard): the card is what comes next - install, play, update or
// repair - and the links on it are the rest. What they do: MainWindow.Hdr.cs.
using System.Drawing;
using OpenSmash.Core;

namespace OpenSmash.Visuals;

public sealed partial class ClassicSurface
{
    HdrInstall? _hdr;
    double _hdrReadAt;
    int _hdrPercent;
    bool _hdrInstalling;

    /// <summary>why the last install failed, until the next try</summary>
    internal string? HdrError;

    internal bool PrivateHdr;   // (this start's Host / Join is with HDR)

    // (macOS has no Dragoon, and HDR was never tried there)
    bool HdrSupported => Project != null && Project.Platform != DesktopPlatform.MacOS;

    /// <summary>HDR now; its files are read again at most every 2 seconds</summary>
    internal HdrInstall Hdr
    {
        get
        {
            if (_hdr == null || Math.Abs(Now - _hdrReadAt) >= 2) { _hdr = HdrInstall.Read(Project!); _hdrReadAt = Now; }
            return _hdrInstalling ? _hdr with { Phase = HdrPhase.Installing } : HdrError != null ? _hdr with { Phase = HdrPhase.Error } : _hdr;
        }
    }

    internal void BeginHdr(bool installing) { _hdrInstalling = installing; _hdrPercent = 0; _hdr = null; InvalidateVisual(); }
    internal void EndHdr() { _hdrInstalling = false; _hdr = null; InvalidateVisual(); }
    internal void HdrProgress(int percent)
    {
        if (!OperationRunning || percent <= _hdrPercent) return;   // (never back: each step of a build counts from 0)
        _hdrPercent = percent; _loadProgress = percent / 100f;
        InvalidateVisual();
    }

    void ActivateHdrCard()
    {
        if (!HdrSupported || Busy) return;
        switch (Hdr.Phase)
        {
            case HdrPhase.Ready: SetLaunchMode("hdr"); ActionRequested?.Invoke("play"); break;
            case HdrPhase.UpdateAvailable: SetLaunchMode("hdr"); ActionRequested?.Invoke("hdr:update"); break;
            default: ActionRequested?.Invoke("hdr:install"); break;
        }
    }

    void PaintHdrCard(Graphics g, float x, float y, float w, float h, int reveal, bool selected)
    {
        float s = _s, pad = 24 * s;
        var hdr = Hdr;
        bool live = !Busy;
        string size = hdr.Bytes > 0 ? $"{hdr.Bytes / (double)(1 << 30):0.0} GB" : "", now = hdr.Version ?? "";
        var (title, desc) = hdr.Phase switch
        {
            HdrPhase.Ready => ("PLAY HDR", $"{now} (other mods disabled)."),
            HdrPhase.UpdateAvailable => ("UPDATE & PLAY HDR", $"HDR {hdr.Pinned} available ({size})."),
            HdrPhase.Installing => ("INSTALLING HDR", $"{_hdrPercent}%"),
            HdrPhase.Incomplete => ("REPAIR HDR", "Incomplete install — click to repair."),
            HdrPhase.Error => ("RETRY HDR", "Install failed: " + HdrError?.Replace("\n\n", " ").Replace('\n', ' ')),
            _ => ("INSTALL HDR", $"Total conversion mod ({size} download)."),
        };
        string id = live ? "play:hdr" : "";
        PaintCard(g, id, x, y, w, h, reveal, selected, "HEWDRAW REMIX", Color.Empty, ArtworkTheme.Text, title, "");

        var st = PushReveal(g, reveal);
        if (live) y -= 6 * s * ArtworkTheme.Ease(Hov(id, _hover == id || selected));
        float ix = x + pad, linkY = y + h - 34 * s;
        ArtworkTheme.DrawWrapped(g, desc, FB(14 * s), A(ArtworkTheme.Muted), ix, y + 88 * s, w - pad * 2 - 40 * s, 40 * s);   // (two lines: a card in three has no room for them in one)
        if (hdr.Phase == HdrPhase.Installing)
        {
            float bw = w - pad * 2, barY = y + 118 * s;
            using (var b = new SolidBrush(A(White(28)))) g.FillRectangle(b, ix, barY, bw, 4 * s);
            using (var b = new SolidBrush(A(ArtworkTheme.Accent))) g.FillRectangle(b, ix, barY, bw * _hdrPercent / 100f, 4 * s);
            PaintHdrLink(g, "hdr:cancel", "Cancel", ix, linkY);
        }
        else if (hdr.Phase is HdrPhase.Ready)
            ArtworkTheme.DrawText(g, HdrQueue.CardLine(Project!.Root), FB(11.5f * s, true), A(ArtworkTheme.Text), ix, linkY - 26 * s, w - pad * 2, 18 * s);
        if (live && hdr.Installed)
        {
            float at = ix + PaintHdrLink(g, "hdr:room", "Private room", ix, linkY) + 18 * s;
            if (hdr.Phase == HdrPhase.UpdateAvailable) PaintHdrLink(g, "hdr:skip", "Play without updating", at, linkY);
            else PaintHdrLink(g, "hdr:uninstall", "Uninstall", at, linkY);
        }
        else if (live) PaintHdrLink(g, "hdr:about", "What is HDR?", ix, linkY);
        PopFade(g, st);
    }

    float PaintHdrLink(Graphics g, string id, string text, float x, float y)
    {
        float s = _s, w = ArtworkTheme.Label(g, text, FB(12.5f * s, true), A(ArtworkTheme.Mix(ArtworkTheme.Dim, ArtworkTheme.Text, Hov(id, _hover == id))), x, y, 20 * s);
        AddHit(id, x - 4 * s, y - 2 * s, w + 8 * s, 24 * s);
        return w;
    }
}
