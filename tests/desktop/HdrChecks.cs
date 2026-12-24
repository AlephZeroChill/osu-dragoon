using System.Reflection;
using System.Text.Json;
using Avalonia.Headless;
using Avalonia.Input;
using Avalonia.Threading;
using OpenSmash;
using OpenSmash.Core;
using OpenSmash.Visuals;

/// <summary>The PLAY page's HDR card and what its links do, with made-up tools that write down how they were called</summary>
static class HdrChecks
{
    const string Tool = """
import json,os,pathlib,sys,time
root=pathlib.Path(__file__).resolve().parent.parent
tool,cmd=pathlib.Path(__file__).stem,sys.argv[1:]
with (root/'calls.txt').open('a') as f:f.write(' '.join([tool]+cmd)+'\n')
def result(**all):print('RESULT '+json.dumps(all),flush=True)
def installed(version,pin):
 for name in ('hdr','hdr-assets','hdr-stages'):(root/'mods'/name).mkdir(parents=True,exist_ok=True)
 (root/'mods/hdr/ui').mkdir(exist_ok=True);(root/'mods/hdr/ui/hdr_version.txt').write_text(version+'-beta')
 (root/'dump/hdr').mkdir(parents=True,exist_ok=True)
 (root/'dump/hdr/installed.json').write_text(json.dumps({'version':version,'pin':pin}))
def hdr_only(on):
 file=root/'mods/mods.json';index=json.loads(file.read_text()) if file.exists() else {}
 index.pop('hdr_only',None)
 if on:index['hdr_only']={'first':True}
 file.write_text(json.dumps(index))
if tool=='hdr':
 if cmd==['remove']:
  import shutil
  for name in ('hdr','hdr-assets','hdr-stages'):shutil.rmtree(root/'mods'/name)
  (root/'dump/hdr/installed.json').unlink()
 if cmd==['status']:(root/'dump/hdr/replace.json').unlink(missing_ok=True)
 print('done')
elif cmd[0]=='status':print(json.dumps({'mods':[]}))
elif cmd[0] in ('hdr-download','hdr-update'):
 if (root/'fail').exists():result(ok=False,error='made-up network failure');sys.exit(1)
 print('LOG percent 40',flush=True)
 while (root/'hold').exists():(root/'held').touch();time.sleep(.01)
 installed('v0.50.12','AB');result(ok=True)
elif cmd[0]=='hdr-only':hdr_only(cmd[1]=='on');result(ok=True)
elif cmd[0]=='hdr-ready':result(ok=True,ready=not (root/'stale').exists())
elif cmd[0]=='refresh':
 print(''.join(f'LOG (standard) made_up_{n}.nro: plugin made_up_{n}.nro -> made_up_{n}\n' for n in range(14)),end='')
 if (root/'stops').exists():print("LOG the build stopped (code 1); its last lines:\nLOG   Traceback\nLOG   FileNotFoundError: made-up.exe")
 result(ok=False,error='the plugin build stopped' if (root/'stops').exists() else 'The plugin probe failed (code 1)');sys.exit(1)
elif cmd[0]=='build':(root/'stale').unlink(missing_ok=True);print('LOG percent 100');result(ok=True)
else:result(ok=True)
""";

    static void Check(bool ok, string message) { if (!ok) throw new Exception(message); Console.WriteLine("PASS " + message); }
    static object? Invoke(MainWindow window, string method, params object[] arguments) => typeof(MainWindow).GetMethod(method, BindingFlags.Instance | BindingFlags.NonPublic)!.Invoke(window, arguments);
    static void Pump(Func<bool> done)
    {
        var deadline = DateTime.UtcNow.AddSeconds(20);
        while (!done()) { Dispatcher.UIThread.RunJobs(); if (DateTime.UtcNow > deadline) throw new TimeoutException("HDR checks timed out"); Thread.Sleep(5); }
        Dispatcher.UIThread.RunJobs();
    }
    static void Finish(Task task) { Pump(() => task.IsCompleted); task.GetAwaiter().GetResult(); }
    static bool Yes(object? task) { Finish((Task)task!); return ((Task<bool>)task!).Result; }

    public static void Run(string root, string? pictures)
    {
        string home = Path.Combine(root, "hdr-card");
        foreach (string folder in new[] { "runtime", "tools", "mods/other", "build" }) Directory.CreateDirectory(Path.Combine(home, folder));
        File.WriteAllText(Path.Combine(home, "tools", "os_mods.py"), Tool);
        File.WriteAllText(Path.Combine(home, "tools", "hdr.py"), Tool);
        File.WriteAllText(Path.Combine(home, "mods", "mods.json"), "{\"mods\":{\"other\":{}}}");
        File.WriteAllText(Path.Combine(home, "tools", "hdr_pin.json"), "{\"version\":\"v0.50.12\",\"package\":{\"size\":1395750546,\"sha256\":\"ab\"}}");
        var p = new Project(home, Project.CurrentPlatform);
        Directory.CreateDirectory(Path.GetDirectoryName(p.GameExecutable)!); File.WriteAllText(p.GameExecutable, "fixture");
        string record = p.PathIn("dump", "hdr", "installed.json"), calls = p.PathIn("calls.txt"), mode = p.PathIn("build", "launch_mode.txt");
        void Installed(string version, string? pin)
        {
            foreach (string name in HdrInstall.Mods) Directory.CreateDirectory(p.PathIn("mods", name));
            Directory.CreateDirectory(Path.GetDirectoryName(record)!);
            File.WriteAllText(record, pin == null ? $"{{\"version\":\"{version}\"}}" : $"{{\"version\":\"{version}\",\"pin\":\"{pin}\"}}");
        }
        string[] Called() { var all = File.Exists(calls) ? File.ReadAllLines(calls) : []; File.Delete(calls); return all; }

        // what is there, from the files alone
        Check(HdrInstall.Read(p) is { Phase: HdrPhase.NotInstalled, Pinned: "v0.50.12", Bytes: 1395750546 }, "HDR not there: its card offers the install");
        Installed("v0.50.12", "AB");
        Check(HdrInstall.Read(p) is { Phase: HdrPhase.Ready, Bytes: 0, Version: "v0.50.12" }, "HDR at the pinned version is ready");
        Directory.CreateDirectory(p.PathIn("mods", "hdr", "ui")); File.WriteAllText(p.PathIn("mods", "hdr", "ui", "hdr_version.txt"), "v0.50.12-beta\n");
        Check(HdrInstall.Read(p).Version == "v0.50.12-beta", "the card shows HDR's own version label");
        Installed("v0.50.11", null); Check(HdrInstall.Read(p) is { Phase: HdrPhase.UpdateAvailable, Installed: true, Version: "v0.50.11" }, "an older HDR has an update");
        Installed("v0.50.12", "cd"); Check(HdrInstall.Read(p).Phase == HdrPhase.UpdateAvailable, "another package of the same version is an update as well");
        Installed("v0.50.12", null); Check(HdrInstall.Read(p).Phase == HdrPhase.Ready, "an install without a noted package counts by its version");
        Directory.Delete(p.PathIn("mods", "hdr-stages")); Check(HdrInstall.Read(p) is { Phase: HdrPhase.Incomplete, Installed: false }, "a missing folder: incomplete");
        Installed("v0.50.12", "AB"); File.WriteAllText(HdrInstall.Journal(p), "{}"); Check(HdrInstall.Read(p).Phase == HdrPhase.Incomplete, "a replace that was stopped: incomplete");
        File.Delete(HdrInstall.Journal(p));

        // the card remembered, and HDR first where nothing is saved yet
        string Mode() { var w = new MainWindow([], home, enableBackgroundActions: false); string now = w.Surface.LaunchMode; w.Close(); return now; }
        Check(Mode() == "hdr", "no card played yet and HDR installed: HDR is the choice");
        File.WriteAllText(mode, "mods\n"); Check(Mode() == "mods", "a saved choice stays");
        File.WriteAllText(mode, "hdr\n"); Check(Mode() == "hdr", "HDR is remembered");
        foreach (string name in HdrInstall.Mods) Directory.Delete(p.PathIn("mods", name), true);
        File.Delete(record);
        Check(Mode() == "mods", "HDR remembered but no longer installed: the modded game");
        File.Delete(mode);

        var window = new MainWindow([], home, enableBackgroundActions: false); window.Show();
        var surface = window.Surface; surface.FrozenTime = 10;
        var hits = (List<(string Id, System.Drawing.RectangleF R)>)typeof(ClassicSurface).GetField("_hits", BindingFlags.Instance | BindingFlags.NonPublic)!.GetValue(surface)!;
        double time = 20;
        void Draw(string name)
        {
            surface.FrozenTime = time += 5;   // (the card's files are read again, its appearance is over)
            foreach (var (w, h) in new[] { (1440, 810), (960, 540) })
            {
                window.Width = w; window.Height = h; surface.InvalidateVisual();
                using var frame = window.CaptureRenderedFrame();
                if (pictures != null) frame!.Save(Path.Combine(pictures, $"hdr-{name}-{w}.png"));
                var cards = hits.Where(x => x.Id.StartsWith("play:")).ToArray();
                Check(cards.All(a => a.R.Right <= frame!.PixelSize.Width && cards.All(b => a == b || !a.R.IntersectsWith(b.R))), $"the cards of the PLAY page don't overlap ({name}, {w}x{h})");
            }
            window.Width = 1440; window.Height = 810;
        }
        bool Has(string id) => hits.Any(x => x.Id == id);
        string? asked = null; bool act = true;
        surface.ActionRequested += id => { asked = id; if (act) _ = (Task)Invoke(window, "Action", id)!; };

        surface.Activate("nav:play"); Draw("not-installed");
        Check(Has("play:hdr") && Has("hdr:about") && !Has("hdr:uninstall") && !Has("hdr:room"), "not installed: the card and what HDR is");

        // the install: progress, stopped, failed, tried again
        File.WriteAllText(p.PathIn("hold"), "");
        surface.Activate("play:hdr"); Pump(() => File.Exists(p.PathIn("held")));
        Pump(() => (int)typeof(ClassicSurface).GetField("_hdrPercent", BindingFlags.Instance | BindingFlags.NonPublic)!.GetValue(surface)! == 24);
        Draw("installing");
        Check(surface.Hdr.Phase == HdrPhase.Installing && Has("hdr:cancel") && !Has("play:hdr") && !Has("play:mods"), "while it installs: Cancel, and no card starts the game");
        surface.Activate("hdr:cancel"); Pump(() => !surface.OperationRunning);
        Check(surface.Hdr.Phase == HdrPhase.NotInstalled && !surface.HasPrompt && !surface.GameRunning, "a stopped install starts nothing and shows no error");
        File.Delete(p.PathIn("hold")); File.WriteAllText(p.PathIn("fail"), "");
        Finish((Task)Invoke(window, "InstallHdr")!); Draw("failed");
        Check(surface.Hdr.Phase == HdrPhase.Error && surface.HdrError == "made-up network failure" && !File.Exists(mode), "a failed install: the card says why");
        File.Delete(p.PathIn("fail")); Called();
        Check(Yes(Invoke(window, "InstallHdr")) && surface.Hdr.Phase == HdrPhase.Ready && surface.LaunchMode == "hdr" && File.ReadAllText(mode).Trim() == "hdr", "installed: HDR is the choice from then on");
        Check(Called().SequenceEqual(["os_mods hdr-download", "os_mods build", "os_mods status"]) && !surface.GameRunning, "the install downloads HDR and makes its plugins, and starts no game");
        Check(new ModChanges(p).Scan().Length == 0, "HDR's folders are not taken for mods the player added");
        Draw("ready");
        Check(Has("play:hdr") && Has("hdr:room") && Has("hdr:uninstall") && !Has("hdr:about"), "installed: private room and uninstall");

        // the starts: HDR's workspace on before one with HDR, off before any other
        act = false;   // (asked only: the made-up game is not started)
        surface.SetLaunchMode("mods"); surface.Activate("play:hdr");
        Check(asked == "play" && surface.LaunchMode == "hdr", "Play HDR starts with HDR");
        Called();
        Check(Yes(Invoke(window, "PrepareHdr")) && Called().SequenceEqual(["os_mods hdr-only on", "os_mods hdr-ready"]), "a start with HDR switches its mode on");
        Check(HdrInstall.InUse(p), "HDR's mode is seen");
        File.WriteAllText(p.PathIn("stale"), "");
        Check(Yes(Invoke(window, "PrepareHdr")) && Called().SequenceEqual(["os_mods hdr-only on", "os_mods hdr-ready", "os_mods build"]), "HDR's plugins from before an update are made again first");
        Check(Yes(Invoke(window, "LeaveHdr")) && Called().SequenceEqual(["os_mods hdr-only off"]) && !HdrInstall.InUse(p), "any other start switches it off");
        Check(Yes(Invoke(window, "LeaveHdr")) && Called().Length == 0, "nothing of HDR's set: no tool is run");
        surface.SetLaunchMode("mods"); surface.PrivatePlay = []; surface.PrivateHdr = true;
        Check(surface.LaunchMode == "hdr", "HDR's private room is with HDR"); surface.PrivateHdr = false;
        Check(surface.LaunchMode == "mods", "the other private room is with the mods"); surface.PrivatePlay = null;

        // an older HDR: updated and played, or played as it is
        Installed("v0.50.11", null); Draw("update");
        Check(Has("hdr:skip") && !Has("hdr:uninstall"), "an update: play without it is offered");
        asked = null; surface.Activate("hdr:skip"); Check(asked == "play" && surface.LaunchMode == "hdr", "play without updating");
        asked = null; surface.Activate("play:hdr"); Check(asked == "hdr:update", "the card updates first");
        Check(Yes(Invoke(window, "InstallHdr")) && Called().Contains("os_mods hdr-update") && surface.Hdr.Phase == HdrPhase.Ready, "the update is downloaded");
        File.WriteAllText(HdrInstall.Journal(p), "{}"); Draw("incomplete"); Check(surface.Hdr.Phase == HdrPhase.Incomplete, "the card offers the repair"); Called();
        Check(Yes(Invoke(window, "InstallHdr")) && Called().SequenceEqual(["hdr status", "os_mods build", "os_mods status"]), "the repair finishes a stopped replace, without a download");

        // the keys: three cards above, the others below
        var select = typeof(ClassicSurface).GetField("_sel", BindingFlags.Instance | BindingFlags.NonPublic)!;
        surface.SetLaunchMode("hdr"); surface.Navigate("home"); surface.Activate("nav:play");
        Check((int)select.GetValue(surface)! == 2, "the PLAY page opens on the last card played");
        window.KeyPress(Key.Down, RawInputModifiers.None, PhysicalKey.ArrowDown, null); Check((int)select.GetValue(surface)! >= 3, "down: the row below");
        window.KeyPress(Key.Up, RawInputModifiers.None, PhysicalKey.ArrowUp, null); Check((int)select.GetValue(surface)! < 3, "up: back to the three cards");

        // a tool that stopped: why, not the first of the steps before it (a player's picture of the dialog, 2026-12-24)
        string Refresh() { try { Finish((Task)Invoke(window, "ModCommand", "refresh", null!, true)!); return ""; } catch (InvalidOperationException e) { return e.Message; } }
        string note = "\n\nThe steps before it are in build/logs/mods_error.log.", said = Refresh();
        Check(said == "The plugin probe failed (code 1)" + note, "a stopped tool: the dialog says why");
        Check(File.ReadAllLines(p.PathIn("build", "logs", "mods_error.log")).Count(l => l.StartsWith("LOG ")) == 14, "and every step is in the log");
        surface.Alert("COULD NOT CHECK MODS", said); Draw("tool-stopped"); surface.Activate("modal:yes");
        File.WriteAllText(p.PathIn("stops"), "");
        Check(Refresh() == "the plugin build stopped\n\nFileNotFoundError: made-up.exe" + note, "a stopped build: its last line as well"); Called();
        Check(ToolOutput.Error("{\"error\": \"mods.json is damaged\"}\n") == "mods.json is damaged", "the mods' status: its error");
        Check(ToolOutput.Error("one\nTraceback\nValueError: x\n") == "one\nTraceback\nValueError: x" && ToolOutput.Error(string.Join("\n", Enumerable.Range(1, 9))) == "4\n5\n6\n7\n8\n9", "a tool that broke: its last lines");

        // taken out again
        Invoke(window, "PrepareHdr"); Pump(() => !surface.OperationRunning); Called();
        act = true;
        surface.Activate("hdr:uninstall"); Check(surface.HasPrompt && Called().Length == 0, "uninstalling HDR asks first");
        surface.Activate("modal:yes"); Pump(() => !surface.OperationRunning && surface.Hdr.Phase == HdrPhase.NotInstalled && surface.LaunchMode == "mods");
        Pump(() => File.Exists(calls) && File.ReadAllLines(calls).Contains("os_mods status"));
        Check(Called().SequenceEqual(["os_mods hdr-only off", "hdr remove", "os_mods apply", "os_mods status"]), "HDR is switched off and removed, the other mods made ready again");
        window.Close();
    }
}
