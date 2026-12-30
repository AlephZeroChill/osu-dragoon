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
using OpenSmash.Core.GameImport;
using OpenSmash.Visuals;

static class FinishedSetupChecks
{
    static void Wait(Task t) { while (!t.IsCompleted) { Dispatcher.UIThread.RunJobs(); Thread.Sleep(10); } Dispatcher.UIThread.RunJobs(); t.GetAwaiter().GetResult(); }
    static void Check(bool ok, string message) { if (!ok) throw new Exception(message); Console.WriteLine("PASS " + message); }

    // what a look at the player's folder finds (OpenSmash.Core/GameFiles/GameScan.cs), made up
    static GameScan Found()
    {
        GameContent Of(string kind, string type, string version, ulong title) => new() { Kind = kind, Type = type, DisplayVersion = version, TitleId = title, App = GameScan.Smash, Name = kind + ".nca", Container = kind + ".nsp", Path = "" };
        var scan = new GameScan { Contents = [Of("base", "program", "1.0.0", GameScan.Smash), Of("update", "program", "13.0.5", GameScan.Smash + 0x800), Of("dlc", "publicdata", "", GameScan.Smash + 0x1001), Of("dlc", "publicdata", "", GameScan.Smash + 0x1002)] };
        scan.Program = scan.Contents[1]; return scan;
    }

    public static void Run(string root, string? pictures)
    {
        string home = Path.Combine(root, "finished"), files = Path.Combine(root, "my-game");
        foreach (string folder in new[] { "runtime", "tools" }) Directory.CreateDirectory(Path.Combine(home, folder));
        Directory.CreateDirectory(files); File.WriteAllText(Path.Combine(files, "prod.keys"), "header_key = " + new string('0', 64) + "\n");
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
        string damaged = Path.Combine(files, "cut off.nsp"); File.WriteAllText(damaged, "PFS0 and nothing of it");
        string emptyFw = Path.Combine(root, "empty-fw"); Directory.CreateDirectory(emptyFw);
        surface.SetFolder("game", files); surface.SetFolder("keys", files);
        surface.SetFolder("firmware", emptyFw);
        Check(!surface.CheckFolders(), "an empty firmware folder is rejected before setup runs");
        surface.SetFolder("keys", emptyFw);
        Check(!surface.CheckFolders(), "and so is a keys folder without prod.keys");
        surface.SetFolder("keys", files);
        File.WriteAllText(Path.Combine(emptyFw, "0001.nca"), "x");
        Check(surface.CheckFolders(), "a firmware folder with .nca files passes");
        File.Delete(Path.Combine(emptyFw, "0001.nca")); surface.CheckFolders();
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
        string Told() => (string)typeof(ClassicSurface).GetProperty("FilesProblem", inside)!.GetValue(surface)!;
        var cant = (Dictionary<string, string>)typeof(ClassicSurface).GetField("_cant", inside)!.GetValue(surface)!;
        Draw("setup-firmware"); Check(hits.Any(x => x.Id == "pick:firmware"), "a firmware folder with nothing in it is shown, to be cleared");
        surface.SetFolder("firmware", ""); File.Delete(damaged); surface.CheckFolders();
        Look();
        Check(Said() == "No game files in this folder" && surface.CurrentView == "installer:setup", "a folder without the game: " + Said());
        File.WriteAllText(damaged, "PFS0 and nothing of it"); surface.CheckFolders();
        Look();
        Check(Told().StartsWith("The game files here cannot be read") && surface.CurrentView == "installer:setup", "a file that is no game: " + Said() + " " + Told());
        Draw("setup-problem");
        foreach (string id in new[] { "pick:game", "pick:keys" }) Check(hits.Any(x => x.Id == id), "the setup has " + id);
        foreach (string id in new[] { "act:check", "pick:firmware", "opt:shortcuts", "jobs:+", "jobs:-", "opt:license", "opt:updates", "opt:shaders", "opt:firewall", "opt:save_disk", "setup:tab:1" })
            Check(!hits.Any(x => x.Id == id), "the first setup asks for two folders and nothing else: no " + id);
        Check(cant.ContainsKey("act:install"), "its button is off while the files can't be used");
        surface.Activate("act:install"); Dispatcher.UIThread.RunJobs();
        Check(!surface.IsInstalling && surface.CurrentView == "installer:setup", "and starts nothing");
        void Fine() { surface.KnowScan(Found(), ""); Check(Said() == "Game and update 13.0.5 found, 2 DLC" && Told() == "", "the game found: " + Said()); }
        Fine(); Draw("setup");
        Check(hits.Any(x => x.Id == "act:install") && !cant.ContainsKey("act:install"), "and has its button once they are fine");

        surface.BeginInstall();
        string[] titles = OpenSmash.Core.GameImport.GameSetup.Steps;
        double last = 0;
        void Say(string line) { surface.ReceiveInstallLine(line); Check(surface.Progress >= last && surface.Progress < 1, $"the bar goes on: {surface.Progress:P0} at {line}"); last = surface.Progress; }
        for (int n = 0; n < titles.Length; n++)
        {
            Say($"[{n + 1}/{titles.Length}] {titles[n]}");
            if (n == 3) { Say("  checked 48% of the game's data, 3 blocks not found yet"); Draw("working"); Check(hits.Any(x => x.Id == "act:stop"), "it can be stopped"); }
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
        File.WriteAllText(p.PathIn("dump", "build_folders.txt"), $"game={files}\nkeys={files}\n");   // (GameSetup.cs writes it)
        surface.BeginInstall();
        for (int n = 0; n < titles.Length; n++) surface.ReceiveInstallLine($"[{n + 1}/{titles.Length}] {titles[n]}");
        surface.EndInstall(0);
        Check(p.IsBuilt, "ready once the game's program and its data are there");
        Draw("done");
        Check(hits.Any(x => x.Id == "act:play_now") && hits.Any(x => x.Id == "act:continue"), "finished setup offers Play Now and Continue");

        // a setup that fails says why and can be tried again (this one: no game in the folder, and nothing of Python or an installer)
        surface.Navigate("setup"); surface.ForgetFiles(); surface.CheckFolders();   // (not looked into: the setup itself finds it)
        Wait((Task)typeof(MainWindow).GetMethod("Install", inside)!.Invoke(window, null)!);
        Check(surface.CurrentView == "installer:build" && ((List<string>)typeof(ClassicSurface).GetField("_log", inside)!.GetValue(surface)!).Any(l => l.StartsWith("ERROR: The game files here cannot be read")), "a setup without the game says so");
        Check(File.ReadAllText(p.PathIn("build", "logs", "installer_window.log")).Contains("ERROR: The game files here cannot be read"), "in its log as well");
        Check(((string)typeof(ClassicSurface).GetField("_errMsg", inside)!.GetValue(surface)!).Contains("The game files here cannot be read"), "and on the page");
        Draw("failed");
        Check(hits.Any(x => x.Id == "act:resume") && hits.Any(x => x.Id == "act:back"), "and offers to try again, or other files");
        surface.Navigate("home"); surface.Navigate("setup"); Fine();
        Draw("files");
        foreach (string id in new[] { "pick:firmware", "act:install", "nav:back" }) Check(hits.Any(x => x.Id == id), "opened from the settings, it has " + id);
        File.WriteAllText(p.PathIn("dump", "modules", "modules.txt"), "main\nsubsdk0\nsdk\n");
        Check(!p.HasPreparedPlugins, "the game's own modules, which an older version prepared, are no plugins");
        File.WriteAllText(p.PathIn("dump", "modules", "modules.txt"), "libparam_hook\n");
        Check(p.HasPreparedPlugins, "a prepared plugin is one");
        File.Delete(p.PathIn("dump", "modules", "modules.txt"));

        // the game is read from the player's own file: Play says so when that is gone, and leads back to the setup
        string game = Path.Combine(files, "my game.nsp"); File.WriteAllText(game, "fixture");
        File.WriteAllText(p.PathIn("dump", "modules", "romfs.cfg"), game + "\n123456\n");
        Check(p.MovedGameFile == null, "the game's file is where it was");

        // the pages: nothing builds, frees disk space for a build or sends something to the recompiled game's servers
        var seen = new HashSet<string>();
        void Page(string name) { surface.FrozenTime += 5; Draw(name); seen.UnionWith(hits.Select(h => h.Id)); }
        Directory.CreateDirectory(p.PathIn("mods")); surface.Navigate("play"); Page("play");
        surface.Navigate("mods"); Page("mods");
        surface.Navigate("settings"); Page("settings");
        var tabs = ((Array)typeof(ClassicSurface).GetField("_settingsTabs", inside)!.GetValue(surface)!).Cast<object>().Select(t => (string)t.GetType().GetField("Name")!.GetValue(t)!).ToArray();
        for (int i = 0; i < tabs.Length; i++) { surface.Activate("tab:" + i); Page("settings-" + tabs[i].Split(' ')[0].ToLowerInvariant()); }
        Check(seen.Contains("update:check") && seen.Contains("tab:0"), "the pages of a finished program: " + string.Join(", ", tabs));
        foreach (string id in new[] { "update:build", "storage:own_copy", "storage:save_disk" }) Check(!seen.Contains(id), "none of them has " + id);
        Check(!tabs.Contains("Privacy") && !seen.Any(id => id.Contains("telemetry") || id.EndsWith("reports")), "nor reports to send");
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
            Wait((Task)typeof(MainWindow).GetMethod("CheckUpdates", inside)!.Invoke(window, [true, false])!);
            Check((string)typeof(MainWindow).GetField("_updateStatus", inside)!.GetValue(window)! == "uptodate", "no binary release yet (404) stays up to date");

            publish = true;
            Wait((Task)typeof(MainWindow).GetMethod("CheckUpdates", inside)!.Invoke(window, [false, false])!);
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
