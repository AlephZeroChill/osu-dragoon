using System.Diagnostics;
using System.IO.Compression;
using System.Net;
using System.Net.Http;
using System.Security.Cryptography;
using System.Text.Json;
using System.Text.RegularExpressions;
using OpenSmash.Core;
using OpenSmash.Launcher;

namespace OpenSmash;

// Binary release self-updates for shipped Dragoon packages (build-linux/shipped.txt or build/shipped.txt).
// Kept in its own partial class so upstream Updates.cs stays easy to rebase.
public sealed partial class MainWindow
{
    const string DefaultDragoonReleaseRepo = "AlephZeroChill/osu-dragoon";
    internal const string DragoonPage = "https://github.com/" + DefaultDragoonReleaseRepo;
    static readonly HttpClient DownloadHttp = new() { Timeout = Timeout.InfiniteTimeSpan };

    sealed record DragoonRelease(string Tag, string Commit, string AssetName, string DownloadUrl, string? Sha256, string? Sha256Url);
    sealed record ShippedMeta(string Runtime, string Commit, string Tag, string Repo);

    DragoonRelease? _dragoonRelease;
    DateTime _dragoonCheckedAtUtc;
    string _dragoonLastError = "";

    // Remove *.old / stale *.upd files left behind by an earlier in-app update (including subdirectories under build/ and deps/).
    internal static void CleanupOldUpdateFiles(Project p)
    {
        try
        {
            if (Directory.Exists(p.Root))
            {
                foreach (string pattern in new[] { "*.old", "*.upd" })
                    foreach (string file in Directory.EnumerateFiles(p.Root, pattern, SearchOption.TopDirectoryOnly))
                        try { File.Delete(file); } catch (Exception) { }
            }
            foreach (string dir in new[] { p.PathIn("build"), p.PathIn("deps") })
            {
                if (!Directory.Exists(dir)) continue;
                foreach (string pattern in new[] { "*.old", "*.upd" })
                    foreach (string file in Directory.EnumerateFiles(dir, pattern, SearchOption.AllDirectories))
                        try { File.Delete(file); } catch (Exception) { }
            }
        }
        catch (Exception) { }
    }

    static ShippedMeta ReadShippedMeta(Project p)
    {
        string runtime = "", commit = "", tag = "", repo = "";
        string path = Path.Combine(Path.GetDirectoryName(p.GameExecutable)!, "shipped.txt");
        if (File.Exists(path))
        {
            foreach (string raw in File.ReadLines(path))
            {
                string[] parts = raw.Trim().Split((char[]?)null, 2, StringSplitOptions.RemoveEmptyEntries);
                if (parts.Length < 2) continue;
                switch (parts[0].ToLowerInvariant())
                {
                    case "runtime": runtime = parts[1].Trim(); break;
                    case "commit": commit = parts[1].Trim(); break;
                    case "tag": tag = parts[1].Trim(); break;
                    case "repo": repo = parts[1].Trim(); break;
                }
            }
        }
        if (commit.Length == 0)
        {
            string source = p.PathIn("tools", "source_version.txt");
            if (File.Exists(source))
            {
                string first = File.ReadAllText(source).Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries).FirstOrDefault() ?? "";
                if (Regex.IsMatch(first, @"^[0-9a-fA-F]{40}$")) commit = first.ToLowerInvariant();
            }
        }
        return new(runtime, commit, tag, repo);
    }

    static string DragoonReleaseApiBase(ShippedMeta meta)
    {
        string? explicitApi = Environment.GetEnvironmentVariable("OPENSMASH_DRAGOON_RELEASE_API")?.Trim();
        if (!string.IsNullOrEmpty(explicitApi)) return explicitApi.TrimEnd('/');
        string? envRepo = Environment.GetEnvironmentVariable("OPENSMASH_DRAGOON_RELEASE_REPO")?.Trim();
        string repo = !string.IsNullOrEmpty(envRepo) ? envRepo
            : !string.IsNullOrEmpty(meta.Repo) ? meta.Repo
            : DefaultDragoonReleaseRepo;
        return "https://api.github.com/repos/" + repo.Trim('/');
    }

    static (string Name, string Url, string? Sha256, string? Sha256Url)? SelectDragoonAsset(JsonElement assets, DesktopPlatform platform)
    {
        if (assets.ValueKind != JsonValueKind.Array) return null;
        var list = new List<(string Name, string Url, string? Digest)>();
        foreach (var item in assets.EnumerateArray())
        {
            string name = item.TryGetProperty("name", out var n) ? n.GetString() ?? "" : "";
            string url = item.TryGetProperty("browser_download_url", out var u) ? u.GetString() ?? "" : "";
            string? digest = item.TryGetProperty("digest", out var d) ? d.GetString() : null;
            if (name.Length > 0 && url.Length > 0) list.Add((name, url, digest));
        }
        (string Name, string Url, string? Digest)? picked = platform switch
        {
            DesktopPlatform.Linux => list.FirstOrDefault(a => a.Name.EndsWith(".AppImage", StringComparison.OrdinalIgnoreCase) && a.Name.Contains("x86_64", StringComparison.OrdinalIgnoreCase)) is { Name.Length: > 0 } x64
                ? x64
                : list.FirstOrDefault(a => a.Name.EndsWith(".AppImage", StringComparison.OrdinalIgnoreCase)) is { Name.Length: > 0 } anyApp
                    ? anyApp
                    : null,
            DesktopPlatform.Windows => list.FirstOrDefault(a => a.Name.EndsWith(".zip", StringComparison.OrdinalIgnoreCase) && a.Name.Contains("win", StringComparison.OrdinalIgnoreCase)) is { Name.Length: > 0 } winZip
                ? winZip
                : null,
            _ => null,
        };
        if (picked == null) return null;
        string? sha = ParseSha256Digest(picked.Value.Digest);
        var shaAsset = list.FirstOrDefault(a => a.Name.Equals(picked.Value.Name + ".sha256", StringComparison.OrdinalIgnoreCase));
        return (picked.Value.Name, picked.Value.Url, sha, shaAsset.Url is { Length: > 0 } ? shaAsset.Url : null);
    }

    static string? ParseSha256Digest(string? text)
    {
        if (string.IsNullOrWhiteSpace(text)) return null;
        string s = text.Trim();
        if (s.StartsWith("sha256:", StringComparison.OrdinalIgnoreCase)) s = s[7..].Trim();
        string first = s.Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries).FirstOrDefault() ?? "";
        return Regex.IsMatch(first, @"^[0-9a-fA-F]{64}$") ? first.ToLowerInvariant() : null;
    }

    internal static bool SameReleaseCommit(string localCommit, string releaseCommit)
    {
        if (localCommit.Length < 7 || releaseCommit.Length < 7) return false;
        if (!localCommit.All(Uri.IsHexDigit) || !releaseCommit.All(Uri.IsHexDigit)) return false;
        return localCommit.StartsWith(releaseCommit, StringComparison.OrdinalIgnoreCase)
            || releaseCommit.StartsWith(localCommit, StringComparison.OrdinalIgnoreCase);
    }

    /// <param name="quiet">asked again by itself (MainWindow.Connection.cs): only an answer is shown, and nothing is asked</param>
    async Task CheckDragoonUpdate(bool atBoot = false, bool quiet = false)
    {
        if (_closed || _updateBusy || _project == null) return;
        string? apiOverride = Environment.GetEnvironmentVariable("OPENSMASH_DRAGOON_RELEASE_API")?.Trim();
        if (string.Equals(apiOverride, "off", StringComparison.OrdinalIgnoreCase))
        {
            _dragoonRelease = null;
            _updateStatus = "uptodate";
            Surface.SetUpdateResult("uptodate", "Updates are turned off.");
            return;
        }
        var p = _project;
        var meta = ReadShippedMeta(p);
        string apiBase = DragoonReleaseApiBase(meta);
        bool failed = false;
        _dragoonLastError = "";
        if (!quiet)
        {
            _updateBusy = true;
            _updateStatus = "checking";
            _dragoonRelease = null;
            Surface.SetUpdateResult("checking", "");
        }
        string localShown = meta.Tag.Length > 0 ? meta.Tag : meta.Commit;
        string remoteShown = "", message = "";
        int behind = 0;
        try
        {
            using var request = new HttpRequestMessage(HttpMethod.Get, apiBase + "/releases/latest");
            request.Headers.UserAgent.ParseAdd("OpenSmash-Launcher/1.0");
            using var response = await Http.SendAsync(request);
            if (response.StatusCode == HttpStatusCode.NotFound)
            {
                _updateStatus = "uptodate";
                _dragoonCheckedAtUtc = DateTime.UtcNow;
                message = "No release has been published yet.";
            }
            else
            {
                response.EnsureSuccessStatusCode();
                using var doc = JsonDocument.Parse(await response.Content.ReadAsStringAsync());
                var root = doc.RootElement;
                string tag = root.TryGetProperty("tag_name", out var tn) ? tn.GetString()?.Trim() ?? "" : "";
                string commit = root.TryGetProperty("target_commitish", out var tc) ? tc.GetString()?.Trim() ?? "" : "";
                remoteShown = tag.Length > 0 ? tag : commit;
                var asset = root.TryGetProperty("assets", out var assets) ? SelectDragoonAsset(assets, p.Platform) : null;
                if (tag.Length == 0 || asset == null)
                {
                    _updateStatus = "uptodate";
                    message = tag.Length > 0 ? UiLocale.Format("Release {0} has no download for this system.", tag) : "No release has been published yet.";
                }
                else if ((meta.Tag.Length > 0 && meta.Tag.Equals(tag, StringComparison.OrdinalIgnoreCase))
                    || SameReleaseCommit(meta.Commit, commit))
                {
                    _updateStatus = "uptodate";
                    message = "OpenSmash is up to date.";
                }
                else if (meta.Tag.Length > 0
                    && SemVer.TryParse(meta.Tag.TrimStart('v', 'V'), out var localVer)
                    && SemVer.TryParse(tag.TrimStart('v', 'V'), out var remoteVer)
                    && localVer.CompareTo(remoteVer) >= 0)
                {
                    _updateStatus = "uptodate";
                    message = "You have a newer build than the latest release.";
                }
                else
                {
                    _dragoonRelease = new DragoonRelease(tag, commit, asset.Value.Name, asset.Value.Url, asset.Value.Sha256, asset.Value.Sha256Url);
                    _updateStatus = "available";
                    behind = 1;
                    message = UiLocale.Format("OpenSmash {0} is ready to install.", tag);
                }
                _dragoonCheckedAtUtc = DateTime.UtcNow;
            }
        }
        catch (Exception error)
        {
            failed = true;
            _dragoonLastError = message = UpdateSays(error);
            _updateUnknown = Internet.Passing(error);   // (asked again once there is a connection)
            if (!quiet) { _updateStatus = "error"; Updater.Log(p.Root, "update check: " + error.Message); }
        }
        finally
        {
            if (!quiet) _updateBusy = false;
            if (!failed) _updateUnknown = false;
            if (!_closed && !(quiet && failed)) Surface.SetUpdateResult(_updateStatus, message, localShown, remoteShown, behind);
        }
        if (atBoot && !_closed && _updateStatus == "available" && Surface.UpdatePromptEnabled && p == _project
            && !Surface.GameRunning && !Surface.StartingGame && !Surface.OperationRunning && !Surface.HasPrompt && !Surface.IsInstaller)
        {
            string choice = await Surface.ShowUpdatePrompt();
            if (choice == "update" && !_closed) await ApplyDragoonUpdate(fromPrompt: true);
        }
    }

    async Task ApplyDragoonUpdate(bool fromPrompt = false)
    {
        bool Taken() => _closed || _updateBusy || Surface.OperationRunning || Surface.GameRunning || Surface.IsInstalling || _playPreflight || _project == null;
        if (Taken() || ArenaHoldsUpdate() || await GameElsewhere() || Taken()) return;   // (Maintenance.cs)
        // Refresh from GitHub if no release is cached or the check is older than 5 minutes, avoiding redundant calls on immediate clicks.
        if (_dragoonRelease == null || DateTime.UtcNow - _dragoonCheckedAtUtc > TimeSpan.FromMinutes(5))
        {
            await CheckDragoonUpdate();
            if (_dragoonRelease == null)
            {
                if (fromPrompt && !_closed && _dragoonLastError.Length > 0)
                    Surface.Alert("Update did not finish", _dragoonLastError);
                return;
            }
        }
        var p = RequireProject();
        var rel = _dragoonRelease;
        string downloading = UiLocale.Format("Downloading OpenSmash {0}", rel.Tag);
        BeginUpdateWork();
        Surface.SetWorkStep(downloading);
        Surface.OperationRunning = true;
        Surface.SetUpdateResult("updating", downloading);
        string launcherBefore = LauncherStamp();
        string updatesDir = p.PathIn("build", "updates");
        string partial = Path.Combine(updatesDir, rel.AssetName + ".partial");
        string finalAsset = Path.Combine(updatesDir, rel.AssetName);
        string failure = "";
        bool launcherReplaced = false;
        using (WorksAlone())   // (WindowsChrome.cs)
        try
        {
            await EndShaders();
            Directory.CreateDirectory(updatesDir);
            string? expectedSha = rel.Sha256;
            if (expectedSha == null && !string.IsNullOrEmpty(rel.Sha256Url))
            {
                using var shaReq = new HttpRequestMessage(HttpMethod.Get, rel.Sha256Url);
                shaReq.Headers.UserAgent.ParseAdd("OpenSmash-Launcher/1.0");
                using var shaRes = await Http.SendAsync(shaReq);
                shaRes.EnsureSuccessStatusCode();
                expectedSha = ParseSha256Digest(await shaRes.Content.ReadAsStringAsync());
                if (expectedSha == null)
                    throw new InvalidOperationException($"Checksum file for {rel.AssetName} did not contain a valid SHA-256 digest.");
            }
            if (expectedSha == null)
                throw new InvalidOperationException($"Release {rel.Tag} provides no SHA-256 checksum for {rel.AssetName}.");
            using (var req = new HttpRequestMessage(HttpMethod.Get, rel.DownloadUrl))
            {
                req.Headers.UserAgent.ParseAdd("OpenSmash-Launcher/1.0");
                using var headerCts = new CancellationTokenSource(TimeSpan.FromSeconds(60));
                using var res = await DownloadHttp.SendAsync(req, HttpCompletionOption.ResponseHeadersRead, headerCts.Token);
                res.EnsureSuccessStatusCode();
                long totalBytes = res.Content.Headers.ContentLength ?? 0;
                await using var input = await res.Content.ReadAsStreamAsync();
                await using var output = File.Create(partial);
                using var hasher = IncrementalHash.CreateHash(HashAlgorithmName.SHA256);
                byte[] buf = new byte[131072];
                long received = 0;
                int lastPct = -1;
                while (true)
                {
                    using var readCts = new CancellationTokenSource(TimeSpan.FromSeconds(60));
                    int read = await input.ReadAsync(buf, readCts.Token);
                    if (read == 0) break;
                    await output.WriteAsync(buf.AsMemory(0, read));
                    hasher.AppendData(buf, 0, read);
                    received += read;
                    if (totalBytes > 0)
                    {
                        int pct = (int)Math.Clamp(received * 100 / totalBytes, 0, 100);
                        if (pct != lastPct)
                        {
                            lastPct = pct;
                            Surface.SetWorkStep(downloading, pct / 100f);
                        }
                    }
                }
                string actualSha = Convert.ToHexString(hasher.GetHashAndReset()).ToLowerInvariant();
                if (expectedSha != null && !actualSha.Equals(expectedSha, StringComparison.OrdinalIgnoreCase))
                    throw new InvalidOperationException($"Checksum mismatch for {rel.AssetName} (expected {expectedSha[..12]}..., got {actualSha[..12]}...).");
            }
            File.Move(partial, finalAsset, overwrite: true);

            string installing = UiLocale.Format("Installing OpenSmash {0}", rel.Tag);
            Surface.SetWorkStep(installing);
            Surface.SetUpdateResult("updating", installing);
            if (p.Platform == DesktopPlatform.Linux && finalAsset.EndsWith(".AppImage", StringComparison.OrdinalIgnoreCase))
            {
                if (!OperatingSystem.IsWindows())
                    File.SetUnixFileMode(finalAsset, UnixFileMode.UserRead | UnixFileMode.UserWrite | UnixFileMode.UserExecute
                        | UnixFileMode.GroupRead | UnixFileMode.GroupExecute | UnixFileMode.OtherRead | UnixFileMode.OtherExecute);
                var applyCmd = new Command(finalAsset, ["--update-only"], p.Root)
                {
                    Environment = new Dictionary<string, string>
                    {
                        ["APPIMAGE_EXTRACT_AND_RUN"] = "1",
                        ["OPENSMASH_HOME"] = p.Root,
                    }
                };
                await RunUpdateStep(applyCmd, "binary_update.log");
                // If the launcher was started from an AppImage file on disk, update that AppImage in place too
                // so re-launching it later won't downgrade ~/.local/share/OpenSmash back to the old bundle.
                TryReplaceHostAppImage(finalAsset);
            }
            else if (finalAsset.EndsWith(".zip", StringComparison.OrdinalIgnoreCase))
            {
                await Task.Run(() => ApplyDragoonZip(finalAsset, p.Root));
            }
            else
            {
                throw new InvalidOperationException($"Unsupported binary release format: {rel.AssetName}");
            }
            try { File.Delete(finalAsset); } catch (IOException) { }

            var afterMeta = ReadShippedMeta(p);
            if (rel.Tag.Length > 0 && !afterMeta.Tag.Equals(rel.Tag, StringComparison.OrdinalIgnoreCase))
            {
                string got = afterMeta.Tag.Length > 0 ? afterMeta.Tag : "(missing tag)";
                throw new InvalidOperationException(
                    $"Update package ran, but the installed version is still {got} instead of {rel.Tag}.");
            }

            // (the game's own program needs nothing: the runtime reads it as it starts. Plugins were prepared for the old one)
            string exefs = p.PathIn("dump", "exefs");
            if (Directory.Exists(exefs) && p.HasPreparedPlugins)
            {
                int stale = await ProcessRunner.Run(new Command(p.Python, ["-c",
                    "import sys; sys.path.insert(0, 'tools'); import dragoon; sys.exit(0 if dragoon.for_another_program('.') else 1)"], p.Root),
                    _ => { }, CancellationToken.None);
                if (stale == 0)
                {
                    Surface.SetWorkStep("Updating plugins");
                    await RunUpdateStep(new Command(p.Python, [p.PathIn("tools", "dragoon.py"), exefs,
                        "--out", p.PathIn("dump", "modules"), "--nro", p.PathIn("dump", "nro")], p.Root), "dragoon_update.log");
                }
            }
            launcherReplaced = LauncherStamp() != launcherBefore;
            _dragoonRelease = null;
        }
        catch (Exception error)
        {
            failure = error is HttpRequestException or OperationCanceledException ? UpdateSays(error) : error.Message;
            Updater.Log(p.Root, "update: " + error.Message);
            try { if (File.Exists(partial)) File.Delete(partial); } catch (IOException) { }
        }
        finally
        {
            _updateBusy = false;
            Surface.OperationRunning = false;
            Surface.InvalidateVisual();
        }
        if (_closed) return;
        if (failure.Length > 0)
        {
            failure = StepSays(failure);
            _updateStatus = "error";
            Surface.SetUpdateResult("error", "Update did not finish: " + failure);
            Surface.Alert("Update did not finish", failure + "\n\n" + UiLocale.Text("Your save, mods and settings were kept."));
            return;
        }
        if (!_closed)
        {
            if (launcherReplaced && TryRestartUpdatedLauncher(p)) return;
            var installed = ReadShippedMeta(p);
            string shown = installed.Tag.Length > 0 ? installed.Tag : rel.Tag;
            _updateStatus = "uptodate";
            _dragoonCheckedAtUtc = DateTime.UtcNow;
            Surface.SetUpdateResult("uptodate", "OpenSmash is up to date.", shown, rel.Tag, 0);
            Surface.SetProject(p);
            Surface.Alert("OpenSmash updated", launcherReplaced
                ? "Your game files, settings and save were kept. Close the launcher and open it again to use the new one."
                : "Your game files, settings and save were kept.");
        }
    }

    // A single-file .NET launcher re-opens its executable by path for lazy assembly loads (e.g. HarfBuzzSharp
    // when opening Host / Join); once an update replaces that file on disk, staying in the old process can fail
    // with FileNotFoundException, so start the updated launcher and close this window immediately.
    bool TryRestartUpdatedLauncher(Project p)
    {
        string launcher = p.PathIn(p.Platform == DesktopPlatform.Windows ? "OpenSmash.Avalonia.exe" : "OpenSmash-Launcher");
        if (!File.Exists(launcher)) return false;
        try
        {
            var info = new Command(launcher, ["--project", p.Root, "--handoff"], p.Root).StartInfo();   // (it waits for this one to close: WindowsStart.cs)
            info.UseShellExecute = false;
            using var started = Process.Start(info);
            if (started == null) return false;
            Close();
            return true;
        }
        catch (Exception)
        {
            return false;
        }
    }

    static void TryReplaceHostAppImage(string newAppImage)
    {
        string? host = Environment.GetEnvironmentVariable("APPIMAGE");
        if (string.IsNullOrWhiteSpace(host) || !File.Exists(host)) return;
        string? tmp = null;
        try
        {
            string fullHost = Path.GetFullPath(host);
            if (fullHost.Equals(Path.GetFullPath(newAppImage), StringComparison.Ordinal)) return;
            tmp = fullHost + ".upd";
            File.Copy(newAppImage, tmp, overwrite: true);
            if (!OperatingSystem.IsWindows())
                File.SetUnixFileMode(tmp, UnixFileMode.UserRead | UnixFileMode.UserWrite | UnixFileMode.UserExecute
                    | UnixFileMode.GroupRead | UnixFileMode.GroupExecute | UnixFileMode.OtherRead | UnixFileMode.OtherExecute);
            File.Move(tmp, fullHost, overwrite: true);
        }
        catch (Exception)
        {
            // Read-only location or external mount: ~/.local/share/OpenSmash is still updated.
            try { if (tmp != null && File.Exists(tmp)) File.Delete(tmp); } catch (Exception) { }
        }
    }

    internal static void ApplyDragoonZip(string zipPath, string root)
    {
        string[] keepDirs = ["save", "mods", "config", "dump", "reports", "screenshots", "album", "captures"];
        var keepConfigs = new HashSet<string>(Project.ConfigNames.Concat(["netplay_address.txt", "online_ticket.txt"]), StringComparer.OrdinalIgnoreCase);
        string manifestPath = Path.Combine(root, "build", "dragoon_files.txt");
        var previous = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        if (File.Exists(manifestPath))
        {
            foreach (string line in File.ReadLines(manifestPath))
            {
                string norm = line.Trim().Replace('\\', '/');
                if (norm.Length > 0 && !norm.StartsWith('/') && !norm.Split('/').Contains("..")) previous.Add(norm);
            }
        }
        var written = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        using var archive = ZipFile.OpenRead(zipPath);
        string? prefix = null;
        var entries = archive.Entries.Where(e => !string.IsNullOrEmpty(e.Name)).ToList();
        if (entries.Count > 0)
        {
            string first = entries[0].FullName.Replace('\\', '/');
            int slash = first.IndexOf('/');
            if (slash > 0)
            {
                string cand = first[..(slash + 1)];
                if (entries.All(e => e.FullName.Replace('\\', '/').StartsWith(cand, StringComparison.Ordinal))) prefix = cand;
            }
        }
        foreach (var entry in entries)
        {
            string rel = entry.FullName.Replace('\\', '/');
            if (prefix != null) rel = rel[prefix.Length..];
            if (string.IsNullOrEmpty(rel) || rel.StartsWith('/') || rel.Split('/').Contains("..")) continue;
            string top = rel.Split('/')[0];
            if (keepDirs.Any(k => k.Equals(top, StringComparison.OrdinalIgnoreCase))) continue;
            string dest = Path.Combine(root, rel.Replace('/', Path.DirectorySeparatorChar));
            if (!rel.Contains('/') && keepConfigs.Contains(top) && File.Exists(dest))
            {
                written.Add(rel);
                continue;
            }
            Directory.CreateDirectory(Path.GetDirectoryName(dest)!);
            string tmp = dest + ".upd";
            try
            {
                entry.ExtractToFile(tmp, overwrite: true);
            }
            catch
            {
                try { if (File.Exists(tmp)) File.Delete(tmp); } catch (Exception) { }
                throw;
            }
            try
            {
                File.Move(tmp, dest, overwrite: true);
            }
            catch (Exception error) when (error is IOException or UnauthorizedAccessException)
            {
                // On Windows a running executable cannot be overwritten in place, but can be renamed aside.
                // Use a unique .old name so an earlier still-locked .old file cannot fail the update.
                string old = dest + "." + Environment.ProcessId + ".old";
                if (File.Exists(old)) old = dest + "." + Guid.NewGuid().ToString("N")[..8] + ".old";
                File.Move(dest, old, overwrite: true);
                try
                {
                    File.Move(tmp, dest, overwrite: true);
                }
                catch
                {
                    try { if (!File.Exists(dest) && File.Exists(old)) File.Move(old, dest, overwrite: true); } catch (Exception) { }
                    try { if (File.Exists(tmp)) File.Delete(tmp); } catch (Exception) { }
                    throw;
                }
            }
            written.Add(rel);
        }
        foreach (string gone in previous)
        {
            if (written.Contains(gone)) continue;
            string top = gone.Split('/')[0];
            if (keepDirs.Any(k => k.Equals(top, StringComparison.OrdinalIgnoreCase))) continue;
            if (!gone.Contains('/') && keepConfigs.Contains(top)) continue;
            string path = Path.Combine(root, gone.Replace('/', Path.DirectorySeparatorChar));
            try { if (File.Exists(path)) File.Delete(path); } catch (Exception) { }
        }
        Directory.CreateDirectory(Path.GetDirectoryName(manifestPath)!);
        string manifestTmp = manifestPath + ".upd";
        File.WriteAllLines(manifestTmp, written.OrderBy(s => s, StringComparer.OrdinalIgnoreCase));
        File.Move(manifestTmp, manifestPath, overwrite: true);
    }
}
