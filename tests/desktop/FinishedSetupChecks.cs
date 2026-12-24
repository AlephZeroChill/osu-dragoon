// The launcher's setup where the program came finished in a package (tools/dragoon.py shipped): the player chooses their
// files and nothing is built, updated from the recompiled game's releases, or said to take hours. No game files here.
using System.Net;
using System.Net.Sockets;
using System.Reflection;
using System.Security.Cryptography;
using System.Text;
using Avalonia.Headless;
using Avalonia.Threading;
using OpenSmash;
using OpenSmash.Core;
using OpenSmash.Visuals;

static class FinishedSetupChecks
{
    static void Check(bool ok, string message) { if (!ok) throw new Exception(message); Console.WriteLine("PASS " + message); }

    public static void Run(string root, string? pictures)
    {
        string home = Path.Combine(root, "finished"), files = Path.Combine(root, "my-game");
        foreach (string folder in new[] { "runtime", "tools" }) Directory.CreateDirectory(Path.Combine(home, folder));
        Directory.CreateDirectory(files); File.WriteAllText(Path.Combine(files, "prod.keys"), "");
        File.WriteAllText(Path.Combine(home, "tools", "os_mods.py"), "");
        var p = new Project(home, Project.CurrentPlatform);
        string beside = Path.GetDirectoryName(p.GameExecutable)!;
        Directory.CreateDirectory(beside);
        foreach (string name in new[] { Path.GetFileName(p.GameExecutable), "dragoon.txt" }) File.WriteAllText(Path.Combine(beside, name), "fixture");
        Check(p.IsBuilt && !p.IsFinished, "a program built here is ready once it is there");
        File.WriteAllText(Path.Combine(beside, "shipped.txt"), "runtime 0x1\n");
        Check(p.IsFinished && !p.IsBuilt, "a finished program is not ready before the game files are read");
        Check(!SetupReport.Enabled(home), "shipped Dragoon builds do not auto-send setup error reports to upstream");
        var winProj = new Project(home, DesktopPlatform.Windows);
        Directory.CreateDirectory(Path.Combine(home, "build"));
        foreach (string name in new[] { "ssbu.exe", "dragoon.txt", "shipped.txt" }) File.WriteAllText(Path.Combine(home, "build", name), "fixture");
        Check(winProj.IsFinished, "Windows shipped project detected via build/shipped.txt");
        var winInst = Commands.Install(winProj, new Commands.InstallOptions(files, files, "", "Player", 4, Shortcuts: true, Firewall: true, Shaders: true, Updates: true, AcceptLicense: true));
        Check(winInst.Arguments.Contains("-NoUpdate") && !winInst.Arguments.Contains("-Shaders") && !winInst.Arguments.Contains("-Firewall") && !winInst.Arguments.Contains("-AcceptLicense"),
            "shipped Windows install passes -NoUpdate and omits -Shaders, -Firewall, and -AcceptLicense");

        var window = new MainWindow([], home, enableBackgroundActions: false); window.Show();
        var surface = window.Surface; surface.FrozenTime = 10;
        Check(surface.IsInstaller && surface.CurrentView == "installer:setup", "a new package opens the setup");
        Check(surface.Username.Length > 0, "a default username is filled in so setup can start right away");
        Check(surface.LaunchMode == "vanilla", "a finished package with no mods defaults to vanilla");
        string emptyFw = Path.Combine(root, "empty-fw"); Directory.CreateDirectory(emptyFw);
        surface.SetFolder("game", files); surface.SetFolder("keys", files);
        surface.SetFolder("firmware", emptyFw);
        Check(!surface.CheckFolders(), "an empty firmware folder is rejected before setup runs");
        File.WriteAllText(Path.Combine(emptyFw, "0001.nca"), "");
        Check(surface.CheckFolders(), "a firmware folder with .nca files passes");
        surface.SetFolder("firmware", "");
        const BindingFlags inside = BindingFlags.Instance | BindingFlags.NonPublic;
        var hits = (List<(string Id, System.Drawing.RectangleF R)>)typeof(ClassicSurface).GetField("_hits", inside)!.GetValue(surface)!;
        void Draw(string name)
        {
            foreach (var (w, h) in new[] { (1440, 810), (960, 540) })
            {
                window.Width = w; window.Height = h; surface.InvalidateVisual();
                using var frame = window.CaptureRenderedFrame();
                if (pictures != null) frame!.Save(Path.Combine(pictures, $"finished-{name}-{w}.png"));
            }
        }
        Draw("setup");
        foreach (string id in new[] { "pick:game", "pick:keys", "pick:firmware", "act:install", "opt:shortcuts" }) Check(hits.Any(x => x.Id == id), "the setup has " + id);
        foreach (string id in new[] { "jobs:+", "opt:license", "opt:updates", "opt:shaders", "opt:firewall" }) Check(!hits.Any(x => x.Id == id), "nothing about a build: no " + id);

        surface.BeginInstall();
        string[] titles = ["Your game files", "The game's program", "The fonts", "The game's data and its update", "Your DLC", "The game's code"];
        double last = 0;
        void Say(string line) { surface.ReceiveInstallLine(line); Check(surface.Progress >= last && surface.Progress < 1, $"the bar goes on: {surface.Progress:P0} at {line}"); last = surface.Progress; }
        Say("Check this PC");   // (the installer's own steps come first, without a number)
        for (int n = 0; n < titles.Length; n++)
        {
            Say($"[{n + 1}/6] {titles[n]}");
            if (n == 3) { Say("  verified 500,000 of 1,074,277 blocks (3s)"); Draw("working"); }
        }
        Say("  2 of 3 modules");
        Check(last > .80, $"the bar is near its end at the last modules ({last:P0})");

        if (p.Platform == DesktopPlatform.Linux)
        {
            var inst = Commands.Install(p, new Commands.InstallOptions(files, files, "", "Player", 4, Shortcuts: true, Firewall: false, Shaders: false, Updates: false));
            Check(inst.Executable == p.Python && inst.Arguments.Contains(p.PathIn("tools", "linux", "install_linux.py")) && !inst.Arguments.Contains("--jobs"),
                "shipped Linux install runs install_linux.py directly without bash/install.sh or --jobs");
            var env = Commands.GuiEnvironment(p, shortcuts: true, firewall: false);
            Check(!env.ContainsKey("SUDO_ASKPASS") && !env.ContainsKey("SSBU_GUI_FIREWALL"),
                "shipped Linux install environment omits SUDO_ASKPASS and SSBU_GUI_FIREWALL");
            var playOn = Commands.Play(p, true);
            var playOff = Commands.Play(p, false);
            Check(playOn.Executable == p.GameExecutable && playOn.Arguments.Contains("--online"),
                "shipped Linux online launch runs ssbu directly without play.sh/run.sh");
            Check(playOff.Executable == p.GameExecutable && !playOff.Arguments.Contains("--online"),
                "shipped Linux offline launch runs ssbu directly without shell wrapper");
        }
        surface.EndInstall(0);
        Check(!p.IsBuilt && !((bool)typeof(ClassicSurface).GetField("_succeeded", inside)!.GetValue(surface)!), "without the game's data the setup has not worked, whatever it said");
        Directory.CreateDirectory(p.PathIn("dump", "modules"));
        foreach (string name in new[] { "modules.txt", "romfs.cfg" }) File.WriteAllText(p.PathIn("dump", "modules", name), "");
        surface.EndInstall(0);
        Check(p.IsBuilt, "ready once its modules and its data are there");
        Draw("done");
        Check(hits.Any(x => x.Id == "act:play_now") && hits.Any(x => x.Id == "act:continue"), "finished setup offers Play Now and Continue");

        // the game is read from the player's own file: Play says so when that is gone, and leads back to the setup
        string game = Path.Combine(files, "my game.nsp"); File.WriteAllText(game, "fixture");
        File.WriteAllText(p.PathIn("dump", "modules", "romfs.cfg"), game + "\n123456\n");
        Check(p.MovedGameFile == null, "the game's file is where it was");
        File.Delete(game); surface.Navigate("home");
        ((Task)typeof(MainWindow).GetMethod("Play", inside)!.Invoke(window, null)!).GetAwaiter().GetResult();
        Check(surface.HasPrompt && !surface.GameRunning, "Play doesn't start without it");
        Draw("moved");
        surface.Activate("modal:no");
        ((Task)typeof(MainWindow).GetMethod("CompileShaders", inside)!.Invoke(window, ["low"])!).GetAwaiter().GetResult();
        Check(surface.HasPrompt, "nor are shaders prepared without it");
        surface.Activate("modal:yes");
        Check(surface.IsInstaller && !surface.HasPrompt, "it opens the setup");

        // Binary release updates from GitHub (AlephZeroChill/osu-dragoon): 404 before first release stays uptodate,
        // a newer binary release is detected and applied via --update-only with SHA-256 verification.
        var stale = (Task<bool>)typeof(MainWindow).GetMethod("CheckStaleGame", inside)!.Invoke(window, [p])!;
        Check(stale.IsCompletedSuccessfully && !stale.Result, "CheckStaleGame skips shipped packages without network");

        string? prevApi = Environment.GetEnvironmentVariable("OPENSMASH_DRAGOON_RELEASE_API");
        try
        {
            var probe = new TcpListener(IPAddress.Loopback, 0); probe.Start();
            int port = ((IPEndPoint)probe.LocalEndpoint).Port; probe.Stop();
            string baseUrl = $"http://127.0.0.1:{port}";
            Environment.SetEnvironmentVariable("OPENSMASH_DRAGOON_RELEASE_API", baseUrl);

            byte[] fakeAppImage = Encoding.UTF8.GetBytes("#!/bin/sh\nset -e\n[ \"$1\" = \"--update-only\" ]\nprintf 'runtime 0x1\\ntag v0.2.0\\n' > \"$OPENSMASH_HOME/build-linux/shipped.txt\"\nprintf 'ok' > \"$OPENSMASH_HOME/updated_marker.txt\"\n");
            string fakeSha = Convert.ToHexString(SHA256.HashData(fakeAppImage)).ToLowerInvariant();
            bool publish = false;
            using var server = new HttpListener();
            server.Prefixes.Add(baseUrl + "/");
            server.Start();
            var serve = Task.Run(async () =>
            {
                while (server.IsListening)
                {
                    HttpListenerContext ctx;
                    try { ctx = await server.GetContextAsync(); }
                    catch (HttpListenerException) { break; }
                    catch (ObjectDisposedException) { break; }
                    if (ctx.Request.Url!.AbsolutePath == "/releases/latest")
                    {
                        if (!publish)
                        {
                            ctx.Response.StatusCode = 404;
                            ctx.Response.Close();
                            continue;
                        }
                        string assetName = p.Platform == DesktopPlatform.Windows ? "OpenSmash-Dragoon-win-x64.zip" : "OpenSmash-x86_64.AppImage";
                        byte[] body = Encoding.UTF8.GetBytes(
                            $"{{\"tag_name\":\"v0.2.0\",\"target_commitish\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\",\"assets\":[{{\"name\":\"{assetName}\",\"browser_download_url\":\"{baseUrl}/download/{assetName}\",\"digest\":\"sha256:{fakeSha}\"}}]}}");
                        ctx.Response.ContentType = "application/json";
                        ctx.Response.ContentLength64 = body.Length;
                        await ctx.Response.OutputStream.WriteAsync(body);
                        ctx.Response.Close();
                    }
                    else if (ctx.Request.Url.AbsolutePath.StartsWith("/download/", StringComparison.Ordinal))
                    {
                        ctx.Response.ContentType = "application/octet-stream";
                        ctx.Response.ContentLength64 = fakeAppImage.Length;
                        await ctx.Response.OutputStream.WriteAsync(fakeAppImage);
                        ctx.Response.Close();
                    }
                    else { ctx.Response.StatusCode = 404; ctx.Response.Close(); }
                }
            });

            static void Wait(Task t) { while (!t.IsCompleted) { Dispatcher.UIThread.RunJobs(); Thread.Sleep(10); } t.GetAwaiter().GetResult(); }

            File.WriteAllText(Path.Combine(beside, "shipped.txt"), "runtime 0x1\ntag v0.1.0\n");
            Wait((Task)typeof(MainWindow).GetMethod("CheckUpdates", inside)!.Invoke(window, [true])!);
            Check((string)typeof(MainWindow).GetField("_updateStatus", inside)!.GetValue(window)! == "uptodate", "no binary release yet (404) stays up to date");

            publish = true;
            Wait((Task)typeof(MainWindow).GetMethod("CheckUpdates", inside)!.Invoke(window, [false])!);
            Check((string)typeof(MainWindow).GetField("_updateStatus", inside)!.GetValue(window)! == "available", "newer GitHub binary release is detected");

            if (p.Platform == DesktopPlatform.Linux)
            {
                Wait((Task)typeof(MainWindow).GetMethod("ApplyUpdate", inside)!.Invoke(window, null)!);
                Check(File.Exists(Path.Combine(home, "updated_marker.txt")), "binary AppImage update ran --update-only against the install folder");
                Check(!File.Exists(Path.Combine(home, "build", "updates", "OpenSmash-x86_64.AppImage")), "downloaded AppImage cleaned up after install");
                Check((string)typeof(MainWindow).GetField("_updateStatus", inside)!.GetValue(window)! == "uptodate", "after applying binary release, status is up to date");
            }
            server.Stop();
            serve.Wait(2000);
        }
        finally
        {
            Environment.SetEnvironmentVariable("OPENSMASH_DRAGOON_RELEASE_API", prevApi);
        }
        window.Close();
    }
}
