using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;
using Avalonia.Threading;
using OpenSmash.Core;
using OpenSmash.Core.Hdr;

namespace OpenSmash;

// The PLAY page's HDR card (Visuals/HdrArtwork.cs), as OpenSmash.Launcher/LauncherForm.Hdr.cs. HDR changes every fighter, so it
// runs alone, in an ARCropolis workspace of its own. On Dragoon, OpenSmash.Core.Hdr.HdrManager handles download, unpack, motion
// baking, standard plugins, and workspace switching directly in C# (no Python, no plugin build step).
public sealed partial class MainWindow
{
    const string HdrPage = "https://github.com/HDR-Development/HewDraw-Remix";
    CancellationTokenSource? _hdrCancel;

    async Task HdrAction(string id)
    {
        switch (id)
        {
            case "hdr:install": await InstallHdr(); break;
            case "hdr:update": if (await InstallHdr()) await Play(); break;
            case "hdr:cancel": await CancelHdr(); break;
            case "hdr:room": await HostJoin(hdr: true); break;
            case "hdr:about": Commands.OpenPath(HdrPage); break;
            case "hdr:uninstall":
                Surface.Confirm("UNINSTALL HDR?", "Remove HewDraw Remix from this PC? Your other mods stay.", async () =>
                {
                    try { await RemoveHdr(); }
                    catch (Exception error) { Surface.Alert("COULD NOT REMOVE HDR", error.Message); }
                });
                break;
        }
    }

    /// <summary>HDR at the pinned version: downloaded, unpacked, ready to play. Whether it is there then; an
    /// error is the card's to show. Stopped, the download goes on from there the next time.</summary>
    async Task<bool> InstallHdr()
    {
        CheckModIdle();
        var p = RequireProject();
        if (!p.IsDragoon) await EnsureToolsPython();
        Surface.HdrError = null;
        try
        {
            if (p.IsDragoon)
            {
                await HdrJob("DOWNLOADING HDR", installing: true, async stop =>
                {
                    void Log(string line) => Updater.Log(p.Root, "HDR: " + line);
                    void Progress(int pct) => Dispatcher.UIThread.Post(() => Surface.HdrProgress(pct));
                    await Task.Run(async () =>
                    {
                        if (File.Exists(HdrInstall.Journal(p))) HdrManager.Recover(p.Root, Log);
                        var before = HdrInstall.Read(p);
                        if (before.Phase == HdrPhase.UpdateAvailable)
                            await HdrManager.UpdateAsync(p.Root, Progress, Log, stop);
                        else if (before.Phase != HdrPhase.Ready)
                            await HdrManager.DownloadAsync(p.Root, Progress, Log, stop);
                        else
                        {
                            await StdPlugins.EnsureAsync(p.Root, StdPlugins.HdrRequired, Log, stop);
                            HdrManager.CopyStagePlugins(p.Root);
                            Progress(100);
                        }
                    }, stop);
                    var changes = new ModChanges(p);
                    changes.Scan();
                    changes.Remember(HdrInstall.Mods);
                });
            }
            else
            {
                await HdrJob("INSTALLING HDR", installing: true, async stop =>
                {
                    if (File.Exists(HdrInstall.Journal(p))) await HdrTool(stop, "hdr.py", "status");   // (a replace that was stopped: put right first)
                    var before = HdrInstall.Read(p);
                    if (before.Phase != HdrPhase.Ready)
                        await HdrTool(stop, (0, 60), "os_mods.py", before.Phase == HdrPhase.UpdateAvailable ? "hdr-update" : "hdr-download");
                    var changes = new ModChanges(p);
                    changes.Scan();                       // (the mods known so far noted first, else the next check would call them new)
                    changes.Remember(HdrInstall.Mods);    // (not mods the player added)
                    try { await HdrTool(stop, (60, 100), "os_mods.py", "build"); }
                    catch (InvalidOperationException error) { Updater.Log(p.Root, "HDR: the plugin build after the install stopped: " + error.Message); }   // (made again before a start: PrepareHdr)
                });
            }
        }
        catch (OperationCanceledException) { return false; }
        catch (Exception error)
        {
            Updater.Log(p.Root, "HDR: install failed: " + error.Message);
            Surface.HdrError = error.Message;
            return false;
        }
        if (!HdrInstall.Read(p).Installed) return false;
        Surface.SetLaunchMode("hdr");
        await RefreshMods();
        if (_backgroundActions) _ = AskShaders();   // (precompile HDR's shaders in the background if not prepared yet)
        return true;
    }

    async Task RemoveHdr()
    {
        CheckModIdle();
        var p = RequireProject();
        await HdrJob("REMOVING HDR", installing: false, async stop =>
        {
            if (p.IsDragoon)
            {
                await Task.Run(() => HdrManager.RemoveAsync(p.Root, line => Updater.Log(p.Root, "HDR: " + line), stop), stop);
            }
            else
            {
                if (HdrInstall.InUse(p)) await HdrTool(stop, "os_mods.py", "hdr-only", "off");
                await HdrTool(stop, "hdr.py", "remove");
                await HdrTool(stop, "os_mods.py", "apply");
            }
        });
        Surface.HdrError = null;
        if (Surface.LaunchMode == "hdr") Surface.SetLaunchMode("mods");
        await RefreshMods();
    }

    /// <summary>Before a start with HDR: its workspace the active one, and its plugins ready. False: no start.</summary>
    async Task<bool> PrepareHdr()
    {
        if (!await FinishPendingGameUpdate()) return false;
        var p = RequireProject();
        if (!HdrInstall.Read(p).Installed) { Surface.Alert("HDR IS NOT INSTALLED", "Install HDR from its card on the PLAY page first."); return false; }
        try
        {
            await HdrJob("PREPARING HDR", installing: false, async stop =>
            {
                if (p.IsDragoon)
                {
                    await Task.Run(() => HdrManager.SetOnlyAsync(p.Root, true, line => Updater.Log(p.Root, "HDR: " + line), stop), stop);
                }
                else
                {
                    var only = await HdrTool(stop, "os_mods.py", "hdr-only", "on");
                    bool ready = only.TryGetProperty("ready", out var yes)
                        ? yes.ValueKind != JsonValueKind.False
                        : !((await HdrTool(stop, "os_mods.py", "hdr-ready")).TryGetProperty("ready", out var r) && r.ValueKind == JsonValueKind.False);
                    if (!ready)
                    {
                        Surface.SetOperationLabel("UPDATING HDR'S PLUGINS");
                        await HdrTool(stop, (0, 100), "os_mods.py", "build");
                    }
                }
            });
            return true;
        }
        catch (OperationCanceledException) { return false; }
        catch (Exception error) { Surface.Alert("HDR COULD NOT BE PREPARED", error.Message); return false; }
    }

    /// <summary>Before any other start: nothing of HDR's left in it. The usual case costs a few small files read.</summary>
    async Task<bool> LeaveHdr()
    {
        var p = RequireProject();
        if (!HdrInstall.InUse(p)) return true;
        try
        {
            await HdrJob("LEAVING HDR", installing: false, stop =>
                p.IsDragoon
                    ? Task.Run(() => HdrManager.SetOnlyAsync(p.Root, false, line => Updater.Log(p.Root, "HDR: " + line), stop), stop)
                    : HdrTool(stop, "os_mods.py", "hdr-only", "off"));
            return true;
        }
        catch (Exception error) { Surface.Alert("HDR COULD NOT BE TURNED OFF", error.Message); return false; }
    }

    async Task HdrJob(string label, bool installing, Func<CancellationToken, Task> job)
    {
        using var cancel = new CancellationTokenSource();
        _modMutationVersion++;
        Surface.SetOperationLabel(label);
        Surface.OperationRunning = true;
        Surface.BeginHdr(installing);
        _hdrCancel = cancel;
        try { await job(cancel.Token); }
        finally { _hdrCancel = null; Surface.OperationRunning = false; Surface.EndHdr(); }
    }

    // (while tools/hdr.py swaps HDR's folders it is let finish, a few seconds of renames)
    async Task CancelHdr()
    {
        if (_hdrCancel is not { IsCancellationRequested: false } cancel) return;
        string journal = HdrInstall.Journal(RequireProject());
        for (int i = 0; i < 1200 && File.Exists(journal); i++) await Task.Delay(250);
        if (_hdrCancel == cancel) cancel.Cancel();
    }

    Task<JsonElement> HdrTool(CancellationToken stop, params string[] command) => HdrTool(stop, null, command);

    /// <summary>One of the tools run: its RESULT (hdr.py prints none). span: the part of the bar that its percentages fill.</summary>
    async Task<JsonElement> HdrTool(CancellationToken stop, (int From, int To)? span, params string[] command)
    {
        var p = RequireProject();
        var output = new StringBuilder();
        void Take(string line)
        {
            output.AppendLine(line);
            if (span is not { } bar || !(Regex.Match(line, @"^LOG .*?(\d+)( ?%|$)") is { Success: true } at) || !int.TryParse(at.Groups[1].Value, out int percent)) return;
            if (!at.Value.EndsWith('%') && !line.StartsWith("LOG percent ")) return;
            Dispatcher.UIThread.Post(() => Surface.HdrProgress(bar.From + (bar.To - bar.From) * Math.Clamp(percent, 0, 100) / 100));
        }
        int exit = await ProcessRunner.Run(new Command(p.Python, [p.PathIn("tools", command[0]), .. command[1..]], p.Root), Take, stop);
        string text = output.ToString();
        string[] lines = text.Split('\n', StringSplitOptions.TrimEntries | StringSplitOptions.RemoveEmptyEntries);
        if (lines.LastOrDefault(l => l.StartsWith("RESULT ")) is { } result)
        {
            using var doc = JsonDocument.Parse(result[7..]);
            if (doc.RootElement.GetProperty("ok").GetBoolean()) return doc.RootElement.Clone();
            throw new InvalidOperationException(ToolFailure(p, text));
        }
        if (exit != 0 || command[0] == "os_mods.py")
            throw new InvalidOperationException(ToolFailure(p, text));
        return default;
    }
}
