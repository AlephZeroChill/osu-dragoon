// SPDX-License-Identifier: GPL-3.0-or-later
// Native C# HDR manager for Dragoon (ports tools/hdr.py, tools/hdr_menu.py, tools/hdr_queue.py,
// and Dragoon's Skyline plugin/mod list management — zero Python required).
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Net;
using System.Net.Http;
using System.Net.Http.Headers;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;

namespace OpenSmash.Core.Hdr
{
    public sealed record HdrAsset(string Name, string Url, long Size, string Sha256, string From = null, HdrAsset Deletions = null);
    public sealed record HdrPin(string Version, string Page, HdrAsset Package, List<HdrAsset> Deltas);

    public static class HdrManager
    {
        public static readonly string[] Mods = { "hdr", "hdr-assets", "hdr-stages" };
        public const string MotionMod = HdrMotion.Folder;
        public const string SharesMod = ".hdr-shares";
        public static readonly string[] StagePlugins = { "libstage_config.nro", "libstage_alts.nro" };
        public static readonly string[] HdrPlugins = { "arcropolis", "nro_hook", "smashline", "stage_alts", "stage_config" };
        const string PluginDir = "atmosphere/contents/01006A800016E000/romfs/skyline/plugins/";
        static readonly string[] PluginDirs = { PluginDir, "skyline/plugins/" };
        static readonly string[] SdPrefixes = { "ultimate/stage-alts/" };
        const long InstalledSize = 3_300_000_000L;
        const string JournalFile = "replace.json";
        const string OldSuffix = ".hdr-old";

        // hdr_menu.py constants
        static readonly string[] MenuScriptRel = { "hdr", "ui", "script", "menu", "main", "main_menu_layer_online.lua" };
        static readonly string[] MenuLayoutRel = { "hdr-assets", "ui", "layout", "menu", "main_menu", "main_menu", "layout.arc" };
        const string MenuMark = "-- OpenSmash: HDR's online Smash starts Quickplay (tools/hdr_menu.py)\n";
        const string OldMenuMark = "-- OpenSmash: Quickplay in HDR's online pop-up (tools/hdr_menu.py)\n";
        static readonly byte[] OldLayoutPart = Encoding.ASCII.GetBytes("blyt/online_top_btn3_09.bflyt");
        static readonly (string Old, string New)[] ScriptEdits =
        {
            ("self.button_table[button.ONLINE_MELEE_ROOM] = {\n        parts = \"set_parts_btn_00\",\n        sequence = SEQUENCE_ONLINE_MELEE_ROOM\n    }",
             "self.button_table[button.ONLINE_MELEE_ROOM] = {\n        parts = \"set_parts_btn_00\",\n        sequence = SEQUENCE_ONLINE_MELEE_ANYONE\n    }"),
            ("self.footer_table[button.ONLINE_MELEE_ROOM] = {\n        label = \"mnu_onl_mel_top_help_room\"\n    }",
             "self.footer_table[button.ONLINE_MELEE_ROOM] = {\n        label = \"mnu_onl_mel_top_help_any\"\n    }"),
        };

        // hdr_queue.py constants
        const string OfficialLobbyHost = "eu.lobby.opensmashultimate.com:39421";
        const string HdrProtocol = "2";

        static readonly HttpClient Http = MakeClient();
        static HttpClient MakeClient()
        {
            var c = new HttpClient { Timeout = Timeout.InfiniteTimeSpan };
            c.DefaultRequestHeaders.UserAgent.ParseAdd("OpenSmash mod manager");
            return c;
        }

        public static string HdrDir(string root) => Path.Combine(root, "dump", "hdr");
        public static string JournalPath(string root) => Path.Combine(HdrDir(root), JournalFile);

        public static HdrPin LoadPin(string root)
        {
            string path = Path.Combine(root, "tools", "hdr_pin.json");
            try
            {
                using var doc = JsonDocument.Parse(File.ReadAllText(path, Encoding.UTF8));
                var r = doc.RootElement;
                string ver = r.GetProperty("version").GetString() ?? "";
                string page = r.TryGetProperty("page", out var pg) ? pg.GetString() : null;
                var pkg = ParseAsset(r.GetProperty("package"), "switch-package.zip");
                if (ver.Length == 0 || pkg.Url.Length == 0 || pkg.Size <= 0 || pkg.Sha256.Length != 64)
                    throw new InvalidOperationException("version, package url, size and sha256 are needed");
                var deltas = new List<HdrAsset>();
                if (r.TryGetProperty("deltas", out var dl) && dl.ValueKind == JsonValueKind.Array)
                {
                    foreach (var d in dl.EnumerateArray())
                    {
                        var del = d.TryGetProperty("deletions", out var g) && g.ValueKind == JsonValueKind.Object ? ParseAsset(g, "deletions.json") : null;
                        deltas.Add(ParseAsset(d, "delta.zip", d.TryGetProperty("from", out var fr) ? fr.GetString() : null, del));
                    }
                }
                return new HdrPin(ver, page, pkg, deltas);
            }
            catch (Exception e)
            {
                throw new InvalidOperationException($"OpenSmash's HDR version file (tools/hdr_pin.json) isn't readable ({e.Message}): update OpenSmash", e);
            }
        }

        static HdrAsset ParseAsset(JsonElement el, string defaultName, string from = null, HdrAsset deletions = null)
        {
            string name = el.TryGetProperty("name", out var n) ? n.GetString() ?? defaultName : defaultName;
            string url = el.TryGetProperty("url", out var u) ? u.GetString() ?? "" : "";
            long size = el.TryGetProperty("size", out var s) && s.TryGetInt64(out long sv) ? sv : 0;
            string sha = el.TryGetProperty("sha256", out var h) ? h.GetString() ?? "" : "";
            return new HdrAsset(name, url, size, sha, from, deletions);
        }

        public static string InstalledVersion(string root)
        {
            try
            {
                string recPath = Path.Combine(HdrDir(root), "installed.json");
                if (!File.Exists(recPath)) return null;
                if (!Mods.All(m => Directory.Exists(Path.Combine(root, "mods", m)))) return null;
                using var doc = JsonDocument.Parse(File.ReadAllText(recPath, Encoding.UTF8));
                return doc.RootElement.TryGetProperty("version", out var v) ? v.GetString() : null;
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException or JsonException) { return null; }
        }

        public static List<string> OwnMods(string root)
        {
            var list = new List<string>(Mods);
            if (Directory.Exists(Path.Combine(root, "mods", MotionMod))) list.Add(MotionMod);
            return list;
        }

        static int[] VersionKey(string v) => Regex.Matches(v ?? "", @"\d+").Take(4).Select(m => int.TryParse(m.Value, out int n) ? n : 0).ToArray();
        static bool SameVersion(string a, string b)
        {
            int[] ka = VersionKey(a), kb = VersionKey(b);
            return ka.Length > 0 && ka.SequenceEqual(kb);
        }

        // ---- Journal & Recovery (exact compatibility with tools/hdr.py replace.json) ----

        static bool PidAlive(int pid)
        {
            if (pid <= 0) return false;
            if (pid == Environment.ProcessId) return true;
            try
            {
                using var proc = Process.GetProcessById(pid);
                return !proc.HasExited;
            }
            catch { return false; }
        }

        static void WriteJsonAtomic(string path, JsonNode node)
        {
            Directory.CreateDirectory(Path.GetDirectoryName(path)!);
            string tmp = path + ".tmp";
            using (var fs = File.Create(tmp))
            using (var w = new Utf8JsonWriter(fs, new JsonWriterOptions { Indented = true }))
            {
                node.WriteTo(w);
            }
            File.Move(tmp, path, overwrite: true);
        }

        static void WriteTextAtomic(string path, string content)
        {
            Directory.CreateDirectory(Path.GetDirectoryName(path)!);
            string tmp = path + ".tmp";
            File.WriteAllText(tmp, content, new UTF8Encoding(false));
            File.Move(tmp, path, overwrite: true);
        }

        static void RenameWithRetry(string src, string dst, int tries = 10)
        {
            for (int i = 0; i < tries; i++)
            {
                try
                {
                    if (File.Exists(src)) File.Move(src, dst, overwrite: true);
                    else Directory.Move(src, dst);
                    return;
                }
                catch (Exception e) when (i < tries - 1 && (e is IOException or UnauthorizedAccessException))
                {
                    Thread.Sleep(300 * (i + 1));
                }
            }
        }

        static void DeleteDirQuiet(string path)
        {
            if (!Directory.Exists(path)) return;
            try { Directory.Delete(path, true); }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
        }

        public static bool Recover(string root, Action<string> log = null)
        {
            string jpath = JournalPath(root);
            if (!File.Exists(jpath)) return false;
            JsonObject journal;
            try { journal = JsonNode.Parse(File.ReadAllText(jpath, Encoding.UTF8)) as JsonObject; }
            catch { File.Delete(jpath); return false; }
            if (journal == null) { File.Delete(jpath); return false; }
            int pid = journal["pid"]?.GetValue<int>() ?? 0;
            if (pid != Environment.ProcessId && PidAlive(pid)) return false;
            string phase = journal["phase"]?.GetValue<string>();
            if (phase is not ("swap" or "finish" or "delta")) { File.Delete(jpath); return false; }

            if (phase == "finish")
            {
                log?.Invoke("HDR's replace was stopped after its folders were in: finishing it");
                journal["pid"] = Environment.ProcessId;
                WriteJsonAtomic(jpath, journal);
                FinishPlace(root, journal, log);
                return true;
            }
            if (phase == "delta")
            {
                log?.Invoke("HDR's update was stopped while its files were written: the whole release is needed again");
                string recPath = Path.Combine(HdrDir(root), "installed.json");
                JsonObject rec;
                try { rec = File.Exists(recPath) ? JsonNode.Parse(File.ReadAllText(recPath, Encoding.UTF8)) as JsonObject ?? new JsonObject() : new JsonObject(); }
                catch { rec = new JsonObject(); }
                rec["version"] = "incomplete";
                rec.Remove("pin");
                WriteJsonAtomic(recPath, rec);
                File.Delete(jpath);
                return true;
            }

            log?.Invoke("HDR's replace was stopped half way: the HDR from before put back");
            if (journal["items"] is JsonArray items)
            {
                for (int i = items.Count - 1; i >= 0; i--)
                {
                    if (items[i] is not JsonObject it) continue;
                    string dst = it["dst"]?.GetValue<string>() ?? "";
                    string old = dst + OldSuffix;
                    bool had = it["had"]?.GetValue<bool>() ?? false;
                    if (had)
                    {
                        if (Directory.Exists(old) || File.Exists(old))
                        {
                            DeleteDirQuiet(dst);
                            if (File.Exists(dst)) File.Delete(dst);
                            RenameWithRetry(old, dst);
                        }
                    }
                    else
                    {
                        DeleteDirQuiet(dst);
                        if (File.Exists(dst)) File.Delete(dst);
                    }
                }
            }
            string stage = journal["stage"]?.GetValue<string>();
            if (!string.IsNullOrEmpty(stage)) DeleteDirQuiet(stage);
            File.Delete(jpath);
            return true;
        }

        // ---- Download & Unpack ----

        static void CheckFreeSpace(string folder, long needBytes, string what)
        {
            try
            {
                var drive = new DriveInfo(Path.GetPathRoot(Path.GetFullPath(folder))!);
                if (drive.AvailableFreeSpace < needBytes)
                    throw new InvalidOperationException($"not enough disk space for {what}: it needs about {needBytes / (double)(1L << 30):F1} GB, {drive.AvailableFreeSpace / (double)(1L << 30):F1} GB is free");
            }
            catch (InvalidOperationException) { throw; }
            catch { }
        }

        public static async Task FetchAssetAsync(HdrAsset asset, string target, Action<double> progress, Action<string> log, CancellationToken ct, bool zipOnly = true, HttpClient http = null)
        {
            if (string.IsNullOrEmpty(asset.Url) || string.IsNullOrEmpty(asset.Sha256))
                throw new InvalidOperationException("OpenSmash's HDR version file names no download or checksum: update OpenSmash");
            var client = http ?? Http;
            const int tries = 6;
            bool came = false;   // (something arrived in this run: a connection that drops is worth waiting for, one that isn't there is not)
            for (int attempt = 1; attempt <= tries; attempt++)
            {
                ct.ThrowIfCancellationRequested();
                long have = File.Exists(target) ? new FileInfo(target).Length : 0;
                IncrementalHash streamSha = null;
                if (asset.Size <= 0 || have < asset.Size)
                {
                    try
                    {
                        using var req = new HttpRequestMessage(HttpMethod.Get, asset.Url);
                        if (have > 0) req.Headers.Range = new RangeHeaderValue(have, null);
                        using var resp = await client.SendAsync(req, HttpCompletionOption.ResponseHeadersRead, ct).ConfigureAwait(false);
                        if (resp.StatusCode == HttpStatusCode.RequestedRangeNotSatisfiable && have > 0)
                        {
                            // Already complete; verify below
                        }
                        else
                        {
                            if (!resp.IsSuccessStatusCode)
                                throw new InvalidOperationException($"HDR didn't download (GitHub said {(int)resp.StatusCode} {resp.ReasonPhrase}): try again later");
                            bool resumed = have > 0 && resp.StatusCode == HttpStatusCode.PartialContent;
                            long done = resumed ? have : 0;
                            if (!resumed) streamSha = IncrementalHash.CreateHash(HashAlgorithmName.SHA256);
                            using var netStream = await resp.Content.ReadAsStreamAsync(ct).ConfigureAwait(false);
                            using var fs = new FileStream(target, resumed ? FileMode.Append : FileMode.Create, FileAccess.Write, FileShare.None, 1 << 18, useAsync: true);
                            byte[] buf = new byte[1 << 20];
                            int n;
                            while ((n = await netStream.ReadAsync(buf, ct).ConfigureAwait(false)) > 0)
                            {
                                await fs.WriteAsync(buf.AsMemory(0, n), ct).ConfigureAwait(false);
                                streamSha?.AppendData(buf, 0, n);
                                done += n;
                                came = true;
                                if (asset.Size > 0) progress?.Invoke(0.9 * done / asset.Size);
                            }
                        }
                    }
                    catch (OperationCanceledException) { streamSha?.Dispose(); throw; }
                    catch (InvalidOperationException) { streamSha?.Dispose(); throw; }
                    catch (Exception e)
                    {
                        streamSha?.Dispose();
                        if (attempt == tries || !came && attempt == 2)
                            throw new InvalidOperationException($"HDR didn't download ({e.Message}): try again - it carries on from where it stopped", e);
                        log?.Invoke($"the download stopped ({e.Message}); trying again ({attempt + 1} of {tries})");
                        await Task.Delay(3000 * attempt, ct).ConfigureAwait(false);
                        continue;
                    }
                }

                long got = File.Exists(target) ? new FileInfo(target).Length : 0;
                bool ok = asset.Size <= 0 || got == asset.Size;
                if (ok)
                {
                    string hex;
                    if (streamSha != null)
                    {
                        hex = Convert.ToHexString(streamSha.GetHashAndReset()).ToLowerInvariant();
                        streamSha.Dispose();
                    }
                    else
                    {
                        log?.Invoke("checking the download (SHA-256)");
                        using var fs = File.OpenRead(target);
                        hex = Convert.ToHexString(await SHA256.HashDataAsync(fs, ct).ConfigureAwait(false)).ToLowerInvariant();
                    }
                    ok = hex.Equals(asset.Sha256, StringComparison.OrdinalIgnoreCase);
                }
                else streamSha?.Dispose();

                if (ok && (!zipOnly || IsZipFile(target))) return;
                if (File.Exists(target)) File.Delete(target);
                if (attempt == tries)
                    throw new InvalidOperationException("HDR's download isn't the release OpenSmash checked (its size or checksum differs): try again later");
                log?.Invoke("the download isn't whole or isn't the one pinned; downloading it again");
            }
        }

        static bool IsZipFile(string path)
        {
            try { using var z = ZipFile.OpenRead(path); return true; }
            catch { return false; }
        }

        static bool WantedMember(string name)
        {
            if (Mods.Any(m => name.StartsWith($"ultimate/mods/{m}/", StringComparison.Ordinal))) return true;
            if (SdPrefixes.Any(p => name.StartsWith(p, StringComparison.Ordinal))) return true;
            foreach (string d in PluginDirs)
            {
                if (!name.StartsWith(d, StringComparison.Ordinal)) continue;
                string file = name[d.Length..];
                if (StagePlugins.Contains(file, StringComparer.Ordinal) || StdPlugins.All.ContainsKey(file)) return true;
            }
            return false;
        }

        static string Unpack(string root, string zipPath, Action<double> progress, CancellationToken ct)
        {
            string stage = Path.Combine(HdrDir(root), "new");
            DeleteDirQuiet(stage);
            Directory.CreateDirectory(stage);
            using var zip = ZipFile.OpenRead(zipPath);
            var wanted = zip.Entries.Where(e => !e.FullName.EndsWith('/') && WantedMember(e.FullName)).ToList();
            long total = Math.Max(1, wanted.Sum(e => e.Length));
            long done = 0;
            foreach (var e in wanted)
            {
                ct.ThrowIfCancellationRequested();
                string rel = e.FullName.Replace('\\', '/');
                if (rel.StartsWith('/') || rel.Split('/').Contains("..")) continue;
                string dest = Path.Combine(stage, rel.Replace('/', Path.DirectorySeparatorChar));
                Directory.CreateDirectory(Path.GetDirectoryName(dest)!);
                e.ExtractToFile(dest, overwrite: true);
                done += e.Length;
                progress?.Invoke(0.9 + 0.1 * done / total);
            }
            return stage;
        }

        static List<(string Src, string Dst)> SwapItems(string root, string stage)
        {
            var items = new List<(string, string)>();
            foreach (string m in Mods)
            {
                string src = Path.Combine(stage, "ultimate", "mods", m);
                if (!Directory.Exists(src)) throw new InvalidOperationException($"HDR's package has no {m} folder: not the layout OpenSmash knows");
                items.Add((src, Path.Combine(root, "mods", m)));
            }
            foreach (string p in SdPrefixes)
            {
                string rel = p.Trim('/').Replace('/', Path.DirectorySeparatorChar);
                string src = Path.Combine(stage, rel);
                if (!Directory.Exists(src)) throw new InvalidOperationException($"HDR's package has no {p}: not the layout OpenSmash knows");
                items.Add((src, Path.Combine(root, "dump", "skyline", "sd", rel)));
            }
            string foundPlugDir = null;
            foreach (string d in PluginDirs)
            {
                string cand = Path.Combine(stage, d.Trim('/').Replace('/', Path.DirectorySeparatorChar));
                if (StagePlugins.All(p => File.Exists(Path.Combine(cand, p)))) { foundPlugDir = cand; break; }
            }
            if (foundPlugDir == null)
                throw new InvalidOperationException("HDR's package has no " + string.Join(" or ", StagePlugins) + ": not the layout OpenSmash knows");
            items.Add((foundPlugDir, Path.Combine(HdrDir(root), "plugins")));
            return items;
        }

        static void Place(string root, string stage, JsonObject record, Action<string> log)
        {
            Recover(root, log);
            var modsState = LoadModsState(root);
            bool wasOn = InstalledVersion(root) != null && Mods.All(m => IsModEnabled(modsState, m));
            var items = SwapItems(root, stage);
            var jItems = new JsonArray();
            foreach (var (src, dst) in items)
            {
                DeleteDirQuiet(dst + OldSuffix);
                jItems.Add(new JsonObject { ["src"] = src, ["dst"] = dst, ["had"] = Directory.Exists(dst) || File.Exists(dst) });
            }
            var journal = new JsonObject
            {
                ["phase"] = "swap",
                ["record"] = record.DeepClone(),
                ["was_on"] = wasOn,
                ["stage"] = stage,
                ["items"] = jItems,
                ["pid"] = Environment.ProcessId,
            };
            WriteJsonAtomic(JournalPath(root), journal);
            log?.Invoke("replacing HDR's folders");
            foreach (JsonObject it in jItems)
            {
                string src = it["src"].GetValue<string>(), dst = it["dst"].GetValue<string>();
                if (it["had"].GetValue<bool>()) RenameWithRetry(dst, dst + OldSuffix);
                Directory.CreateDirectory(Path.GetDirectoryName(dst)!);
                RenameWithRetry(src, dst);
            }
            journal["phase"] = "finish";
            WriteJsonAtomic(JournalPath(root), journal);
            FinishPlace(root, journal, log);
        }

        static void FinishPlace(string root, JsonObject journal, Action<string> log)
        {
            if (journal["items"] is JsonArray items)
                foreach (JsonObject it in items)
                    DeleteDirQuiet((it["dst"]?.GetValue<string>() ?? "") + OldSuffix);
            string stage = journal["stage"]?.GetValue<string>();
            if (!string.IsNullOrEmpty(stage)) DeleteDirQuiet(stage);

            string keep = Path.Combine(HdrDir(root), "plugins");
            NewerStandard(root, keep, log);
            WriteJsonAtomic(Path.Combine(HdrDir(root), "installed.json"), journal["record"]!.DeepClone());
            InvalidateHdrShaders(root);
            QuickplayApply(root, log);
            SetOn(root, journal["was_on"]?.GetValue<bool>() ?? false, log);
            if (File.Exists(JournalPath(root))) File.Delete(JournalPath(root));
        }

        static void InvalidateHdrShaders(string root)
        {
            string cache = Path.Combine(root, "dump", "shadercache");
            string marker = Path.Combine(cache, "complete.txt");
            try
            {
                if (File.Exists(marker))
                {
                    var lines = File.ReadAllLines(marker);
                    var kept = lines.Where(l => !l.StartsWith("hdr ", StringComparison.Ordinal)).ToArray();
                    if (kept.Length != lines.Length)
                        WriteTextAtomic(marker, kept.Length > 0 ? string.Join("\n", kept) + "\n" : "");
                }
            }
            catch (IOException) { }
            try
            {
                string pipeDone = Path.Combine(cache, "vulkan_pipelines.done");
                if (File.Exists(pipeDone)) File.Delete(pipeDone);
            }
            catch (IOException) { }
        }

        // ---- Standard plugins & version checks (newer_standard / stage_plugins) ----

        static readonly IReadOnlyDictionary<string, string[]> VersionMarks = new Dictionary<string, string[]>(StringComparer.OrdinalIgnoreCase)
        {
            ["libarcropolis.nro"] = new[] { "arcropolis" },
            ["libsmashline_plugin.nro"] = new[] { "smashline" },
            ["libnro_hook.nro"] = new[] { "nro_hook", "nro-hook", "nro hook" },
        };

        static int[] NroVersion(byte[] data, string name)
        {
            if (!VersionMarks.TryGetValue(name, out var marks)) return Array.Empty<int>();
            string text = Encoding.Latin1.GetString(data);
            int[] best = Array.Empty<int>();
            foreach (string mark in marks)
            {
                var re = new Regex(Regex.Escape(mark) + @"[ _\-/:]{0,3}v?(\d{1,3})\.(\d{1,3})\.(\d{1,3})(?![\d.])", RegexOptions.IgnoreCase);
                foreach (Match m in re.Matches(text))
                {
                    var cur = new[] { int.Parse(m.Groups[1].Value), int.Parse(m.Groups[2].Value), int.Parse(m.Groups[3].Value) };
                    if (CompareVer(cur, best) > 0) best = cur;
                }
            }
            return best;
        }

        static int CompareVer(int[] a, int[] b)
        {
            int n = Math.Min(a.Length, b.Length);
            for (int i = 0; i < n; i++) if (a[i] != b[i]) return a[i].CompareTo(b[i]);
            return a.Length.CompareTo(b.Length);
        }

        static bool NewerStandard(string root, string keep, Action<string> log)
        {
            string std = StdPlugins.Folder(root);
            bool put = false;
            foreach (string name in StdPlugins.All.Keys.OrderBy(k => k, StringComparer.Ordinal))
            {
                string theirs = Path.Combine(keep, name);
                if (!File.Exists(theirs)) continue;
                string ours = Path.Combine(std, name);
                byte[] data = File.ReadAllBytes(theirs);
                byte[] mine = File.Exists(ours) ? File.ReadAllBytes(ours) : Array.Empty<byte>();
                if (data.AsSpan().SequenceEqual(mine))
                {
                    log?.Invoke($"HDR's {name}: the same as OpenSmash's");
                    continue;
                }
                int[] newer = NroVersion(data, name);
                int[] older = mine.Length > 0 ? NroVersion(mine, name) : Array.Empty<int>();
                if (older.Length == 0) older = VersionKey(StdPlugins.All[name].Version).Take(3).ToArray();
                bool isNewer = newer.Length > 0 && older.Length > 0 && CompareVer(newer, older) > 0;
                if ((mine.Length > 0 || !name.Equals("libnro_hook.nro", StringComparison.OrdinalIgnoreCase)) && !isNewer)
                    continue;

                string backup = Path.Combine(HdrDir(root), "replaced");
                if (mine.Length > 0 && !File.Exists(Path.Combine(backup, name)))
                {
                    Directory.CreateDirectory(backup);
                    File.Copy(ours, Path.Combine(backup, name));
                }
                Directory.CreateDirectory(std);
                File.Copy(theirs, ours, overwrite: true);
                put = true;
            }
            foreach (string name in StdPlugins.All.Keys)
            {
                string p = Path.Combine(keep, name);
                if (File.Exists(p)) File.Delete(p);
            }
            return put;
        }

        public static bool CopyStagePlugins(string root)
        {
            string std = StdPlugins.Folder(root);
            Directory.CreateDirectory(std);
            bool copied = false;
            foreach (string p in StagePlugins)
            {
                string src = Path.Combine(HdrDir(root), "plugins", p);
                if (!File.Exists(src)) continue;
                string dst = Path.Combine(std, p);
                byte[] want = File.ReadAllBytes(src);
                bool same = File.Exists(dst) && File.ReadAllBytes(dst).AsSpan().SequenceEqual(want);
                if (!same) { File.WriteAllBytes(dst, want); copied = true; }
            }
            return copied;
        }

        // ---- Quickplay menu patch (tools/hdr_menu.py) ----

        public static bool QuickplayWanted(string root)
        {
            string p = Path.Combine(HdrDir(root), "quickplay.txt");
            if (!File.Exists(p)) return true;
            try { return !File.ReadAllText(p, Encoding.UTF8).Trim().Equals("off", StringComparison.OrdinalIgnoreCase); }
            catch (IOException) { return true; }
        }

        public static bool QuickplayApply(string root, Action<string> log = null)
        {
            if (!QuickplayWanted(root)) return false;
            string modsDir = Path.Combine(root, "mods");
            string keep = Path.Combine(HdrDir(root), "menu_original");
            bool changed = false;

            string lay = Path.Combine(modsDir, Path.Combine(MenuLayoutRel));
            string layKeep = Path.Combine(keep, "layout.arc");
            if (File.Exists(lay) && File.Exists(layKeep))
            {
                byte[] head = new byte[1 << 16];
                using var fs = File.OpenRead(lay);
                int n = fs.Read(head, 0, head.Length);
                if (head.AsSpan(0, n).IndexOf(OldLayoutPart) >= 0)
                {
                    File.Copy(layKeep, lay, overwrite: true);
                    File.Delete(layKeep);
                    changed = true;
                }
            }

            string lua = Path.Combine(modsDir, Path.Combine(MenuScriptRel));
            if (!File.Exists(lua)) return changed;
            try
            {
                string text = File.ReadAllText(lua, Encoding.UTF8).Replace("\r\n", "\n");
                bool fresh = true;
                if (text.StartsWith(OldMenuMark, StringComparison.Ordinal))
                {
                    string orig = Path.Combine(keep, "main_menu_layer_online.lua");
                    if (File.Exists(orig)) { text = File.ReadAllText(orig, Encoding.UTF8).Replace("\r\n", "\n"); fresh = false; }
                }
                if (text.StartsWith(MenuMark, StringComparison.Ordinal)) return changed;
                string patched = text;
                foreach (var (oldS, newS) in ScriptEdits)
                {
                    int first = patched.IndexOf(oldS, StringComparison.Ordinal);
                    if (first < 0 || patched.IndexOf(oldS, first + 1, StringComparison.Ordinal) >= 0)
                        throw new InvalidOperationException("main_menu_layer_online.lua: not HDR's");
                    patched = patched.Replace(oldS, newS, StringComparison.Ordinal);
                }
                Directory.CreateDirectory(keep);
                if (fresh) File.Copy(lua, Path.Combine(keep, "main_menu_layer_online.lua"), overwrite: true);
                WriteTextAtomic(lua, MenuMark + patched);
                log?.Invoke("HDR's online pop-up: Smash starts Quickplay (HDR players only)");
                return true;
            }
            catch (Exception e)
            {
                log?.Invoke($"HDR's online pop-up left as HDR made it (no Quickplay): {e.Message}");
                return changed;
            }
        }

        // ---- HDR Queue & Netplay Protocol (tools/hdr_queue.py) ----

        static string ConfigFile(string root, string name)
        {
            string folder = Path.Combine(root, "config");
            string inFolder = Path.Combine(folder, name);
            if (!File.Exists(Path.Combine(folder, "version.ini")) || (name == "online_server.txt" && !File.Exists(inFolder)))
                return Path.Combine(root, name);
            return inFolder;
        }

        static (List<string> Lines, int At) ReadSettingLines(string path)
        {
            if (!File.Exists(path)) return (null, -1);
            var lines = File.ReadAllText(path, Encoding.UTF8).TrimStart('\uFEFF').Replace("\r\n", "\n").Split('\n').ToList();
            if (lines.Count > 0 && lines[^1] == "") lines.RemoveAt(lines.Count - 1);
            for (int i = 0; i < lines.Count; i++)
            {
                string t = lines[i].Trim();
                if (t.Length > 0 && !t.StartsWith('#')) return (lines, i);
            }
            return (lines, -1);
        }

        static void WriteSettingLine(string path, List<string> lines, int at, string value)
        {
            if (at >= 0) lines[at] = value;
            else lines.Add(value);
            WriteTextAtomic(path, string.Join("\n", lines) + "\n");
        }

        static string FirstWord(string path)
        {
            var (lines, at) = ReadSettingLines(path);
            if (lines == null || at < 0) return "";
            var parts = lines[at].Trim().Split(new[] { ' ', '\t' }, StringSplitOptions.RemoveEmptyEntries);
            return parts.Length > 0 ? parts[0] : "";
        }

        public static void QueueEnter(string root, Action<string> log = null)
        {
            string path = ConfigFile(root, "online_server.txt");
            var (lines, at) = ReadSettingLines(path);
            string region = HdrQueue.Region(root);
            string code = HdrQueue.CodeOf(region);
            string want = OfficialLobbyHost + " " + code;
            string markPath = Path.Combine(HdrDir(root), "queue.json");
            JsonObject mark = null;
            try { if (File.Exists(markPath)) mark = JsonNode.Parse(File.ReadAllText(markPath, Encoding.UTF8)) as JsonObject; }
            catch { }
            string markSet = mark?["set"]?.GetValue<string>();

            if (lines == null || at < 0)
            {
                var m = new JsonObject { ["before"] = "auto", ["set"] = want };
                if (lines == null) m["created"] = true;
                WriteJsonAtomic(markPath, m);
                WriteSettingLine(path, lines ?? new List<string>(), at, want);
                log?.Invoke($"HDR Quickplay: the HDR queue (lobby code {code}, {HdrQueue.LabelOf(region)})");
            }
            else
            {
                string line = lines[at].Trim();
                string[] words = line.Split(new[] { ' ', '\t' }, StringSplitOptions.RemoveEmptyEntries);
                if (mark != null && markSet == line)
                {
                    if (line != want)
                    {
                        WriteSettingLine(path, lines, at, want);
                        mark["set"] = want;
                        WriteJsonAtomic(markPath, mark);
                    }
                }
                else if (words.Length == 1 && OfficialLobby.Means(words[0]))
                {
                    WriteJsonAtomic(markPath, new JsonObject { ["before"] = lines[at], ["set"] = want });
                    WriteSettingLine(path, lines, at, want);
                    log?.Invoke($"HDR Quickplay: the HDR queue (lobby code {code}, {HdrQueue.LabelOf(region)})");
                }
                else if (mark != null && File.Exists(markPath))
                {
                    File.Delete(markPath);
                }
            }
        }

        public static bool QueueLeave(string root, Action<string> log = null)
        {
            string markPath = Path.Combine(HdrDir(root), "queue.json");
            if (!File.Exists(markPath)) return false;
            JsonObject mark = null;
            try { mark = JsonNode.Parse(File.ReadAllText(markPath, Encoding.UTF8)) as JsonObject; }
            catch { }
            if (mark == null || mark["set"]?.GetValue<string>() is not string markSet) { File.Delete(markPath); return false; }

            string path = ConfigFile(root, "online_server.txt");
            var (lines, at) = ReadSettingLines(path);
            bool back = false;
            if (lines != null && at >= 0 && lines[at].Trim() == markSet)
            {
                string before = mark["before"]?.GetValue<string>();
                bool created = mark["created"]?.GetValue<bool>() ?? false;
                if (created && lines.Count(l => !string.IsNullOrWhiteSpace(l)) == 1) File.Delete(path);
                else WriteSettingLine(path, lines, at, !string.IsNullOrWhiteSpace(before) ? before : "auto");
                back = true;
                log?.Invoke("HDR Quickplay: the lobby from before HDR again (no HDR queue code)");
            }
            File.Delete(markPath);
            return back;
        }

        public static bool ProtocolEnter(string root, Action<string> log = null)
        {
            string path = ConfigFile(root, "online_protocol.txt");
            string word = FirstWord(path);
            if (!File.Exists(path) || word == HdrProtocol) return false;
            string before;
            try { before = File.ReadAllText(path, Encoding.UTF8).TrimStart('\uFEFF'); }
            catch (IOException) { return false; }
            string mark = Path.Combine(HdrDir(root), "protocol.json");
            if (!File.Exists(mark)) WriteJsonAtomic(mark, new JsonObject { ["path"] = path, ["before"] = before });
            WriteTextAtomic(path, HdrProtocol + "\n");
            log?.Invoke($"HDR: netplay version 2 for HDR's queue (was {word})");
            return true;
        }

        public static bool ProtocolLeave(string root, Action<string> log = null)
        {
            string mark = Path.Combine(HdrDir(root), "protocol.json");
            if (!File.Exists(mark)) return false;
            JsonObject saved = null;
            try { saved = JsonNode.Parse(File.ReadAllText(mark, Encoding.UTF8)) as JsonObject; }
            catch { }
            bool back = false;
            string path = saved?["path"]?.GetValue<string>();
            string before = saved?["before"]?.GetValue<string>();
            if (!string.IsNullOrEmpty(path) && before != null && FirstWord(path) == HdrProtocol)
            {
                WriteTextAtomic(path, before);
                back = true;
                log?.Invoke("HDR: the netplay version from before HDR again");
            }
            File.Delete(mark);
            return back;
        }

        // ---- mods.json & Skyline lists ----

        static string ModsJsonPath(string root) => Path.Combine(root, "mods", "mods.json");

        static JsonObject LoadModsState(string root)
        {
            string path = ModsJsonPath(root);
            JsonObject state = null;
            try { if (File.Exists(path)) state = JsonNode.Parse(File.ReadAllText(path, Encoding.UTF8)) as JsonObject; }
            catch { }
            state ??= new JsonObject();
            if (state["mods"] is not JsonObject) state["mods"] = new JsonObject();
            if (state["order"] is not JsonArray) state["order"] = new JsonArray();

            var modsObj = (JsonObject)state["mods"]!;
            var order = (JsonArray)state["order"]!;
            string modsDir = Path.Combine(root, "mods");
            var existing = new HashSet<string>(StringComparer.Ordinal);
            if (Directory.Exists(modsDir))
            {
                foreach (string d in Directory.GetDirectories(modsDir))
                {
                    string name = Path.GetFileName(d);
                    if (name.StartsWith('.') || name.EndsWith(OldSuffix, StringComparison.Ordinal) || name.EndsWith(".new", StringComparison.Ordinal))
                        continue;
                    existing.Add(name);
                    if (!modsObj.ContainsKey(name))
                    {
                        modsObj[name] = new JsonObject { ["enabled"] = false };
                        if (!order.Any(x => x?.GetValue<string>() == name)) order.Add(name);
                    }
                }
            }
            foreach (string key in modsObj.Select(kv => kv.Key).ToList())
                if (!existing.Contains(key)) modsObj.Remove(key);
            for (int i = order.Count - 1; i >= 0; i--)
                if (order[i]?.GetValue<string>() is not string s || !existing.Contains(s)) order.RemoveAt(i);
            foreach (string key in existing.OrderBy(k => k, StringComparer.Ordinal))
                if (!order.Any(x => x?.GetValue<string>() == key)) order.Add(key);

            return state;
        }

        static void SaveModsState(string root, JsonObject state) => WriteJsonAtomic(ModsJsonPath(root), state);

        static bool IsModEnabled(JsonObject state, string name)
            => state["mods"] is JsonObject m && m[name] is JsonObject entry && (entry["enabled"]?.GetValue<bool>() ?? false);

        static List<string> EnabledOrder(JsonObject state)
        {
            var list = new List<string>();
            if (state["order"] is not JsonArray order) return list;
            foreach (var n in order)
            {
                string name = n?.GetValue<string>();
                if (!string.IsNullOrEmpty(name) && IsModEnabled(state, name)) list.Add(name);
            }
            return list;
        }

        static bool SetOn(string root, bool on, Action<string> log)
        {
            if (on && InstalledVersion(root) == null) throw new InvalidOperationException("HDR isn't downloaded");
            if (on && !HdrMotion.Current(root, Mods)) HdrMotion.Bake(root, Mods, log);
            var state = LoadModsState(root);
            var own = OwnMods(root);
            var modsObj = (JsonObject)state["mods"]!;
            foreach (string m in own)
            {
                if (modsObj[m] is JsonObject entry)
                {
                    entry["enabled"] = on;
                    entry["title"] ??= m == MotionMod ? "HewDraw Remix (motion lists)" : "HewDraw Remix";
                }
            }
            var newOrder = new JsonArray();
            foreach (string m in own) if (modsObj.ContainsKey(m)) newOrder.Add(m);
            foreach (var n in (JsonArray)state["order"]!)
            {
                string s = n?.GetValue<string>();
                if (!string.IsNullOrEmpty(s) && !own.Any(x => x == s)) newOrder.Add(s);
            }
            state["order"] = newOrder;
            if (on) state["hdr_in_play"] = true; else state.Remove("hdr_in_play");
            SaveModsState(root, state);
            if (InstalledVersion(root) != null) CopyStagePlugins(root);
            return true;
        }

        static bool BakeMotionIfNeeded(string root, Action<string> log, bool force = false)
        {
            if (InstalledVersion(root) == null) return false;
            if (!force && HdrMotion.Current(root, Mods)) return false;
            log?.Invoke("applying HDR's motion patches to the game's motion lists");
            HdrMotion.Bake(root, Mods, log);
            var state = LoadModsState(root);
            var modsObj = (JsonObject)state["mods"]!;
            bool on = Mods.All(m => IsModEnabled(state, m));
            if (modsObj[MotionMod] is JsonObject entry)
            {
                entry["enabled"] = on;
                entry["title"] ??= "HewDraw Remix (motion lists)";
            }
            var own = OwnMods(root);
            var newOrder = new JsonArray();
            foreach (string m in own) if (modsObj.ContainsKey(m)) newOrder.Add(m);
            foreach (var n in (JsonArray)state["order"]!)
            {
                string s = n?.GetValue<string>();
                if (!string.IsNullOrEmpty(s) && !own.Any(x => x == s)) newOrder.Add(s);
            }
            state["order"] = newOrder;
            SaveModsState(root, state);
            return true;
        }

        static string NormalizePluginName(string fileName)
        {
            string stem = Path.GetFileNameWithoutExtension(fileName);
            if (stem.StartsWith("lib", StringComparison.OrdinalIgnoreCase)) stem = stem[3..];
            if (stem.EndsWith("_plugin", StringComparison.OrdinalIgnoreCase)) stem = stem[..^7];
            var sb = new StringBuilder(stem.Length);
            foreach (char ch in stem) sb.Append(char.IsLetterOrDigit(ch) || ch == '_' ? char.ToLowerInvariant(ch) : '_');
            return sb.ToString();
        }

        // ---- Plugins the player turned off (dump/skyline/skip.txt, as tools/skyline.py and tools/hdr.py) ----

        static HashSet<string> Names(string path)
        {
            try { return File.ReadAllLines(path, Encoding.UTF8).Select(l => l.Split('#')[0].Trim()).Where(l => l.Length > 0).ToHashSet(StringComparer.Ordinal); }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return new HashSet<string>(StringComparer.Ordinal); }
        }
        static HashSet<string> SkipList(string root) => Names(Path.Combine(root, "dump", "skyline", "skip.txt"));
        static string TurnedOnPath(string root) => Path.Combine(HdrDir(root), "plugins_on.txt");
        static bool Skipped(HashSet<string> skip, string name, string file) => skip.Contains(name) || skip.Contains("../skyline/plugins/" + file);

        /// <summary>The plugins HDR needs that the player turned off and did not turn on for HDR (tools/hdr.py turned_off).</summary>
        public static List<string> TurnedOff(string root)
        {
            HashSet<string> skip = SkipList(root), on = Names(TurnedOnPath(root));
            return StdPlugins.HdrRequired.Where(f => !on.Contains(StdPlugins.All[f].ModuleName) && Skipped(skip, StdPlugins.All[f].ModuleName, f))
                .Select(f => StdPlugins.All[f].ModuleName).ToList();
        }

        /// <summary>The player's yes: those run in HDR mode, and stay off in every other start (tools/hdr.py turn_on).</summary>
        public static void TurnOn(string root, Action<string> log = null)
        {
            var off = TurnedOff(root);
            if (off.Count == 0) return;
            WriteTextAtomic(TurnedOnPath(root), string.Join("\n", Names(TurnedOnPath(root)).Union(off).OrderBy(n => n, StringComparer.Ordinal)) + "\n");
            log?.Invoke("turned on for HDR: " + string.Join(", ", off));
        }

        /// <summary>Writes dump/skyline/{mods_all.txt,mods.txt,plugins_all.txt,plugins.txt} and dump/mods/applied.json
        /// directly in C# so Dragoon boots straight from raw skyline/plugins/*.nro and mods/*/plugin.nro.</summary>
        public static void WriteSkylineLists(string root, JsonObject state, Action<string> log = null)
        {
            string skyDir = Path.Combine(root, "dump", "skyline");
            Directory.CreateDirectory(skyDir);
            bool hdrInstalled = InstalledVersion(root) != null;
            bool hdrMode = state["hdr_only"] is JsonObject;
            bool hdrInPlay = (state["hdr_in_play"]?.GetValue<bool>() ?? false) && !hdrMode;
            var own = hdrInstalled ? OwnMods(root) : new List<string>();
            var hdrRootSet = new HashSet<string>(own, StringComparer.Ordinal) { SharesMod };

            // 1. Collect visible mod folders (mods_all.txt / mods.txt)
            var enabled = EnabledOrder(state);
            var allMods = new List<string>();
            string modsAllPath = Path.Combine(skyDir, "mods_all.txt");
            if (File.Exists(modsAllPath))
            {
                foreach (string ln in File.ReadAllLines(modsAllPath))
                {
                    string t = ln.Trim();
                    if (t.Length == 0) continue;
                    string top = t.Split('/')[0];
                    if (hdrRootSet.Contains(top)) continue;
                    if (Directory.Exists(Path.Combine(root, "mods", t.Replace('/', Path.DirectorySeparatorChar))) && enabled.Contains(top))
                        allMods.Add(t);
                }
            }
            // Add any enabled non-HDR mods not already present
            foreach (string m in enabled)
            {
                if (hdrRootSet.Contains(m)) continue;
                if (!allMods.Any(x => x.Split('/')[0] == m) && Directory.Exists(Path.Combine(root, "mods", m)))
                    allMods.Add(m);
            }
            // Prepend HDR folders (and .hdr-shares if present)
            var combined = new List<string>();
            foreach (string h in own) combined.Add(h);
            if (hdrInstalled && Directory.Exists(Path.Combine(root, "mods", SharesMod))) combined.Add(SharesMod);
            combined.AddRange(allMods);

            WriteTextAtomic(modsAllPath, string.Join("\n", combined) + (combined.Count > 0 ? "\n" : ""));
            List<string> activeMods;
            if (!hdrInstalled) activeMods = combined.Where(r => !hdrRootSet.Contains(r.Split('/')[0])).ToList();
            else if (hdrMode) activeMods = combined.Where(r => hdrRootSet.Contains(r.Split('/')[0])).ToList();
            else if (hdrInPlay) activeMods = combined;
            else activeMods = combined.Where(r => !hdrRootSet.Contains(r.Split('/')[0])).ToList();
            WriteTextAtomic(Path.Combine(skyDir, "mods.txt"), string.Join("\n", activeMods) + (activeMods.Count > 0 ? "\n" : ""));

            // 2. Collect standard plugins + any non-ARCropolis plugins from skyline/plugins/
            string stdDir = StdPlugins.Folder(root);
            var allPlugs = new List<(string Name, string Owner)>();
            HashSet<string> skip = SkipList(root), forHdr = Names(TurnedOnPath(root)), off = new(StringComparer.Ordinal);
            if (Directory.Exists(stdDir))
            {
                foreach (string f in Directory.GetFiles(stdDir, "*.nro").OrderBy(x => Path.GetFileName(x), StringComparer.Ordinal))
                {
                    string fn = Path.GetFileName(f);
                    string modName = StdPlugins.All.TryGetValue(fn, out var spec) ? spec.ModuleName : NormalizePluginName(fn);
                    if (allPlugs.Any(p => p.Name == modName)) continue;
                    if (Skipped(skip, modName, fn))
                    {
                        if (!forHdr.Contains(modName)) continue;   // (dump/skyline/skip.txt)
                        off.Add(modName);
                    }
                    allPlugs.Add((modName, "(standard) " + fn));
                }
            }
            // Preserve any non-standard plugin entries from existing plugins_all.txt
            string plugsAllPath = Path.Combine(skyDir, "plugins_all.txt");
            if (File.Exists(plugsAllPath))
            {
                foreach (string ln in File.ReadAllLines(plugsAllPath))
                {
                    string[] cols = ln.Split('\t');
                    if (cols.Length >= 2 && !cols[1].StartsWith("(standard) ", StringComparison.Ordinal))
                    {
                        string n = cols[0].Trim(), owner = cols[1].Trim();
                        if (n.Length > 0 && !allPlugs.Any(p => p.Name == n)) allPlugs.Add((n, owner));
                    }
                }
            }
            WriteTextAtomic(plugsAllPath, string.Join("\n", allPlugs.Select(p => $"{p.Name}\t{p.Owner}")) + (allPlugs.Count > 0 ? "\n" : ""));

            var allowedHdr = new HashSet<string>(HdrPlugins, StringComparer.Ordinal);
            string extraPath = Path.Combine(HdrDir(root), "plugins_extra.txt");
            if (File.Exists(extraPath))
            {
                foreach (string ln in File.ReadAllLines(extraPath))
                {
                    string w = ln.Split('#')[0].Trim();
                    if (w.Length > 0) allowedHdr.Add(w);
                }
            }
            bool dropStage = hdrInstalled && !hdrMode && !hdrInPlay;
            var activePlugs = new List<string>();
            foreach (var (name, owner) in allPlugs)
            {
                if (dropStage && (name == "stage_alts" || name == "stage_config")) continue;
                if (!hdrMode && off.Contains(name)) continue;   // (on for HDR alone)
                if (hdrMode && !allowedHdr.Contains(name) && !hdrRootSet.Contains(owner)) continue;
                activePlugs.Add(name);
            }
            WriteTextAtomic(Path.Combine(skyDir, "plugins.txt"), string.Join("\n", activePlugs) + (activePlugs.Count > 0 ? "\n" : ""));
            File.Delete(Path.Combine(skyDir, "plugins_vanilla.txt"));   // (the list is no longer Vanilla's: tools/skyline.py write_list)

            // 3. Write dump/mods/applied.json (read by runtime/net_relay.c for online mod matching)
            var onlineMods = hdrMode ? own : enabled;
            var applied = new JsonObject
            {
                ["mods"] = new JsonArray(onlineMods.Select(m => JsonValue.Create(m)).ToArray()),
                ["files"] = 0,
                ["skipped"] = new JsonObject(),
                ["arcropolis"] = true,
            };
            WriteJsonAtomic(Path.Combine(root, "dump", "mods", "applied.json"), applied);

            // 4. Remove stale pre-built plugin .module.bin / .reloc.bin / modules.txt so Dragoon loads raw .nro files directly
            CleanLegacyPluginModules(root);

            // 5. Keep ARCropolis workspace in sync
            if (hdrInstalled)
            {
                var hdrVisible = combined.Where(r => hdrRootSet.Contains(r.Split('/')[0])).ToList();
                ArcWorkspace.Prepare(root, hdrVisible, combined, hdrInPlay, log);
            }
        }

        public static void CleanLegacyPluginModules(string root)
        {
            string modDir = Path.Combine(root, "dump", "modules");
            string listPath = Path.Combine(modDir, "modules.txt");
            if (!File.Exists(listPath)) return;
            try
            {
                foreach (string raw in File.ReadAllLines(listPath))
                {
                    string name = raw.Trim();
                    if (name.Length == 0 || name is "main" or "subsdk0" or "sdk") continue;
                    foreach (string ext in new[] { ".module.bin", ".reloc.bin" })
                    {
                        string p = Path.Combine(modDir, name + ext);
                        if (File.Exists(p)) try { File.Delete(p); } catch (IOException) { }
                    }
                }
                File.Delete(listPath);
            }
            catch (IOException) { }
        }

        // ---- High-level async operations (called directly by MainWindow.Hdr.cs on Dragoon) ----

        public static async Task DownloadAsync(string root, Action<int> progress, Action<string> log, CancellationToken ct, HttpClient http = null)
        {
            var pin = LoadPin(root);
            Directory.CreateDirectory(HdrDir(root));
            Recover(root, log);
            string safeVer = Regex.Replace(pin.Version, @"[^\w.-]", "_");
            string target = Path.Combine(HdrDir(root), $"switch-package-{safeVer}.zip");
            long have = File.Exists(target) ? new FileInfo(target).Length : 0;
            CheckFreeSpace(HdrDir(root), Math.Max(0, pin.Package.Size - have) + InstalledSize + (1L << 30), "HDR");

            log?.Invoke($"downloading HewDraw Remix {pin.Version} ({pin.Package.Size / (double)(1L << 30):F1} GB)");
            await FetchAssetAsync(pin.Package, target, f => progress?.Invoke((int)Math.Clamp(f * 92, 0, 92)), log, ct, zipOnly: true, http: http).ConfigureAwait(false);
            log?.Invoke("unpacking");
            string stage = Unpack(root, target, f => progress?.Invoke((int)Math.Clamp(f * 92, 0, 92)), ct);
            var rec = new JsonObject
            {
                ["version"] = pin.Version,
                ["sha256"] = pin.Package.Sha256,
                ["pin"] = pin.Package.Sha256,
                ["when"] = DateTime.Now.ToString("yyyy-MM-dd HH:mm"),
            };
            if (!string.IsNullOrEmpty(pin.Page)) rec["page"] = pin.Page;
            Place(root, stage, rec, log);
            if (File.Exists(target)) File.Delete(target);

            progress?.Invoke(94);
            BakeMotionIfNeeded(root, log);
            CopyStagePlugins(root);
            progress?.Invoke(96);
            await StdPlugins.EnsureAsync(root, StdPlugins.HdrRequired, log, ct, http).ConfigureAwait(false);
            WriteSkylineLists(root, LoadModsState(root), log);
            progress?.Invoke(100);
            log?.Invoke($"HewDraw Remix {pin.Version} installed");
        }

        public static async Task UpdateAsync(string root, Action<int> progress, Action<string> log, CancellationToken ct, HttpClient http = null)
        {
            var pin = LoadPin(root);
            Recover(root, log);
            string have = InstalledVersion(root);
            if (have == null) { await DownloadAsync(root, progress, log, ct, http).ConfigureAwait(false); return; }

            bool differs = !SameVersion(have, pin.Version);
            try
            {
                using var doc = JsonDocument.Parse(File.ReadAllText(Path.Combine(HdrDir(root), "installed.json"), Encoding.UTF8));
                if (doc.RootElement.TryGetProperty("pin", out var p) && p.GetString() is string was && !was.Equals(pin.Package.Sha256, StringComparison.OrdinalIgnoreCase))
                    differs = true;
            }
            catch { }
            if (!differs)
            {
                await StdPlugins.EnsureAsync(root, StdPlugins.HdrRequired, log, ct, http).ConfigureAwait(false);
                CopyStagePlugins(root);
                BakeMotionIfNeeded(root, log);
                WriteSkylineLists(root, LoadModsState(root), log);
                progress?.Invoke(100);
                return;
            }

            var delta = pin.Deltas.FirstOrDefault(d => !string.IsNullOrEmpty(d.Url) && SameVersion(d.From, have));
            var asset = delta ?? pin.Package;
            long need = asset.Size + (delta == null ? InstalledSize : asset.Size * 3) + (1L << 30);
            CheckFreeSpace(HdrDir(root), need, "HDR's update");

            string safeVer = Regex.Replace(pin.Version, @"[^\w.-]", "_");
            string target = Path.Combine(HdrDir(root), $"update-{safeVer}.zip");
            log?.Invoke($"updating HewDraw Remix {have} -> {pin.Version}");
            await FetchAssetAsync(asset, target, f => progress?.Invoke((int)Math.Clamp(f * 92, 0, 92)), log, ct, zipOnly: true, http: http).ConfigureAwait(false);

            var deletedTexts = new List<string>();
            if (delta?.Deletions is { } gone && !string.IsNullOrEmpty(gone.Url))
            {
                string delFile = target + ".deletions";
                await FetchAssetAsync(gone, delFile, null, log, ct, zipOnly: false, http: http).ConfigureAwait(false);
                deletedTexts.Add(File.ReadAllText(delFile, Encoding.UTF8));
                File.Delete(delFile);
            }

            var rec = new JsonObject
            {
                ["version"] = pin.Version,
                ["updated"] = DateTime.Now.ToString("yyyy-MM-dd HH:mm"),
                ["from"] = asset.Name,
                ["sha256"] = asset.Sha256,
                ["pin"] = pin.Package.Sha256,
            };
            if (!string.IsNullOrEmpty(pin.Page)) rec["page"] = pin.Page;

            if (delta != null)
            {
                WriteJsonAtomic(JournalPath(root), new JsonObject { ["phase"] = "delta", ["pid"] = Environment.ProcessId });
                ApplyDelta(root, target, deletedTexts, log, f => progress?.Invoke((int)Math.Clamp(f * 92, 0, 92)), ct);
                WriteJsonAtomic(Path.Combine(HdrDir(root), "installed.json"), rec);
                InvalidateHdrShaders(root);
                if (File.Exists(JournalPath(root))) File.Delete(JournalPath(root));
            }
            else
            {
                string stage = Unpack(root, target, f => progress?.Invoke((int)Math.Clamp(f * 92, 0, 92)), ct);
                Place(root, stage, rec, log);
            }
            if (File.Exists(target)) File.Delete(target);

            progress?.Invoke(94);
            BakeMotionIfNeeded(root, log);
            QuickplayApply(root, log);
            CopyStagePlugins(root);
            progress?.Invoke(96);
            await StdPlugins.EnsureAsync(root, StdPlugins.HdrRequired, log, ct, http).ConfigureAwait(false);
            WriteSkylineLists(root, LoadModsState(root), log);
            progress?.Invoke(100);
            log?.Invoke($"HewDraw Remix {pin.Version} installed");
        }

        static readonly Regex DeletionsNameRe = new(@"(^|/)[\w.-]*delet[\w.-]*\.(json|txt)$", RegexOptions.IgnoreCase | RegexOptions.Compiled);

        static string PackagePath(string name)
        {
            name = name.Replace('\\', '/');
            foreach (string top in new[] { "ultimate/", "atmosphere/", "skyline/" })
                if (name.StartsWith(top, StringComparison.Ordinal)) return name;
            foreach (string top in new[] { "/ultimate/", "/atmosphere/", "/skyline/" })
            {
                int i = name.IndexOf(top, StringComparison.Ordinal);
                if (i >= 0 && name.IndexOf('/', 0, i) < 0) return name[(i + 1)..];
            }
            return null;
        }

        static string Destination(string root, string rel, string keep)
        {
            foreach (string m in Mods)
            {
                string pref = $"ultimate/mods/{m}/";
                if (rel.StartsWith(pref, StringComparison.Ordinal))
                    return Path.Combine(root, "mods", m, rel[pref.Length..].Replace('/', Path.DirectorySeparatorChar));
            }
            foreach (string p in SdPrefixes)
                if (rel.StartsWith(p, StringComparison.Ordinal))
                    return Path.Combine(root, "dump", "skyline", "sd", rel.Replace('/', Path.DirectorySeparatorChar));
            foreach (string d in PluginDirs)
            {
                if (!rel.StartsWith(d, StringComparison.Ordinal)) continue;
                string f = rel[d.Length..];
                if (StagePlugins.Contains(f, StringComparer.Ordinal) || StdPlugins.All.ContainsKey(f))
                    return Path.Combine(keep, f);
            }
            return null;
        }

        static List<string> ParseDeletionPaths(string text)
        {
            var outList = new List<string>();
            try
            {
                using var doc = JsonDocument.Parse(text);
                void Walk(JsonElement el)
                {
                    if (el.ValueKind == JsonValueKind.String) outList.Add(el.GetString() ?? "");
                    else if (el.ValueKind == JsonValueKind.Array) foreach (var x in el.EnumerateArray()) Walk(x);
                    else if (el.ValueKind == JsonValueKind.Object) foreach (var p in el.EnumerateObject()) Walk(p.Value);
                }
                Walk(doc.RootElement);
                return outList;
            }
            catch (JsonException)
            {
                return text.Split('\n').Select(l => l.Trim()).Where(l => l.Length > 0).ToList();
            }
        }

        static void ApplyDelta(string root, string zipPath, List<string> extraDeleted, Action<string> log, Action<double> progress, CancellationToken ct)
        {
            string keep = Path.Combine(HdrDir(root), "plugins");
            string incoming = Path.Combine(HdrDir(root), "incoming-plugins");
            DeleteDirQuiet(incoming);
            Directory.CreateDirectory(incoming);
            using var zip = ZipFile.OpenRead(zipPath);
            var items = new List<(ZipArchiveEntry Entry, string Dest)>();
            var delEntries = new List<ZipArchiveEntry>();
            foreach (var e in zip.Entries)
            {
                if (e.FullName.EndsWith('/')) continue;
                string norm = e.FullName.Replace('\\', '/');
                if (DeletionsNameRe.IsMatch(norm)) { delEntries.Add(e); continue; }
                string rel = PackagePath(norm);
                if (rel == null || rel.Split('/').Contains("..")) continue;
                string dest = Destination(root, rel, incoming);
                if (dest != null) items.Add((e, dest));
            }
            if (items.Count == 0 && delEntries.Count == 0 && extraDeleted.Count == 0)
                throw new InvalidOperationException("HDR's update has none of HDR's files: not the layout OpenSmash knows");

            long total = Math.Max(1, items.Sum(x => x.Entry.Length));
            long done = 0;
            foreach (var (e, dest) in items)
            {
                ct.ThrowIfCancellationRequested();
                Directory.CreateDirectory(Path.GetDirectoryName(dest)!);
                string tmp = dest + ".new";
                e.ExtractToFile(tmp, overwrite: true);
                File.Move(tmp, dest, overwrite: true);
                done += e.Length;
                progress?.Invoke(0.9 + 0.1 * done / total);
            }
            int gone = 0;
            var allDel = new List<string>(extraDeleted);
            foreach (var de in delEntries)
            {
                using var sr = new StreamReader(de.Open(), Encoding.UTF8);
                allDel.Add(sr.ReadToEnd());
            }
            foreach (string text in allDel)
            {
                foreach (string p in ParseDeletionPaths(text))
                {
                    string np = p.Trim().Replace('\\', '/');
                    int k = np.IndexOf("ultimate/", StringComparison.Ordinal);
                    string rel = k >= 0 ? np[k..] : (np.TrimStart('/').StartsWith("mods/", StringComparison.Ordinal) ? "ultimate/" + np.TrimStart('/') : PackagePath(np.TrimStart('/')));
                    if (rel == null || rel.Split('/').Contains("..")) continue;
                    string dest = Destination(root, rel, incoming);
                    if (dest != null && !dest.StartsWith(incoming, StringComparison.Ordinal) && File.Exists(dest))
                    {
                        File.Delete(dest);
                        gone++;
                    }
                }
            }
            Directory.CreateDirectory(keep);
            foreach (string p in StagePlugins)
            {
                string src = Path.Combine(incoming, p);
                if (File.Exists(src)) File.Move(src, Path.Combine(keep, p), overwrite: true);
            }
            NewerStandard(root, incoming, log);
            DeleteDirQuiet(incoming);
            CopyStagePlugins(root);
            log?.Invoke($"{items.Count} of HDR's files updated" + (gone > 0 ? $", {gone} removed" : ""));
        }

        public static async Task SetOnlyAsync(string root, bool on, Action<string> log, CancellationToken ct, HttpClient http = null)
        {
            Recover(root, log);
            var state = LoadModsState(root);
            if (state["hdr_only"] is JsonObject legacy && !(legacy["workspace"]?.GetValue<bool>() ?? false))
            {
                state.Remove("hdr_only");
                if (legacy["enabled"] is JsonObject savedEn && state["mods"] is JsonObject modsObj)
                    foreach (var kv in modsObj)
                        if (kv.Value is JsonObject entry)
                            entry["enabled"] = savedEn[kv.Key]?.GetValue<bool>() ?? false;
                SaveModsState(root, state);
                state = LoadModsState(root);
            }

            if (on)
            {
                if (InstalledVersion(root) == null) throw new InvalidOperationException("HDR isn't installed");
                await StdPlugins.EnsureAsync(root, StdPlugins.HdrRequired, log, ct, http).ConfigureAwait(false);
                BakeMotionIfNeeded(root, log);
                QuickplayApply(root, log);
                if (QuickplayWanted(root)) QueueEnter(root, log); else QueueLeave(root, log);
                CopyStagePlugins(root);
                ProtocolEnter(root, log);

                state = LoadModsState(root);
                var own = OwnMods(root);
                state["hdr_only"] = new JsonObject
                {
                    ["workspace"] = true,
                    ["mods"] = new JsonArray(own.Select(m => JsonValue.Create(m)).ToArray()),
                };
                SaveModsState(root, state);
                WriteSkylineLists(root, state, log);
                ArcWorkspace.Activate(root, true, log);
            }
            else
            {
                if (state["hdr_only"] != null) { state.Remove("hdr_only"); SaveModsState(root, state); }
                if ((state["hdr_in_play"]?.GetValue<bool>() ?? false) && InstalledVersion(root) != null)
                {
                    SetOn(root, false, log);
                    state = LoadModsState(root);
                }
                QueueLeave(root, log);
                ProtocolLeave(root, log);
                WriteSkylineLists(root, state, log);
                ArcWorkspace.Activate(root, false, log);
            }
        }

        public static async Task RemoveAsync(string root, Action<string> log, CancellationToken ct)
        {
            Recover(root, log);
            if (LoadModsState(root)["hdr_only"] != null)
                await SetOnlyAsync(root, false, log, ct).ConfigureAwait(false);
            if (InstalledVersion(root) != null) SetOn(root, false, log);

            foreach (string m in Mods.Append(MotionMod).Append(SharesMod))
                DeleteDirQuiet(Path.Combine(root, "mods", m));
            foreach (string p in SdPrefixes)
                DeleteDirQuiet(Path.Combine(root, "dump", "skyline", "sd", p.Trim('/').Replace('/', Path.DirectorySeparatorChar)));
            string std = StdPlugins.Folder(root);
            foreach (string p in StagePlugins)
            {
                string dest = Path.Combine(std, p);
                if (File.Exists(dest)) File.Delete(dest);
            }
            string replaced = Path.Combine(HdrDir(root), "replaced");
            if (Directory.Exists(replaced))
            {
                foreach (string src in Directory.GetFiles(replaced))
                {
                    string name = Path.GetFileName(src);
                    if (name.Equals("libsmashline_plugin.nro", StringComparison.OrdinalIgnoreCase))
                    {
                        byte[] mark = Encoding.ASCII.GetBytes("smashline_replace_fighter_vtable");
                        if (File.ReadAllBytes(src).AsSpan().IndexOf(mark) < 0) continue;
                    }
                    Directory.CreateDirectory(std);
                    File.Copy(src, Path.Combine(std, name), overwrite: true);
                }
            }
            DeleteDirQuiet(HdrDir(root));
            var state = LoadModsState(root);
            SaveModsState(root, state);
            WriteSkylineLists(root, state, log);
            log?.Invoke("HewDraw Remix removed");
        }
    }
}
