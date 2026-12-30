// SPDX-License-Identifier: GPL-3.0-or-later
// The game's data (its RomFS) as the runtime and the tools read it, from the files in dump/modules:
//   romfs.cfg     "<file>\n<byte offset>\n": the image in place inside one file, or
//                 "layered\n<layer map>\n<source 0>\n<source 1>...\n": pieced together from several (an update over its base)
//   romfs.layers  the layer map: which source has which piece of the image
//   romfs.crypt   which bytes of a source are encrypted, and how: the game's own files are read where they are
// tools/nca.py describes them in full; runtime/hle_fs.c reads them while the game runs.
using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;

namespace OpenSmash.Core.GameImport
{
    /// <summary>bytes [From, To) of a file: AES-128-CTR under Key, the counter High and then (offset - Nca) / 16</summary>
    public sealed record CryptRegion(long From, long To, long Nca, byte[] Key, byte[] High);

    /// <summary>a file read with its encrypted regions decrypted</summary>
    public sealed class SourceImage : IImage, IDisposable
    {
        public readonly FileImage File;
        readonly CryptRegion[] _regions;

        public SourceImage(string path, IEnumerable<CryptRegion> regions)
        {
            File = new FileImage(path);
            _regions = regions?.OrderBy(r => r.From).ToArray() ?? Array.Empty<CryptRegion>();
        }

        public int Read(long offset, Span<byte> into)
        {
            int n = File.Read(offset, into);
            int lo = 0, hi = _regions.Length;
            while (lo < hi) { int mid = (lo + hi) / 2; if (_regions[mid].To <= offset) lo = mid + 1; else hi = mid; }
            for (; lo < _regions.Length && _regions[lo].From < offset + n; lo++)
            {
                var r = _regions[lo];
                long from = Math.Max(offset, r.From), to = Math.Min(offset + n, r.To);
                if (from < to) GameCrypto.Ctr(r.Key, r.High, from - r.Nca, into.Slice((int)(from - offset), (int)(to - from)));
            }
            return n;
        }

        public void Dispose() => File.Dispose();
    }

    /// <summary>a piece of a layered image: from At on (up to the next one), a source's bytes from Offset on</summary>
    public readonly record struct Layer(long At, uint Source, long Offset)
    {
        public const uint Zeros = 0xFFFFFFFF;   // (as the source: nothing but zeros)
    }

    public sealed class RomfsImage : IImage, IDisposable
    {
        public readonly string[] Paths;
        public readonly Layer[] Layers;   // (null: the image lies in one file)
        public readonly long Base, Size;
        readonly SourceImage[] _sources;

        public RomfsImage(string cfg)
        {
            string[] lines = Lines(cfg);
            var crypt = RomfsFiles.ReadCrypt(cfg);
            if (lines.Length > 2 && lines[0] == "layered")
            {
                (Size, Layers) = RomfsFiles.ReadLayers(lines[1]);
                Paths = lines.Skip(2).ToArray();
            }
            else if (lines.Length > 1 && long.TryParse(lines[1], out Base)) Paths = new[] { lines[0] };
            else throw new GameFilesException(cfg + " does not say where the game's data is");
            var open = new List<SourceImage>();
            try { foreach (string p in Paths) open.Add(new SourceImage(p, crypt.TryGetValue(RomfsFiles.Same(p), out var r) ? r : null)); }
            catch { foreach (var s in open) s.Dispose(); throw; }
            _sources = open.ToArray();
            if (Layers == null) Size = _sources[0].File.Size - Base;
        }

        public static string[] Lines(string cfg) => File.ReadAllText(cfg).Split('\n').Select(l => l.Trim()).Where(l => l != "").ToArray();

        /// <summary>the one file's bytes, or a layered image's source</summary>
        public SourceImage Source(int i) => _sources[i];

        public int Read(long offset, Span<byte> into)
        {
            if (Layers == null) return _sources[0].Read(Base + offset, into);
            int k = RomfsFiles.LayerAt(Layers, offset), done = 0;
            while (done < into.Length && k >= 0 && k < Layers.Length)
            {
                var layer = Layers[k];
                long end = k + 1 < Layers.Length ? Layers[k + 1].At : Size;
                int n = (int)Math.Min(into.Length - done, end - offset);
                if (n <= 0) break;
                if (layer.Source == Layer.Zeros) into.Slice(done, n).Clear();
                else
                {
                    int got = _sources[layer.Source].Read(layer.Offset + (offset - layer.At), into.Slice(done, n));
                    if (got < n) return done + got;
                }
                offset += n; done += n; k++;
            }
            return done;
        }

        public void Dispose() { foreach (var s in _sources) s.Dispose(); }
    }

    /// <summary>the files that describe the image: read and written</summary>
    public static class RomfsFiles
    {
        const string CryptName = "romfs.crypt", CryptHead = "#romfs.crypt";

        public static string Same(string path)
        {
            path = Path.GetFullPath(path);
            return OperatingSystem.IsWindows() ? path.ToLowerInvariant() : path;
        }

        static string CryptFile(string cfg) => Path.Combine(Path.GetDirectoryName(Path.GetFullPath(cfg)), CryptName);

        public static Dictionary<string, List<CryptRegion>> ReadCrypt(string cfg)
        {
            var found = new Dictionary<string, List<CryptRegion>>();
            string path = CryptFile(cfg);
            if (!File.Exists(path)) return found;
            foreach (string line in File.ReadLines(path))
            {
                string[] p = line.Split('\t');
                if (p.Length != 6 || !long.TryParse(p[1], out long from) || !long.TryParse(p[2], out long to) || !long.TryParse(p[3], out long nca)) continue;
                try
                {
                    string file = Same(p[0]);
                    if (!found.TryGetValue(file, out var regions)) found[file] = regions = new List<CryptRegion>();
                    regions.Add(new CryptRegion(from, to, nca, Convert.FromHexString(p[4]), Convert.FromHexString(p[5])));
                }
                catch (FormatException) { }
            }
            return found;
        }

        /// <summary>the regions of the NCA at `nca` in this file, in the place of the ones it had there (a package can hold both
        /// the game and its update), and samples of its data, in the place of all others. The first line says how many lines
        /// follow and their sum without the files' names (tools/nca.py crypt_sum): the game does not read a file that it does not fit.</summary>
        public static void AddCrypt(string cfg, string path, long nca, IReadOnlyCollection<CryptRegion> regions, IEnumerable<(long At, int Size)> samples = null)
        {
            string file = CryptFile(cfg), full = Path.GetFullPath(path), same = Same(path);
            long from = regions.Count > 0 ? regions.Min(r => r.From) : 0, to = regions.Count > 0 ? regions.Max(r => r.To) : 0;
            var lines = new List<string>();
            if (File.Exists(file))
                foreach (string line in File.ReadLines(file))
                {
                    string[] p = line.Split('\t');
                    if (p.Length != 6 || Same(p[0]) == same && (p[3] == nca.ToString() || long.TryParse(p[1], out long lo) && long.TryParse(p[2], out long hi) && lo < to && hi > from)) continue;
                    lines.Add(line);
                }
            foreach (var r in regions)
                lines.Add(string.Join("\t", full, r.From, r.To, nca, Convert.ToHexString(r.Key).ToLowerInvariant(), Convert.ToHexString(r.High).ToLowerInvariant()));
            using (var image = new SourceImage(full, regions))
                foreach (var (at, size) in samples ?? Array.Empty<(long, int)>())
                    lines.Add(string.Join("\t", full, "=", at, size, Crc(Images.Read(image, at, size)).ToString("x8")));
            Write(file, lines.Prepend(CryptHead + "\t" + lines.Count + "\t"
                                      + Crc(Encoding.UTF8.GetBytes(string.Concat(lines.Select(l => l[(l.IndexOf('\t') + 1)..] + "\n")))).ToString("x8")).ToList());
        }

        static uint Crc(ReadOnlySpan<byte> data)
        {
            uint crc = 0xFFFFFFFF;
            foreach (byte b in data)
            {
                crc ^= b;
                for (int i = 0; i < 8; i++) crc = crc >> 1 ^ (0xEDB88320 & (0u - (crc & 1)));
            }
            return ~crc;
        }

        /// <summary>lines in a file, each with a line feed, never half of them</summary>
        public static void Write(string path, IEnumerable<string> lines)
        {
            Directory.CreateDirectory(Path.GetDirectoryName(Path.GetFullPath(path)));
            string tmp = path + ".tmp";
            File.WriteAllText(tmp, string.Concat(lines.Select(l => l + "\n")), new UTF8Encoding(false));
            File.Move(tmp, path, true);
        }

        public static void WriteLayers(string path, long size, IReadOnlyList<Layer> layers)
        {
            byte[] data = new byte[24 + layers.Count * 24];
            "SSBUROM1"u8.CopyTo(data);
            BinaryPrimitives.WriteInt64LittleEndian(data.AsSpan(8), size);
            BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(16), layers.Count);
            for (int i = 0; i < layers.Count; i++)
            {
                var at = data.AsSpan(24 + i * 24);
                BinaryPrimitives.WriteInt64LittleEndian(at, layers[i].At);
                BinaryPrimitives.WriteInt64LittleEndian(at.Slice(8), layers[i].Offset);
                BinaryPrimitives.WriteUInt32LittleEndian(at.Slice(16), layers[i].Source);
            }
            File.WriteAllBytes(path + ".partial", data);
            File.Move(path + ".partial", path, true);
        }

        public static (long Size, Layer[] Layers) ReadLayers(string path)
        {
            byte[] data = File.ReadAllBytes(path);
            if (data.Length < 24 || !data.AsSpan(0, 8).SequenceEqual("SSBUROM1"u8)) throw new GameFilesException(path + ": not a layer map");
            var layers = new Layer[data.U32(16)];
            for (int i = 0; i < layers.Length; i++) layers[i] = new Layer(data.I64(24 + i * 24), data.U32(40 + i * 24), data.I64(32 + i * 24));
            return (data.I64(8), layers);
        }

        /// <summary>the layer that has this offset; -1 before the first</summary>
        public static int LayerAt(IReadOnlyList<Layer> layers, long offset)
        {
            int lo = 0, hi = layers.Count;
            while (lo < hi) { int mid = (lo + hi) / 2; if (layers[mid].At <= offset) lo = mid + 1; else hi = mid; }
            return lo - 1;
        }

        /// <summary>an image that lies in one file: romfs.cfg for it (and romfs.crypt, where it is encrypted there)</summary>
        public static void WritePlain(string cfg, Nca nca)
        {
            var section = nca.Section(0) ?? throw new GameFilesException(Path.GetFileName(nca.File.Path) + " holds no game data");
            if (!section.Plain)
            {
                if (section.EncType != 3) throw new GameFilesException(Path.GetFileName(nca.File.Path) + ": the game's data is encrypted in a way that cannot be read in place");
                AddCrypt(cfg, nca.File.Path, nca.Base,
                         new[] { new CryptRegion(nca.Base + section.Start, nca.Base + section.End, nca.Base, nca.BodyKey, section.CounterHigh) });
            }
            Write(cfg, new[] { Path.GetFullPath(nca.File.Path), (nca.Base + section.Start + section.DataOffset).ToString() });
        }

        /// <summary>romfs.cfg is there, and so are the files it reads</summary>
        public static bool Whole(string cfg)
        {
            if (!File.Exists(cfg)) return false;
            string[] lines = RomfsImage.Lines(cfg);
            string[] files = lines.Length > 0 && lines[0] == "layered" ? lines.Skip(1).ToArray() : lines.Take(1).ToArray();
            return files.Length > 0 && files.All(File.Exists);
        }

        /// <summary>A folder that was moved or copied: the files of its dump/modules that a cfg names by their old place are named
        /// by their place here (the cfg as it was stays beside it). The game's own files elsewhere are not guessed. The names of
        /// the cfgs changed.</summary>
        public static List<string> Relocate(string modules)
        {
            var changed = new List<string>();
            var crypt = File.Exists(Path.Combine(modules, CryptName))
                ? File.ReadLines(Path.Combine(modules, CryptName)).Select(l => l.Split('\t')[0].Trim()).ToHashSet() : new HashSet<string>();
            foreach (string name in new[] { "romfs.cfg", "romfs_base.cfg", "romfs_vanilla.cfg" })
            {
                string cfg = Path.Combine(modules, name);
                if (!File.Exists(cfg)) continue;
                string[] lines = RomfsImage.Lines(cfg);
                bool any = false;
                for (int i = 0; i < lines.Length; i++)
                {
                    if (lines[i] == "layered" || lines[i].All(char.IsAsciiDigit) || File.Exists(lines[i]) || crypt.Contains(lines[i])) continue;
                    string[] parts = lines[i].Split('\\', '/').Where(p => p != "").ToArray();
                    int at = -1;
                    for (int k = 0; k + 2 < parts.Length; k++)
                        if (parts[k].Equals("dump", StringComparison.OrdinalIgnoreCase) && parts[k + 1].Equals("modules", StringComparison.OrdinalIgnoreCase)) at = k + 2;
                    string here = at < 0 ? null : Path.Combine(modules, Path.Combine(parts.Skip(at).ToArray()));
                    if (here == null || !File.Exists(here)) continue;
                    lines[i] = here;
                    any = true;
                }
                if (!any) continue;
                if (!File.Exists(cfg + ".before-move")) File.Copy(cfg, cfg + ".before-move");
                Write(cfg, lines);
                changed.Add(name);
            }
            return changed;
        }
    }
}
