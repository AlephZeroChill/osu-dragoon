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
    static void Wait(Task t) { while (!t.IsCompleted) { Dispatcher.UIThread.RunJobs(); Thread.Sleep(10); } Dispatcher.UIThread.RunJobs(); t.GetAwaiter().GetResult(); }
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

        var window = new MainWindow([], home, enableBackgroundActions: false); window.Show();
        var surface = window.Surface; surface.FrozenTime = 10;
        Check(surface.IsInstaller && surface.CurrentView == "installer:setup", "a new package opens the setup");
        Check(surface.LaunchMode == "vanilla", "a finished package with no mods defaults to vanilla");
        string emptyFw = Path.Combine(root, "empty-fw"); Directory.CreateDirectory(emptyFw);
        surface.SetFolder("game", files); surface.SetFolder("keys", files);
        surface.SetFolder("firmware", emptyFw);
        Check(!surface.CheckFolders(), "an empty firmware folder is rejected before setup runs");
        surface.SetFolder("keys", emptyFw);
        Check(!surface.CheckFolders(), "and so is a keys folder without prod.keys");
        surface.SetFolder("keys", files);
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
        // the folders are looked into as they are chosen, and what is wrong is said below them
        void Look() => Wait((Task)typeof(MainWindow).GetMethod("ScanFolders", inside)!.Invoke(window, null)!);
        string Said() => (string)typeof(ClassicSurface).GetField("_gameStatus", inside)!.GetValue(surface)!;
        Look();
        Check(Said().Contains("no game files here") && surface.CurrentView == "installer:setup", "a folder without the game: " + Said());
        Draw("setup-problem");
        foreach (string id in new[] { "pick:game", "pick:keys" }) Check(hits.Any(x => x.Id == id), "the setup has " + id);
        foreach (string id in new[] { "act:install", "act:check", "pick:firmware", "opt:shortcuts", "jobs:+", "opt:license", "opt:updates", "opt:shaders", "opt:firewall" })
            Check(!hits.Any(x => x.Id == id), "the first setup asks for two folders and nothing else: no " + id);
        surface.ShowScan("Super Smash Bros. Ultimate 13.0.5, 99 DLC items", true);
        Draw("setup");
        Check(hits.Any(x => x.Id == "act:install"), "and has its button once they are fine");

        surface.BeginInstall();
        string[] titles = OpenSmash.Core.GameFiles.GameSetup.Steps;
        double last = 0;
        void Say(string line) { surface.ReceiveInstallLine(line); Check(surface.Progress >= last && surface.Progress < 1, $"the bar goes on: {surface.Progress:P0} at {line}"); last = surface.Progress; }
        for (int n = 0; n < titles.Length; n++)
        {
            Say($"[{n + 1}/{titles.Length}] {titles[n]}");
            if (n == 3) { Say("  checked 48% of the game's data, 3 blocks not found yet"); Draw("working"); }
        }
        Check(last > .80, $"the bar is near its end at the last step ({last:P0})");

        if (p.Platform == DesktopPlatform.Linux)
        {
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
        Directory.CreateDirectory(p.PathIn("dump", "exefs"));
        File.WriteAllText(p.PathIn("dump", "modules", "romfs.cfg"), "");
        Check(!p.IsBuilt, "its data alone is not enough");
        File.WriteAllText(p.PathIn("dump", "exefs", "main"), "");
        surface.BeginInstall();
        for (int n = 0; n < titles.Length; n++) surface.ReceiveInstallLine($"[{n + 1}/{titles.Length}] {titles[n]}");
        surface.EndInstall(0);
        Check(p.IsBuilt, "ready once the game's program and its data are there");
        Draw("done");
        Check(hits.Any(x => x.Id == "act:play_now") && hits.Any(x => x.Id == "act:continue"), "finished setup offers Play Now and Continue");

        // a setup that fails says why and can be tried again (this one: no game in the folder, and nothing of Python or an installer)
        surface.Navigate("setup");
        Wait((Task)typeof(MainWindow).GetMethod("Install", inside)!.Invoke(window, null)!);
        Check(surface.CurrentView == "installer:build" && surface.LogLines.Any(l => l.StartsWith("ERROR: There are no game files here")), "a setup without the game says so");
        Check(File.ReadAllText(p.PathIn("build", "logs", "installer_window.log")).Contains("ERROR: There are no game files here"), "in its log as well");
        Draw("failed");
        Check(hits.Any(x => x.Id == "act:resume") && hits.Any(x => x.Id == "act:back"), "and offers to try again, or other files");
        surface.Navigate("setup"); surface.ShowScan("Super Smash Bros. Ultimate 13.0.5, 99 DLC items", true);
        Draw("files");
        foreach (string id in new[] { "pick:firmware", "act:install", "act:home" }) Check(hits.Any(x => x.Id == id), "opened from the settings, it has " + id);
        File.WriteAllText(p.PathIn("dump", "modules", "modules.txt"), "main\nsubsdk0\nsdk\n");
        Check(!p.HasPreparedPlugins, "the game's own modules, which an older version prepared, are no plugins");
        File.WriteAllText(p.PathIn("dump", "modules", "modules.txt"), "libparam_hook\n");
        Check(p.HasPreparedPlugins, "a prepared plugin is one");
        File.Delete(p.PathIn("dump", "modules", "modules.txt"));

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
