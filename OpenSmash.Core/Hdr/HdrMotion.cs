// SPDX-License-Identifier: GPL-3.0-or-later
// HDR motion_patch.yaml baker (port of tools/hdr_motion.py): applies HDR's motion patches to the
// game's vanilla motion_list.bin files from data.arc into mods/hdr-motion.
using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;
using OpenSmash.Core.GameImport;

namespace OpenSmash.Core.Hdr
{
    public static class HdrMotion
    {
        public const string Folder = "hdr-motion";
        public const int Version = 1;
        static readonly string[] Kinds = { "fighter", "assist", "boss", "item" };
        static readonly string[] Costumes = { "c00", "c01", "c02", "c03", "c04", "c05", "c06", "c07" };
        static readonly string[] Flags =
        {
            "turn", "loop", "move", "fix_trans", "fix_rot", "fix_scale",
            "unk_40", "unk_80", "unk_100", "unk_200", "unk_400", "unk_800", "unk_1000", "unk_2000",
        };
        static readonly string[][] ExtraAliases =
        {
            new[] { "intangible_start_frame", "xlu_start" },
            new[] { "intangible_end_frame", "xlu_end" },
            new[] { "cancel_frame" },
            new[] { "freeze_during_hitstop", "no_stop_intp" },
        };

        static readonly ulong Magic = DataArc.Hash40("motion");

        public sealed class MotionEntry
        {
            public ulong GameScript;
            public ushort Flags;
            public byte BlendFrames;
            public List<(ulong Name, byte Unk)> Animations = new();
            public List<ulong> Scripts = new();
            public (byte XluStart, byte XluEnd, byte CancelFrame, bool NoStopIntp)? Extra;

            public MotionEntry Clone() => new()
            {
                GameScript = GameScript,
                Flags = Flags,
                BlendFrames = BlendFrames,
                Animations = new List<(ulong, byte)>(Animations),
                Scripts = new List<ulong>(Scripts),
                Extra = Extra,
            };
        }

        public static ulong H40(object value)
        {
            if (value is bool) throw new InvalidOperationException($"{value} isn't a hash40");
            if (value is long lv) return unchecked((ulong)lv);
            if (value is ulong uv) return uv;
            if (value is int iv) return unchecked((ulong)iv);
            string s = Convert.ToString(value, CultureInfo.InvariantCulture) ?? "";
            if (s.StartsWith("0x", StringComparison.OrdinalIgnoreCase))
                return ulong.Parse(s[2..], NumberStyles.HexNumber, CultureInfo.InvariantCulture);
            return DataArc.Hash40(s);
        }

        public static (ulong Path, Dictionary<ulong, MotionEntry> Motions) ReadMotionList(byte[] data)
        {
            if (data == null || data.Length < 24 || BinaryPrimitives.ReadUInt64LittleEndian(data.AsSpan(0, 8)) != Magic)
                throw new InvalidOperationException("not a motion_list.bin (its header)");
            ulong path = BinaryPrimitives.ReadUInt64LittleEndian(data.AsSpan(8, 8));
            ulong count = BinaryPrimitives.ReadUInt64LittleEndian(data.AsSpan(16, 8));
            int o = 24;
            var outMap = new Dictionary<ulong, MotionEntry>();
            for (ulong i = 0; i < count; i++)
            {
                if (o + 24 > data.Length) throw new InvalidOperationException("a motion_list.bin cut short");
                ulong kind = BinaryPrimitives.ReadUInt64LittleEndian(data.AsSpan(o, 8));
                ulong script = BinaryPrimitives.ReadUInt64LittleEndian(data.AsSpan(o + 8, 8));
                ushort flags = BinaryPrimitives.ReadUInt16LittleEndian(data.AsSpan(o + 16, 2));
                byte blend = data[o + 18];
                byte anims = data[o + 19];
                uint size = BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(o + 20, 4));
                o += 24;
                if (anims > 3) throw new InvalidOperationException("a motion with more than 3 animations");
                if (o + anims * 9 > data.Length) throw new InvalidOperationException("a motion_list.bin cut short");
                var animNames = new ulong[anims];
                for (int a = 0; a < anims; a++) { animNames[a] = BinaryPrimitives.ReadUInt64LittleEndian(data.AsSpan(o, 8)); o += 8; }
                var animList = new List<(ulong, byte)>(anims);
                for (int a = 0; a < anims; a++) animList.Add((animNames[a], data[o + a]));
                o = (o + anims + 3) & ~3;
                int scCount = (int)(size / 8);
                bool hasExtra = (size % 8) == 4;
                if (o + scCount * 8 + (hasExtra ? 4 : 0) > data.Length) throw new InvalidOperationException("a motion_list.bin cut short");
                var scripts = new List<ulong>(scCount);
                for (int s = 0; s < scCount; s++) { scripts.Add(BinaryPrimitives.ReadUInt64LittleEndian(data.AsSpan(o, 8))); o += 8; }
                (byte, byte, byte, bool)? extra = null;
                if (hasExtra)
                {
                    extra = (data[o], data[o + 1], data[o + 2], data[o + 3] > 0);
                    o += 4;
                }
                outMap[kind] = new MotionEntry
                {
                    GameScript = script,
                    Flags = flags,
                    BlendFrames = blend,
                    Animations = animList,
                    Scripts = scripts,
                    Extra = extra,
                };
            }
            return (path, outMap);
        }

        public static byte[] WriteMotionList(ulong path, IReadOnlyDictionary<ulong, MotionEntry> motions)
        {
            using var ms = new MemoryStream();
            Span<byte> buf = stackalloc byte[24];
            BinaryPrimitives.WriteUInt64LittleEndian(buf[0..8], Magic);
            BinaryPrimitives.WriteUInt64LittleEndian(buf[8..16], path);
            BinaryPrimitives.WriteUInt64LittleEndian(buf[16..24], (ulong)motions.Count);
            ms.Write(buf);
            foreach (var (kind, m) in motions)
            {
                if (m.Animations.Count > 3) throw new InvalidOperationException($"motion 0x{kind:x}: more than 3 animations");
                uint size = (uint)(8 * m.Scripts.Count + (m.Extra.HasValue ? 4 : 0));
                BinaryPrimitives.WriteUInt64LittleEndian(buf[0..8], kind);
                BinaryPrimitives.WriteUInt64LittleEndian(buf[8..16], m.GameScript);
                BinaryPrimitives.WriteUInt16LittleEndian(buf[16..18], m.Flags);
                buf[18] = m.BlendFrames;
                buf[19] = (byte)m.Animations.Count;
                BinaryPrimitives.WriteUInt32LittleEndian(buf[20..24], size);
                ms.Write(buf);
                foreach (var (name, _) in m.Animations)
                {
                    BinaryPrimitives.WriteUInt64LittleEndian(buf[0..8], name);
                    ms.Write(buf[0..8]);
                }
                foreach (var (_, unk) in m.Animations) ms.WriteByte(unk);
                int pad = (int)((4 - (ms.Length % 4)) % 4);
                for (int p = 0; p < pad; p++) ms.WriteByte(0);
                foreach (ulong sc in m.Scripts)
                {
                    BinaryPrimitives.WriteUInt64LittleEndian(buf[0..8], sc);
                    ms.Write(buf[0..8]);
                }
                if (m.Extra is { } ex)
                {
                    ms.WriteByte(ex.XluStart);
                    ms.WriteByte(ex.XluEnd);
                    ms.WriteByte(ex.CancelFrame);
                    ms.WriteByte(ex.NoStopIntp ? (byte)1 : (byte)0);
                }
            }
            return ms.ToArray();
        }

        // ---- motion_patch.yaml parser (exact port of tools/hdr_motion.py) ----

        static readonly Regex IntRe = new(@"^[-+]?\d+$", RegexOptions.Compiled);
        static readonly Regex InlineMapRe = new(@"^[^'""\s][^:]*:(\s|$)", RegexOptions.Compiled);

        static object Scalar(string text)
        {
            string t = text.Trim();
            if (t.Length >= 2 && t[0] == t[^1] && (t[0] == '\'' || t[0] == '"')) return t[1..^1];
            string low = t.ToLowerInvariant();
            if (low == "true") return true;
            if (low == "false") return false;
            if (low is "~" or "null" or "") return null;
            if (IntRe.IsMatch(t) && long.TryParse(t, NumberStyles.Integer, CultureInfo.InvariantCulture, out long iv)) return iv;
            return t;
        }

        static string StripComment(string line)
        {
            char quote = '\0';
            for (int i = 0; i < line.Length; i++)
            {
                char ch = line[i];
                if (quote != '\0')
                {
                    if (ch == quote) quote = '\0';
                }
                else if (ch == '\'' || ch == '"') quote = ch;
                else if (ch == '#' && (i == 0 || line[i - 1] == ' ' || line[i - 1] == '\t'))
                    return line[..i].TrimEnd();
            }
            return line.TrimEnd();
        }

        public static object ParseYaml(string text)
        {
            var lines = new List<(int Indent, string Text)>();
            foreach (string raw in text.Replace("\t", "    ").Replace("\r\n", "\n").Split('\n'))
            {
                string s = StripComment(raw);
                string trimmed = s.Trim();
                if (trimmed.Length > 0 && trimmed != "---")
                    lines.Add((s.Length - s.TrimStart(' ').Length, trimmed));
            }
            int pos = 0;

            object ValueOf(string rest, int indent)
            {
                if (rest == "[]") return new List<object>();
                if (rest == "{}") return new Dictionary<object, object>();
                if (rest.Length > 0) return Scalar(rest);
                if (pos < lines.Count && (lines[pos].Indent > indent || (lines[pos].Indent == indent && lines[pos].Text.StartsWith("- ", StringComparison.Ordinal))))
                    return Block(lines[pos].Indent);
                return null;
            }

            object Block(int indent)
            {
                if (lines[pos].Text.StartsWith("-", StringComparison.Ordinal))
                {
                    var list = new List<object>();
                    while (pos < lines.Count && lines[pos].Indent == indent && (lines[pos].Text == "-" || lines[pos].Text.StartsWith("- ", StringComparison.Ordinal)))
                    {
                        string item = lines[pos].Text[1..].Trim();
                        pos++;
                        if (item.Length == 0) list.Add(ValueOf("", indent));
                        else if (InlineMapRe.IsMatch(item))
                        {
                            int inner = indent + 2;
                            lines.Insert(pos, (inner, item));
                            list.Add(Block(inner));
                        }
                        else list.Add(Scalar(item));
                    }
                    return list;
                }
                var map = new Dictionary<object, object>();
                while (pos < lines.Count && lines[pos].Indent == indent && !lines[pos].Text.StartsWith("- ", StringComparison.Ordinal))
                {
                    string ln = lines[pos].Text;
                    int colon = ln.IndexOf(':');
                    if (colon < 0) throw new InvalidOperationException($"line '{ln}': not a key");
                    pos++;
                    object key = Scalar(ln[..colon]) ?? "";
                    string rest = ln[(colon + 1)..].Trim();
                    map[key] = ValueOf(rest, indent);
                }
                return map;
            }

            if (lines.Count == 0) return new Dictionary<object, object>();
            object result = Block(lines[0].Indent);
            if (pos != lines.Count) throw new InvalidOperationException($"line '{lines[pos].Text}': not where it fits");
            return result;
        }

        public static Dictionary<ulong, Dictionary<object, object>> LoadPatch(string yamlText)
        {
            if (ParseYaml(yamlText) is not Dictionary<object, object> doc)
                throw new InvalidOperationException("not a map of motions");
            var res = new Dictionary<ulong, Dictionary<object, object>>();
            foreach (var (k, v) in doc)
                res[H40(k)] = v as Dictionary<object, object> ?? new Dictionary<object, object>();
            return res;
        }

        static object GetField(Dictionary<object, object> map, string name) => map.TryGetValue(name, out var v) ? v : null;

        static int AsInt(object v) => v switch
        {
            long lv => (int)lv,
            int iv => iv,
            bool bv => bv ? 1 : 0,
            string sv => int.Parse(sv, CultureInfo.InvariantCulture),
            _ => 0,
        };

        static bool AsBool(object v) => v switch
        {
            bool bv => bv,
            long lv => lv != 0,
            int iv => iv != 0,
            string sv => sv.Length > 0 && !sv.Equals("false", StringComparison.OrdinalIgnoreCase),
            _ => false,
        };

        static void ApplyOne(Dictionary<object, object> p, MotionEntry m)
        {
            if (GetField(p, "game_script") is { } gs) m.GameScript = H40(gs);
            if (GetField(p, "flags") is Dictionary<object, object> flags)
            {
                for (int bit = 0; bit < Flags.Length; bit++)
                {
                    if (GetField(flags, Flags[bit]) is { } fv)
                    {
                        if (AsBool(fv)) m.Flags |= (ushort)(1 << bit);
                        else m.Flags &= (ushort)~(1 << bit);
                    }
                }
            }
            if (GetField(p, "blend_frames") is { } bf) m.BlendFrames = (byte)(AsInt(bf) & 0xFF);
            if (GetField(p, "animations") is List<object> anims)
            {
                m.Animations = new List<(ulong, byte)>(anims.Count);
                foreach (var item in anims)
                {
                    var ad = item as Dictionary<object, object> ?? throw new InvalidOperationException("animation entry not a map");
                    ulong name = H40(GetField(ad, "name") ?? throw new InvalidOperationException("animation missing name"));
                    byte unk = (byte)(AsInt(GetField(ad, "unk") ?? 0) & 0xFF);
                    m.Animations.Add((name, unk));
                }
            }
            if (GetField(p, "scripts") is List<object> scripts)
            {
                m.Scripts = new List<ulong>(scripts.Count);
                foreach (var sc in scripts) m.Scripts.Add(H40(sc));
            }
            if (GetField(p, "extra") is Dictionary<object, object> extra)
            {
                var cur = m.Extra ?? ((byte)0, (byte)0, (byte)0, false);
                byte x0 = cur.Item1, x1 = cur.Item2, x2 = cur.Item3;
                bool x3 = cur.Item4;
                for (int i = 0; i < ExtraAliases.Length; i++)
                {
                    foreach (string alias in ExtraAliases[i])
                    {
                        if (GetField(extra, alias) is { } ev)
                        {
                            if (i == 0) x0 = (byte)(AsInt(ev) & 0xFF);
                            else if (i == 1) x1 = (byte)(AsInt(ev) & 0xFF);
                            else if (i == 2) x2 = (byte)(AsInt(ev) & 0xFF);
                            else x3 = AsBool(ev);
                            break;
                        }
                    }
                }
                m.Extra = (x0, x1, x2, x3);
            }
        }

        public static SortedDictionary<ulong, MotionEntry> Apply(IReadOnlyDictionary<ulong, MotionEntry> motions, IReadOnlyDictionary<ulong, Dictionary<object, object>> patch)
        {
            var work = new Dictionary<ulong, MotionEntry>(motions.Count);
            foreach (var (k, v) in motions) work[k] = v.Clone();
            foreach (ulong kind in patch.Keys.OrderBy(k => k))
            {
                var p = patch[kind];
                if (GetField(p, "remove") is { } rm && AsBool(rm)) work.Remove(kind);
                if (GetField(p, "rename") is { } ren)
                {
                    MotionEntry m = work.Remove(kind, out var existing) ? existing.Clone() : new MotionEntry();
                    ApplyOne(p, m);
                    work[H40(ren)] = m;
                }
                else
                {
                    MotionEntry m = work.TryGetValue(kind, out var existing) ? existing.Clone() : new MotionEntry();
                    ApplyOne(p, m);
                    work[kind] = m;
                }
            }
            var sorted = new SortedDictionary<ulong, MotionEntry>();
            foreach (var (k, v) in work) sorted[k] = v;
            return sorted;
        }

        // ---- baking ----

        public static (Dictionary<string, string> Patches, Dictionary<string, HashSet<string>> Costumes) FindPatches(string modsDir, IReadOnlyList<string> names)
        {
            var found = new Dictionary<string, string>(StringComparer.Ordinal);
            var costumes = new Dictionary<string, HashSet<string>>(StringComparer.Ordinal);
            foreach (string name in names)
            {
                string root = Path.Combine(modsDir, name);
                foreach (string kind in Kinds)
                {
                    string baseDir = Path.Combine(root, kind);
                    if (!Directory.Exists(baseDir)) continue;
                    foreach (string whoDir in Directory.GetDirectories(baseDir).OrderBy(x => x, StringComparer.Ordinal))
                    {
                        string who = Path.GetFileName(whoDir);
                        string motion = Path.Combine(whoDir, "motion");
                        if (!Directory.Exists(motion)) continue;
                        foreach (string partDir in Directory.GetDirectories(motion).OrderBy(x => x, StringComparer.Ordinal))
                        {
                            string part = Path.GetFileName(partDir);
                            if (kind != "fighter" && part != "body") continue;
                            string y = Path.Combine(partDir, "motion_patch.yaml");
                            if (File.Exists(y)) found[$"{kind}/{who}/motion/{part}"] = y;
                        }
                    }
                }
            }
            foreach (string name in names)
            {
                foreach (string rel in found.Keys)
                {
                    string d = Path.Combine(modsDir, name, rel.Replace('/', Path.DirectorySeparatorChar));
                    if (!Directory.Exists(d)) continue;
                    foreach (string cDir in Directory.GetDirectories(d))
                    {
                        if (!costumes.TryGetValue(rel, out var set)) costumes[rel] = set = new HashSet<string>(StringComparer.Ordinal);
                        set.Add(Path.GetFileName(cDir).ToLowerInvariant());
                    }
                }
            }
            return (found, costumes);
        }

        public static string Stamp(string modsDir, IReadOnlyList<string> names)
        {
            using var sha = IncrementalHash.CreateHash(HashAlgorithmName.SHA1);
            sha.AppendData(Encoding.UTF8.GetBytes("v" + Version));
            var (found, costumes) = FindPatches(modsDir, names);
            foreach (string rel in found.Keys.OrderBy(k => k, StringComparer.Ordinal))
            {
                sha.AppendData(Encoding.UTF8.GetBytes(rel));
                sha.AppendData(new byte[] { 0 });
                sha.AppendData(SHA1.HashData(File.ReadAllBytes(found[rel])));
                if (costumes.TryGetValue(rel, out var set))
                    sha.AppendData(Encoding.UTF8.GetBytes(string.Join(",", set.OrderBy(c => c, StringComparer.Ordinal))));
            }
            return Convert.ToHexString(sha.GetHashAndReset()).ToLowerInvariant();
        }

        public static string RecordPath(string treeRoot) => Path.Combine(treeRoot, "dump", "hdr", "motion.json");

        public static bool Current(string treeRoot, IReadOnlyList<string> names)
        {
            try
            {
                string recPath = RecordPath(treeRoot);
                if (!File.Exists(recPath)) return false;
                using var doc = JsonDocument.Parse(File.ReadAllText(recPath, Encoding.UTF8));
                string recStamp = doc.RootElement.TryGetProperty("stamp", out var sp) ? sp.GetString() : null;
                int lists = doc.RootElement.TryGetProperty("lists", out var lp) && lp.TryGetInt32(out int li) ? li : 0;
                bool there = Directory.Exists(Path.Combine(treeRoot, "mods", Folder)) || lists == 0;
                return there && recStamp == Stamp(Path.Combine(treeRoot, "mods"), names);
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException or JsonException) { return false; }
        }

        public static int Bake(string treeRoot, IReadOnlyList<string> names, Action<string> log = null, Func<string, byte[]> getVanilla = null)
        {
            string modsDir = Path.Combine(treeRoot, "mods");
            var (found, costumes) = FindPatches(modsDir, names);
            string outDir = Path.Combine(modsDir, Folder);
            string tmpDir = outDir + ".new";
            if (Directory.Exists(tmpDir)) Directory.Delete(tmpDir, true);

            RomfsImage romfs = null;
            DataArc arc = null;
            long arcAt = 0;
            try
            {
                if (found.Count > 0 && getVanilla == null)
                {
                    string vanillaCfg = Path.Combine(treeRoot, "dump", "mods", "romfs_vanilla.cfg");
                    string cfg = File.Exists(vanillaCfg) ? vanillaCfg : Path.Combine(treeRoot, "dump", "modules", "romfs.cfg");
                    if (!File.Exists(cfg))
                        throw new InvalidOperationException("the game isn't set up here yet (no dump/modules/romfs.cfg): set it up first");
                    romfs = new RomfsImage(cfg);
                    var entry = DataArc.In(romfs);
                    arcAt = entry.Offset;
                    arc = new DataArc(romfs, arcAt);
                    getVanilla = path => arc.Get(romfs, arcAt, path);
                }

                int written = 0, added = 0;
                var skipped = new List<string>();
                foreach (string rel in found.Keys.OrderBy(k => k, StringComparer.Ordinal))
                {
                    Dictionary<ulong, Dictionary<object, object>> patch;
                    try
                    {
                        string text = File.ReadAllText(found[rel], Encoding.UTF8);
                        patch = LoadPatch(text);
                    }
                    catch (Exception e)
                    {
                        skipped.Add($"{rel} ({e.Message})");
                        continue;
                    }

                    byte[] baseData = null;
                    for (int i = names.Count - 1; i >= 0; i--)
                    {
                        string p = Path.Combine(modsDir, names[i], rel.Replace('/', Path.DirectorySeparatorChar), "c00", "motion_list.bin");
                        if (File.Exists(p)) { baseData = File.ReadAllBytes(p); break; }
                    }
                    baseData ??= getVanilla?.Invoke($"{rel}/c00/motion_list.bin");
                    if (baseData == null)
                    {
                        skipped.Add($"{rel} (the game has no c00/motion_list.bin there)");
                        continue;
                    }

                    byte[] data;
                    try
                    {
                        var (mpath, motions) = ReadMotionList(baseData);
                        var updated = Apply(motions, patch);
                        foreach (ulong k in updated.Keys) if (!motions.ContainsKey(k)) added++;
                        data = WriteMotionList(mpath, updated);
                    }
                    catch (Exception e)
                    {
                        skipped.Add($"{rel} ({e.Message})");
                        continue;
                    }

                    var allCostumes = new SortedSet<string>(Costumes, StringComparer.Ordinal);
                    if (costumes.TryGetValue(rel, out var extraC)) allCostumes.UnionWith(extraC);
                    foreach (string c in allCostumes)
                    {
                        string dest = Path.Combine(tmpDir, rel.Replace('/', Path.DirectorySeparatorChar), c, "motion_list.bin");
                        Directory.CreateDirectory(Path.GetDirectoryName(dest)!);
                        File.WriteAllBytes(dest, data);
                        written++;
                    }
                }

                if (Directory.Exists(outDir)) Directory.Delete(outDir, true);
                if (written > 0 && Directory.Exists(tmpDir)) Directory.Move(tmpDir, outDir);
                if (Directory.Exists(tmpDir)) Directory.Delete(tmpDir, true);

                string recPath = RecordPath(treeRoot);
                Directory.CreateDirectory(Path.GetDirectoryName(recPath)!);
                using (var fs = File.Create(recPath))
                using (var w = new Utf8JsonWriter(fs, new JsonWriterOptions { Indented = true }))
                {
                    w.WriteStartObject();
                    w.WriteString("stamp", Stamp(modsDir, names));
                    w.WriteNumber("lists", written);
                    w.WriteNumber("patches", found.Count);
                    w.WriteNumber("new_motions", added);
                    w.WriteStartArray("skipped");
                    foreach (string s in skipped) w.WriteStringValue(s);
                    w.WriteEndArray();
                    w.WriteEndObject();
                }
                log?.Invoke($"HDR's motion patches: {found.Count - skipped.Count} of {found.Count} applied ({added} new moves), {written} motion lists in mods/{Folder}");
                foreach (string s in skipped) log?.Invoke($"HDR motion patch left out: {s}");
                return written;
            }
            finally
            {
                romfs?.Dispose();
            }
        }
    }
}
