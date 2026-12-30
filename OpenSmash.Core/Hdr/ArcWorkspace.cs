// SPDX-License-Identifier: GPL-3.0-or-later
// ARCropolis workspaces for HDR mode (port of tools/arc_workspace.py).
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.Json;
using OpenSmash.Core.GameImport;

namespace OpenSmash.Core.Hdr
{
    public static class ArcWorkspace
    {
        public const string Workspace = "HDR";
        public const string Preset = "hdr_preset";
        public const string Default = "Default";

        static readonly string[] Forms =
        {
            "sd:/ultimate/mods/{0}",
            "sd:/ultimate/mods/sd:/ultimate/mods/{0}",
            "sd:/ultimate/mods//{0}",
            "sd://ultimate/mods/{0}",
            "/ultimate/mods/{0}",
            "ultimate/mods/{0}",
            "sd:/ultimate/mods\\{0}",
        };

        public static ulong Hash40(string text) => DataArc.Hash40(text);

        public static string Flat(string root)
        {
            if (root.StartsWith('.')) return "WindowSmash " + root[1..];
            return root.Replace("/", " - ");
        }

        public static ulong ModHash(string root, string form = null) => Hash40(string.Format(form ?? Forms[0], Flat(root)));

        public static List<string> ConfigDirs(string treeRoot)
        {
            var outDirs = new List<string>();
            string baseDir = Path.Combine(treeRoot, "dump", "skyline", "sd", "ultimate", "arcropolis", "config");
            if (!Directory.Exists(baseDir)) return outDirs;
            foreach (string a in Directory.GetDirectories(baseDir).OrderBy(x => x, StringComparer.Ordinal))
            {
                foreach (string b in Directory.GetDirectories(a).OrderBy(x => x, StringComparer.Ordinal))
                {
                    if (File.Exists(Path.Combine(b, "version")) && File.Exists(Path.Combine(b, "workspace_list")))
                        outDirs.Add(b);
                }
            }
            return outDirs;
        }

        static string ReadText(string dir, string name)
        {
            try { return File.ReadAllText(Path.Combine(dir, name), Encoding.UTF8); }
            catch (IOException) { return null; }
            catch (UnauthorizedAccessException) { return null; }
        }

        static HashSet<ulong> ReadUlongList(string dir, string name)
        {
            var set = new HashSet<ulong>();
            string text = ReadText(dir, name);
            if (text == null) return set;
            try
            {
                using var doc = JsonDocument.Parse(text);
                if (doc.RootElement.ValueKind == JsonValueKind.Array)
                    foreach (var el in doc.RootElement.EnumerateArray())
                        if (el.TryGetUInt64(out ulong v)) set.Add(v);
            }
            catch (JsonException) { }
            return set;
        }

        static Dictionary<string, string> ReadWorkspaceList(string dir)
        {
            string text = ReadText(dir, "workspace_list");
            if (text == null) return null;
            try
            {
                using var doc = JsonDocument.Parse(text);
                if (doc.RootElement.ValueKind != JsonValueKind.Object) return null;
                var map = new Dictionary<string, string>(StringComparer.Ordinal);
                foreach (var prop in doc.RootElement.EnumerateObject())
                    if (prop.Value.ValueKind == JsonValueKind.String) map[prop.Name] = prop.Value.GetString();
                return map;
            }
            catch (JsonException) { return null; }
        }

        static void WriteAtomic(string dir, string name, string text)
        {
            string path = Path.Combine(dir, name);
            string tmp = path + ".tmp";
            File.WriteAllText(tmp, text, new UTF8Encoding(false));
            File.Move(tmp, path, overwrite: true);
        }

        static void WriteUlongList(string dir, string name, IEnumerable<ulong> values)
        {
            using var ms = new MemoryStream();
            using (var w = new Utf8JsonWriter(ms))
            {
                w.WriteStartArray();
                foreach (ulong v in values.OrderBy(v => v)) w.WriteNumberValue(v);
                w.WriteEndArray();
            }
            WriteAtomic(dir, name, Encoding.UTF8.GetString(ms.ToArray()));
        }

        static void WriteStringMap(string dir, string name, Dictionary<string, string> map)
        {
            using var ms = new MemoryStream();
            using (var w = new Utf8JsonWriter(ms))
            {
                w.WriteStartObject();
                foreach (var (k, v) in map) w.WriteString(k, v);
                w.WriteEndObject();
            }
            WriteAtomic(dir, name, Encoding.UTF8.GetString(ms.ToArray()));
        }

        static string FormOf(string dir, IReadOnlyCollection<string> roots)
        {
            if (roots.Count == 0) return null;
            var cache = ReadUlongList(dir, "mod_cache");
            string best = null;
            int most = 0;
            foreach (string form in Forms)
            {
                int n = 0;
                foreach (string r in roots) if (cache.Contains(ModHash(r, form))) n++;
                if (n > most) { best = form; most = n; }
            }
            return best;
        }

        static string FormAny(string dir, IReadOnlyCollection<string> roots, IReadOnlyCollection<string> hdrRoots)
            => FormOf(dir, roots) ?? FormOf(dir, hdrRoots);

        public static bool Ready(string treeRoot, IReadOnlyCollection<string> roots, IReadOnlyCollection<string> hdrRoots)
        {
            var dirs = ConfigDirs(treeRoot);
            return dirs.Count > 0 && dirs.All(d => FormAny(d, roots, hdrRoots) != null);
        }

        public static List<string> Prepare(string treeRoot, IReadOnlyCollection<string> hdrFolders, IReadOnlyCollection<string> visible, bool hdrInPlay, Action<string> log = null)
        {
            var dirs = ConfigDirs(treeRoot);
            var done = new List<string>();
            var hdrSet = new HashSet<string>(hdrFolders, StringComparer.Ordinal);
            foreach (string d in dirs)
            {
                var lst = ReadWorkspaceList(d);
                if (lst == null)
                {
                    log?.Invoke($"ARCropolis settings {d}: its workspace list is not readable: left as it is");
                    continue;
                }
                bool changedList = false;
                if (!lst.TryGetValue(Workspace, out string curPreset) || curPreset != Preset) { lst[Workspace] = Preset; changedList = true; }
                if (!lst.ContainsKey(Default)) { lst[Default] = "presets"; changedList = true; }

                var cache = ReadUlongList(d, "mod_cache");
                string form = FormAny(d, visible.Where(r => !hdrSet.Contains(r)).ToList(), hdrFolders);
                if (form == null)
                {
                    log?.Invoke($"ARCropolis settings {d}: its mod cache has none of the mods folders' hashes as made here: left as it is");
                    continue;
                }
                var hdrHashes = new HashSet<ulong>(hdrFolders.Select(f => ModHash(f, form)));
                if (changedList) WriteStringMap(d, "workspace_list", lst);
                WriteUlongList(d, Preset, hdrHashes);

                var newHashes = new HashSet<ulong>(visible.Select(f => ModHash(f, form)));
                newHashes.ExceptWith(cache);
                newHashes.ExceptWith(hdrHashes);

                string active = (ReadText(d, "workspace") ?? Default).Trim();
                string back = (ReadText(d, "workspace_before_hdr") ?? "").Trim();
                string play = active != Workspace
                    ? (lst.ContainsKey(active) ? active : Default)
                    : (back != "" && back != Workspace && lst.ContainsKey(back) ? back : Default);
                string presetName = lst.TryGetValue(play, out string pn) && !string.IsNullOrEmpty(pn) ? pn : (play == Default ? "presets" : null);
                if (presetName != null)
                {
                    var items = ReadUlongList(d, presetName);
                    var before = new HashSet<ulong>(items);
                    items.UnionWith(newHashes);
                    if (hdrInPlay) items.UnionWith(hdrHashes); else items.ExceptWith(hdrHashes);
                    if (!items.SetEquals(before)) WriteUlongList(d, presetName, items);
                }
                var nextCache = new HashSet<ulong>(cache);
                nextCache.UnionWith(hdrHashes);
                nextCache.UnionWith(newHashes);
                if (!nextCache.SetEquals(cache)) WriteUlongList(d, "mod_cache", nextCache);
                done.Add(d);
            }
            return done;
        }

        public static bool Activate(string treeRoot, bool on, Action<string> log = null)
        {
            bool changed = false;
            foreach (string d in ConfigDirs(treeRoot))
            {
                string active = (ReadText(d, "workspace") ?? Default).Trim();
                var lst = ReadWorkspaceList(d);
                if (lst == null || !lst.TryGetValue(Workspace, out string pn) || pn != Preset) continue;
                if (on)
                {
                    if (active != Workspace)
                    {
                        WriteAtomic(d, "workspace_before_hdr", active);
                        WriteAtomic(d, "workspace", Workspace);
                        changed = true;
                    }
                }
                else if (active == Workspace)
                {
                    string back = (ReadText(d, "workspace_before_hdr") ?? Default).Trim();
                    if (!lst.ContainsKey(back) || back == Workspace) back = Default;
                    WriteAtomic(d, "workspace", back);
                    changed = true;
                }
            }
            return changed;
        }

        public static bool ActiveIs(string treeRoot, string name)
        {
            var dirs = ConfigDirs(treeRoot);
            return dirs.Count > 0 && dirs.All(d => (ReadText(d, "workspace") ?? Default).Trim() == name);
        }
    }
}
