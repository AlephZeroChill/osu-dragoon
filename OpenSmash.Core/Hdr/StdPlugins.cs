// SPDX-License-Identifier: GPL-3.0-or-later
// Standard Skyline plugins (port of tools/std_plugins.py & tools/port_plugin.py):
// fetched directly from their official releases into <tree>/skyline/plugins and checked against pinned SHA-256.
using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Net.Http;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Threading.Tasks;

namespace OpenSmash.Core.Hdr
{
    public sealed record StdPluginSpec(string FileName, string ModuleName, string Version, string Url, string ZipMember, string Sha256, string PortMap);

    public static class StdPlugins
    {
        public static readonly IReadOnlyDictionary<string, StdPluginSpec> All = new Dictionary<string, StdPluginSpec>(StringComparer.OrdinalIgnoreCase)
        {
            ["libone_slot_eff.nro"] = new("libone_slot_eff.nro", "one_slot_eff", "13.0.5 build (2026-09)",
                "https://gamebanana.com/dl/1806494",
                "one_slot_eff_13-0-5/atmosphere/contents/01006A800016E000/romfs/skyline/plugins/libone_slot_eff.nro",
                "ee27ab9735b06b372ae4e6f8cd208bceb42ee488b02bdf3ff1b62b72fa9a0327", null),
            ["libthe_csk_collection.nro"] = new("libthe_csk_collection.nro", "the_csk_collection", "6.0.1",
                "https://gamebanana.com/dl/1884395",
                "atmosphere/contents/01006A800016E000/romfs/skyline/plugins/libthe_csk_collection.nro",
                "6371338d0bf4cd13d2d139f080dcb8d243a5c5927ac85056de6d0d15a04fe68e",
                "the_csk_collection-6.0.1.txt"),
            ["libsmashline_plugin.nro"] = new("libsmashline_plugin.nro", "smashline", "2.0.0",
                "https://github.com/HDR-Development/smashline/releases/download/v2.0.0/libsmashline_plugin.nro",
                null, "d57a437000d13a85192b79941880b4e3b671d0e4a0291951d426f0f6773e6b92", null),
            ["libnro_hook.nro"] = new("libnro_hook.nro", "nro_hook", "0.4.0",
                "https://github.com/ultimate-research/nro-hook-plugin/releases/download/v0.4.0/libnro_hook.nro",
                null, "ca7aec03aee49fea539dcb92569fea5bc5389f77377ba2a30e4d0b7ebd0255e6", null),
            ["libarcropolis.nro"] = new("libarcropolis.nro", "arcropolis", "4.1.1",
                "https://github.com/Raytwo/ARCropolis/releases/download/v4.1.1/release.zip",
                "atmosphere/contents/01006A800016E000/romfs/skyline/plugins/libarcropolis.nro",
                "92171b2f4dbd7afe9361a55922f01de7f46ffae09f05185c1cea4ab79dba9a1c", null),
        };

        /// <summary>Standard plugins that HDR mode requires.</summary>
        public static readonly string[] HdrRequired = { "libarcropolis.nro", "libnro_hook.nro", "libsmashline_plugin.nro" };

        static readonly IReadOnlyDictionary<string, byte[]> RequiredMarks = new Dictionary<string, byte[]>(StringComparer.OrdinalIgnoreCase)
        {
            ["libsmashline_plugin.nro"] = Encoding.ASCII.GetBytes("smashline_replace_fighter_vtable"),
        };

        static readonly HttpClient Http = MakeClient();
        static HttpClient MakeClient()
        {
            var c = new HttpClient { Timeout = TimeSpan.FromSeconds(120) };
            c.DefaultRequestHeaders.UserAgent.ParseAdd("OpenSmash");
            return c;
        }

        public static string Folder(string root) => Path.Combine(root, "skyline", "plugins");

        public static bool IsOutdated(string root, string fileName)
        {
            if (!RequiredMarks.TryGetValue(fileName, out var mark)) return false;
            string path = Path.Combine(Folder(root), fileName);
            if (!File.Exists(path)) return false;
            try { return File.ReadAllBytes(path).AsSpan().IndexOf(mark) < 0; }
            catch (IOException) { return true; }
        }

        // ARCropolis' in-game menu, in its release beside the plugin (tools/std_plugins.py MENU_FILES)
        const string Menu = "ultimate/arcropolis/resources/";
        static readonly string[] MenuFiles = new[] { "config.json", "ui/message/msg_menu.xmsbt" }
            .Concat(new[] { "arcadia", "arcadia_top", "arcadia_config", "arcadia_loglevel", "arcadia_workspace", "arcadia_changelog" }
                .Select(n => $"ui/layout/menu/arcadia/{n}/layout.arc")).Select(n => Menu + n).ToArray();

        static string MenuPath(string root, string member) => Path.Combine(root, "dump", "skyline", "sd", member.Replace('/', Path.DirectorySeparatorChar));

        /// <summary>ARCropolis' menu files that are gone although the plugin is there.</summary>
        public static List<string> MenuFilesMissing(string root) => !File.Exists(Path.Combine(Folder(root), "libarcropolis.nro"))
            ? new List<string>() : MenuFiles.Where(m => !File.Exists(MenuPath(root, m))).ToList();

        /// <summary>The missing ones alone put back; the plugin (HDR's may be a newer one) stays as it is.</summary>
        static async Task FetchMenuFilesAsync(string root, Action<string> log, CancellationToken ct, HttpClient http)
        {
            var missing = MenuFilesMissing(root);
            if (missing.Count == 0) return;
            var spec = All["libarcropolis.nro"];
            using var patience = CancellationTokenSource.CreateLinkedTokenSource(ct);
            patience.CancelAfter(TimeSpan.FromSeconds(60));
            using var zip = new ZipArchive(new MemoryStream(await http.GetByteArrayAsync(spec.Url, patience.Token).ConfigureAwait(false)), ZipArchiveMode.Read);
            using (var plugin = (zip.GetEntry(spec.ZipMember) ?? throw new InvalidDataException("the download has no ARCropolis")).Open())
                if (!Convert.ToHexString(await SHA256.HashDataAsync(plugin, ct).ConfigureAwait(false)).Equals(spec.Sha256, StringComparison.OrdinalIgnoreCase))
                    throw new InvalidDataException("the download isn't the release checked here");
            foreach (string m in missing) if (zip.GetEntry(m) is { } entry) WriteMenuFile(root, m, entry);
            log?.Invoke($"ARCropolis' menu files: {missing.Count} put back");
        }

        static void WriteMenuFile(string root, string member, ZipArchiveEntry entry)
        {
            string path = MenuPath(root, member);
            Directory.CreateDirectory(Path.GetDirectoryName(path)!);
            entry.ExtractToFile(path + ".tmp", overwrite: true);
            File.Move(path + ".tmp", path, overwrite: true);
        }

        public static async Task EnsureAsync(string root, IEnumerable<string> names, Action<string> log, CancellationToken ct, HttpClient http = null)
        {
            string dir = Folder(root);
            Directory.CreateDirectory(dir);
            foreach (string name in names)
            {
                if (!All.TryGetValue(name, out var spec)) continue;
                string dest = Path.Combine(dir, name);
                if (!File.Exists(dest) || IsOutdated(root, name)) await FetchOneAsync(root, spec, log, ct, http ?? Http).ConfigureAwait(false);
                else if (name.Equals("libarcropolis.nro", StringComparison.OrdinalIgnoreCase))
                    try { await FetchMenuFilesAsync(root, log, ct, http ?? Http).ConfigureAwait(false); }
                    catch (Exception e) when (!ct.IsCancellationRequested) { log?.Invoke("ARCropolis' menu files are missing and could not be fetched now: " + e.Message); }   // (HDR runs without them)
            }
        }

        public static async Task FetchOneAsync(string root, StdPluginSpec spec, Action<string> log, CancellationToken ct, HttpClient http = null)
        {
            byte[] raw = await (http ?? Http).GetByteArrayAsync(spec.Url, ct).ConfigureAwait(false);
            byte[] data = raw;
            if (!string.IsNullOrEmpty(spec.ZipMember))
            {
                using var zip = new ZipArchive(new MemoryStream(raw), ZipArchiveMode.Read);
                var entry = zip.GetEntry(spec.ZipMember)
                    ?? throw new InvalidOperationException($"{spec.FileName}: zip does not contain {spec.ZipMember}");
                using var s = entry.Open();
                using var ms = new MemoryStream();
                s.CopyTo(ms);
                data = ms.ToArray();
            }
            string got = Convert.ToHexString(SHA256.HashData(data)).ToLowerInvariant();
            if (!got.Equals(spec.Sha256, StringComparison.OrdinalIgnoreCase))
                throw new InvalidOperationException($"{spec.FileName}: the download isn't the release checked here ({got[..16]}..., expected {spec.Sha256[..16]}...)");

            string ported = "";
            if (!string.IsNullOrEmpty(spec.PortMap))
            {
                string mapPath = Path.Combine(root, "tools", "ports", spec.PortMap);
                if (File.Exists(mapPath))
                {
                    var table = LoadPortMap(mapPath);
                    var (rewritten, count, missing) = PortNro(data, table);
                    if (missing.Count > 0)
                        throw new InvalidOperationException($"{spec.FileName}: the port's addresses aren't all in it");
                    data = rewritten;
                    ported = $", ported to 13.0.5 ({count} addresses)";
                }
            }

            string dir = Folder(root);
            Directory.CreateDirectory(dir);
            string dest = Path.Combine(dir, spec.FileName);
            string tmp = dest + ".tmp";
            File.WriteAllBytes(tmp, data);
            File.Move(tmp, dest, overwrite: true);

            if (spec.FileName.Equals("libarcropolis.nro", StringComparison.OrdinalIgnoreCase))
            {
                using var zip = new ZipArchive(new MemoryStream(raw), ZipArchiveMode.Read);
                foreach (var entry in zip.Entries)
                {
                    if (entry.FullName.StartsWith(Menu, StringComparison.Ordinal) && !entry.FullName.EndsWith('/') && !entry.FullName.Split('/').Contains(".."))
                        WriteMenuFile(root, entry.FullName, entry);
                }
            }
            log?.Invoke($"{spec.FileName} {spec.Version}: fetched{ported}");
        }

        public static Dictionary<ulong, ulong> LoadPortMap(string path)
        {
            var map = new Dictionary<ulong, ulong>();
            foreach (string raw in File.ReadLines(path))
            {
                int hash = raw.IndexOf('#');
                string clean = (hash >= 0 ? raw[..hash] : raw).Trim();
                if (clean.Length == 0) continue;
                string[] parts = clean.Split((char[])null, StringSplitOptions.RemoveEmptyEntries);
                if (parts.Length < 2 || parts[0].Equals("sha256", StringComparison.OrdinalIgnoreCase)) continue;
                ulong oldAddr = ParseHex(parts[0]), newAddr = ParseHex(parts[1]);
                map[oldAddr] = newAddr;
            }
            return map;
        }

        static ulong ParseHex(string s) => ulong.Parse(s.StartsWith("0x", StringComparison.OrdinalIgnoreCase) ? s[2..] : s, NumberStyles.HexNumber, CultureInfo.InvariantCulture);

        public static (byte[] Data, int Count, List<ulong> Missing) PortNro(byte[] input, IReadOnlyDictionary<ulong, ulong> table)
        {
            const uint MOVZ = 0x52800000u, MOVK = 0x72800000u;
            if (input.Length < 0x30 || Encoding.ASCII.GetString(input, 0x10, 4) != "NRO0")
                throw new InvalidOperationException("not an NRO");
            int textOff = (int)BinaryPrimitives.ReadUInt32LittleEndian(input.AsSpan(0x20, 4));
            int textEnd = textOff + (int)BinaryPrimitives.ReadUInt32LittleEndian(input.AsSpan(0x24, 4));

            var chains = new List<(ulong Val, List<int> At)>();
            var regs = new Dictionary<int, (ulong Val, List<int> At)>();
            for (int at = textOff; at + 4 <= textEnd; at += 4)
            {
                uint w = BinaryPrimitives.ReadUInt32LittleEndian(input.AsSpan(at, 4));
                int rd = (int)(w & 31);
                if ((w & 0x7F800000u) == MOVZ)
                {
                    if (regs.Remove(rd, out var prev)) chains.Add(prev);
                    int hw = (int)((w >> 21) & 3);
                    regs[rd] = ((ulong)((w >> 5) & 0xFFFFu) << (16 * hw), new List<int> { at });
                }
                else if ((w & 0x7F800000u) == MOVK && regs.TryGetValue(rd, out var cur) && at - cur.At[^1] <= 32)
                {
                    int hw = (int)((w >> 21) & 3);
                    ulong val = (cur.Val & ~(0xFFFFul << (16 * hw))) | ((ulong)((w >> 5) & 0xFFFFu) << (16 * hw));
                    cur.At.Add(at);
                    regs[rd] = (val, cur.At);
                }
            }
            chains.AddRange(regs.Values);

            byte[] data = (byte[])input.Clone();
            int done = 0;
            var seen = new HashSet<ulong>();
            foreach (var (val, ats) in chains)
            {
                if (!table.TryGetValue(val, out ulong target)) continue;
                var halves = new HashSet<int>(ats.Select(a => (int)((BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(a, 4)) >> 21) & 3)));
                for (int h = 0; h < 4; h++)
                    if (!halves.Contains(h) && ((target >> (16 * h)) & 0xFFFFu) != 0)
                        throw new InvalidOperationException($"0x{val:x} -> 0x{target:x}: needs a half the plugin's code doesn't set");
                foreach (int a in ats)
                {
                    uint w = BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(a, 4));
                    int hw = (int)((w >> 21) & 3);
                    uint half = (uint)((target >> (16 * hw)) & 0xFFFFu);
                    BinaryPrimitives.WriteUInt32LittleEndian(data.AsSpan(a, 4), (w & ~(0xFFFFu << 5)) | (half << 5));
                }
                done++;
                seen.Add(val);
            }
            var missing = table.Keys.Where(k => !seen.Contains(k)).OrderBy(k => k).ToList();
            return (data, done, missing);
        }
    }
}
