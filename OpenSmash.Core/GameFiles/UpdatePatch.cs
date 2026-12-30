// SPDX-License-Identifier: GPL-3.0-or-later
// The game's 13.0.5 update as its file has it. Its data is a patch (BKTR) over the data of the game's original release: a map
// of the new image whose pieces are either the update's own bytes or bytes of the original at given places. Every 16 KB block
// of the new image has a SHA-256 in the update, so a result can be checked. tools/update.py tells the whole story.
using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Threading;
using System.Threading.Tasks;

namespace OpenSmash.Core.GameImport
{
    /// <summary>[At, At + Length) of the new section: the update's own bytes (Own) from Source on, or the original's</summary>
    public readonly record struct Piece(long At, long Length, bool Own, long Source);

    public sealed class UpdatePatch : IDisposable
    {
        const int Node = 0x4000;
        public readonly Nca Nca;
        public readonly Section Data;
        public readonly long[] MapAt, MapSource, RegionAt;   // (the map of the new image; where the counter of the update's own bytes changes)
        public readonly bool[] MapOwn;
        public readonly uint[] RegionCounter;
        public readonly long MapEnd, RegionEnd;
        public readonly uint Secure;
        /// <summary>the image of the game's data in the new section: its place, its size, and its blocks</summary>
        public readonly long ImageAt, ImageSize;
        public readonly int BlockSize, Blocks;
        readonly byte[] _hashes;

        public UpdatePatch(Nca nca)
        {
            Nca = nca;
            Data = nca.Section(0);
            if (Data == null || Data.EncType != 4) throw new GameFilesException("the update's data is not a patch");
            byte[] h = Data.Header;
            if (!h.AsSpan(0x110, 4).SequenceEqual("BKTR"u8) || !h.AsSpan(0x130, 4).SequenceEqual("BKTR"u8) || !h.AsSpan(8, 4).SequenceEqual("IVFC"u8))
                throw new GameFilesException("the update's tables are missing: its file is damaged. Get it again.");
            Secure = h.U32(0x144);
            var map = Tree(h.I64(0x100), h.I64(0x108), 0x14, out MapEnd);
            MapAt = map.Select(e => e.I64(0)).ToArray();
            MapSource = map.Select(e => e.I64(8)).ToArray();
            MapOwn = map.Select(e => e.U32(16) == 1).ToArray();
            var regions = Tree(h.I64(0x120), h.I64(0x128), 0x10, out RegionEnd);
            RegionAt = regions.Select(e => e.I64(0)).ToArray();
            RegionCounter = regions.Select(e => e.U32(12)).ToArray();
            // (the hash tree's levels: place, size, block size; the last one is the image, the one before has a hash for each block)
            ImageAt = h.I64(0x18 + 5 * 0x18);
            ImageSize = h.I64(0x20 + 5 * 0x18);
            BlockSize = 1 << (int)h.U32(0x28 + 5 * 0x18);
            Blocks = (int)((ImageSize + BlockSize - 1) / BlockSize);
            long at = h.I64(0x18 + 4 * 0x18), size = h.I64(0x20 + 4 * 0x18);
            _hashes = new byte[size];
            foreach (var p in Pieces(at, size))
            {
                // (an update may leave hashes to the original release; 13.0.5 has one of its own for every block)
                if (!p.Own) throw new GameFilesException(GameVersion.Needs("this update takes some of its hashes from the original release, which the 13.0.5 update doesn't"));
                Own(p.Source, _hashes.AsSpan((int)(p.At - at), (int)p.Length));
            }
        }

        /// <summary>the entries of a table of the update: nodes of 16 KB behind one that lists them</summary>
        List<byte[]> Tree(long offset, long size, int each, out long end)
        {
            byte[] table = new byte[size];
            Data.ReadRaw(offset, table, Data.CounterHigh);
            var found = new List<byte[]>();
            uint nodes = table.U32(4);
            end = table.I64(8);
            if (nodes > (Node - 0x10) / 8 || Node * (1L + nodes) > size) throw new GameFilesException("the update's tables cannot be read: its file is damaged, or not 13.0.5's");
            for (int n = 0; n < nodes; n++)
            {
                int at = Node * (1 + n), count = (int)table.U32(at + 4);
                for (int i = 0; i < count; i++) found.Add(table[(at + 0x10 + i * each)..(at + 0x10 + (i + 1) * each)]);
            }
            return found;
        }

        /// <summary>the index of the last entry at or before v</summary>
        public static int Before(long[] sorted, long v)
        {
            int lo = 0, hi = sorted.Length;
            while (lo < hi) { int mid = (lo + hi) / 2; if (sorted[mid] <= v) lo = mid + 1; else hi = mid; }
            return lo - 1;
        }

        public byte[] CounterOf(int region)
        {
            byte[] high = new byte[8];
            BinaryPrimitives.WriteUInt32BigEndian(high, Secure);
            BinaryPrimitives.WriteUInt32BigEndian(high.AsSpan(4), RegionCounter[region]);
            return high;
        }

        public long RegionTo(int region) => region + 1 < RegionAt.Length ? RegionAt[region + 1] : RegionEnd;
        public long MapTo(int piece) => piece + 1 < MapAt.Length ? MapAt[piece + 1] : MapEnd;

        /// <summary>the update's own bytes from a place in its section on</summary>
        public void Own(long offset, Span<byte> into)
        {
            while (into.Length > 0)
            {
                int k = Before(RegionAt, offset);
                int n = k < 0 ? 0 : (int)Math.Min(into.Length, RegionTo(k) - offset);
                if (n <= 0) throw new GameFilesException("the update's tables point outside of it: its file is damaged");
                if (Data.ReadRaw(offset, into.Slice(0, n), CounterOf(k)) < n)
                    throw new GameFilesException("the update's file ends before its data does (a copy or a download cut short). Get the whole file again.");
                offset += n;
                into = into.Slice(n);
            }
        }

        public IEnumerable<Piece> Pieces(long at, long size)
        {
            while (size > 0)
            {
                int k = Before(MapAt, at);
                long n = k < 0 ? 0 : Math.Min(size, MapTo(k) - at);
                if (n <= 0) throw new GameFilesException("the update's tables do not cover the game's data: its file is damaged");
                yield return new Piece(at, n, MapOwn[k], MapSource[k] + (at - MapAt[k]));
                at += n;
                size -= n;
            }
        }

        public ReadOnlySpan<byte> HashOf(int block) => _hashes.AsSpan(block * 32, 32);

        /// <summary>how many bytes of the image the block has (the last may be short: zeros go into its hash for the rest)</summary>
        public int BytesOf(int block) => (int)Math.Min(BlockSize, ImageSize - (long)block * BlockSize);

        /// <summary>whether a block's bytes (a whole block's room, zeros at the end of a short one) have the hash the update has for it</summary>
        public bool Matches(int block, ReadOnlySpan<byte> bytes)
        {
            Span<byte> hash = stackalloc byte[32];
            SHA256.HashData(bytes.Slice(0, BlockSize), hash);
            return hash.SequenceEqual(HashOf(block));
        }

        public void Dispose() => Nca.Dispose();
    }

    /// <summary>checking the finished image, and finding by their hash the few blocks that a base with an earlier update merged
    /// in can leave wrong</summary>
    public static class UpdateCheck
    {
        /// <summary>the blocks of the image that a romfs.cfg describes whose hash is not the update's</summary>
        public static List<int> Verify(UpdatePatch patch, string cfg, Action<string> log, CancellationToken stop)
        {
            const int AtOnce = 256;   // (4 MB: several of these at once don't make a hard disk jump back and forth for every block)
            using var image = new RomfsImage(cfg);
            var bad = new List<int>();
            int done = 0;
            Parallel.For(0, (patch.Blocks + AtOnce - 1) / AtOnce, new ParallelOptions { MaxDegreeOfParallelism = Threads, CancellationToken = stop },
                () => new byte[AtOnce * patch.BlockSize], (part, _, buffer) =>
                {
                    int first = part * AtOnce, count = Math.Min(AtOnce, patch.Blocks - first);
                    int n = image.Read((long)first * patch.BlockSize, buffer.AsSpan(0, count * patch.BlockSize));
                    buffer.AsSpan(n).Clear();
                    for (int i = 0; i < count; i++)
                        if (!patch.Matches(first + i, buffer.AsSpan(i * patch.BlockSize, patch.BlockSize))) lock (bad) bad.Add(first + i);
                    int now = Interlocked.Add(ref done, count);
                    if (now / 0x10000 != (now - count) / 0x10000) log($"  verified {now * 100L / patch.Blocks}% of the game's data");
                    return buffer;
                }, _ => { });
            bad.Sort();
            log($"  {patch.Blocks - bad.Count:N0} of {patch.Blocks:N0} blocks match the update's hashes; {bad.Count:N0} do not");
            return bad;
        }

        public static int Threads => Math.Clamp(Environment.ProcessorCount, 1, 8);

        // ---- the blocks still wrong, looked for by their hash ------------------------------------------------
        const int Anchor = 32, Guesses = 8, Scan = 64 << 20, MaxPlaces = 20000, MaxBlocks = 4096;

        /// <summary>the 32 bytes of these runs with the most different values; null when all are nearly uniform</summary>
        static (int At, byte[] Bytes)? AnchorOf(IEnumerable<(int At, byte[] Bytes)> runs)
        {
            int best = 0, at = 0;
            byte[] bytes = null;
            foreach (var run in runs)
                for (int i = 0; i + Anchor <= run.Bytes.Length; i += Anchor / 2)
                {
                    var seen = new HashSet<byte>(run.Bytes.AsSpan(i, Anchor).ToArray());
                    if (seen.Count > best) { best = seen.Count; at = run.At + i; bytes = run.Bytes[i..(i + Anchor)]; }
                }
            return best >= Anchor / 4 ? (at, bytes) : null;
        }

        /// <summary>what a block can be recognized by: the update's own bytes in it, and pieces of its best guess, which is most
        /// often wrong in a few hundred bytes only</summary>
        static List<(int At, byte[] Bytes)> Anchors(UpdatePatch patch, int block, byte[] guess)
        {
            long at = patch.ImageAt + (long)block * patch.BlockSize;
            var found = new List<(int, byte[])>();
            var sure = new List<(int, byte[])>();
            foreach (var p in patch.Pieces(at, patch.BytesOf(block)).Where(p => p.Own))
            {
                byte[] own = new byte[p.Length];
                patch.Own(p.Source, own);
                sure.Add(((int)(p.At - at), own));
            }
            if (AnchorOf(sure) is var a && a != null) found.Add(a.Value);
            int part = guess.Length / Guesses;
            for (int k = 0; k < Guesses; k++)
                if (AnchorOf(new[] { (k * part, guess[(k * part)..((k + 1) * part)]) }) is var g && g != null && !found.Any(f => f.Item2.AsSpan().SequenceEqual(g.Value.Bytes)))
                    found.Add(g.Value);
            return found;
        }

        /// <summary>every wrong block looked for in the files the image is made of; those found are mapped there (romfs.layers).
        /// The blocks that stay wrong.</summary>
        public static List<int> Recover(UpdatePatch patch, string cfg, List<int> bad, Action<string> log, CancellationToken stop)
        {
            if (bad.Count == 0) return bad;
            if (bad.Count > MaxBlocks)
            {
                log($"  {bad.Count:N0} blocks: too many to look for one by one (the base is not this game's, or is laid out in another way)");
                return bad;
            }
            var found = new Dictionary<int, (uint Source, long At)>();
            using (var image = new RomfsImage(cfg))
            {
                if (image.Layers == null) return bad;
                var wanted = new List<(int Block, int At, byte[] Bytes)>();
                foreach (int b in bad)
                    foreach (var (at, bytes) in Anchors(patch, b, image.Read((long)b * patch.BlockSize, patch.BytesOf(b)))) wanted.Add((b, at, bytes));
                log($"  looking for {wanted.Select(w => w.Block).Distinct().Count()} of the {bad.Count} blocks by their hash");
                for (uint s = 0; s < image.Paths.Length && wanted.Count > 0; s++) Search(patch, image.Source((int)s), s, wanted, found, stop);
            }
            if (found.Count > 0)
            {
                string map = RomfsImage.Lines(cfg)[1];
                var (size, layers) = RomfsFiles.ReadLayers(map);
                var list = layers.ToList();
                foreach (var (b, (source, at)) in found.OrderBy(f => f.Key)) Remap(list, size, (long)b * patch.BlockSize, patch.BytesOf(b), source, at);
                RomfsFiles.WriteLayers(map, size, list);
            }
            using var again = new RomfsImage(cfg);
            byte[] block = new byte[patch.BlockSize];
            var left = bad.Where(b =>
            {
                if (!found.ContainsKey(b)) return true;
                block.AsSpan(again.Read((long)b * patch.BlockSize, block)).Clear();
                return !patch.Matches(b, block);
            }).ToList();
            log($"  {bad.Count - left.Count} of {bad.Count} blocks found");
            return left;
        }

        static void Remap(List<Layer> layers, long size, long from, long length, uint source, long at)
        {
            long to = from + length;
            int first = layers.FindIndex(l => l.At >= from);
            if (first < 0) first = layers.Count;
            int last = RomfsFiles.LayerAt(layers, to);
            var over = layers[last];
            var with = new List<Layer> { new Layer(from, source, at) };
            if (to < size) with.Add(new Layer(to, over.Source, over.Source == Layer.Zeros ? over.Offset : over.Offset + (to - over.At)));
            layers.RemoveRange(first, last + 1 - first);
            layers.InsertRange(first, with);
        }

        /// <summary>one source searched from end to end for all anchors at once: each place where one occurs says where its block
        /// would start, and the hash says whether it does</summary>
        static void Search(UpdatePatch patch, SourceImage source, uint index, List<(int Block, int At, byte[] Bytes)> wanted,
                           Dictionary<int, (uint, long)> found, CancellationToken stop)
        {
            static ulong Key(ReadOnlySpan<byte> at) => BinaryPrimitives.ReadUInt64LittleEndian(at);
            static int Slot(ulong key) => (int)(key * 0x9E3779B97F4A7C15 >> 48);
            var byKey = wanted.GroupBy(w => Key(w.Bytes)).ToDictionary(g => g.Key, g => g.ToArray());
            byte[] some = new byte[0x10000];
            foreach (ulong key in byKey.Keys) some[Slot(key)] = 1;
            var tried = new HashSet<(int, long)>();
            var places = new Dictionary<int, int>();
            byte[] buffer = new byte[Scan + Anchor], block = new byte[patch.BlockSize];
            for (long at = 0; at < source.File.Size && wanted.Count > 0; at += Scan)
            {
                stop.ThrowIfCancellationRequested();
                int parts = Threads, size = 0;
                Parallel.For(0, parts, i =>   // (decrypting takes longer than the search)
                {
                    int from = Scan / parts * i, to = i == parts - 1 ? buffer.Length : Scan / parts * (i + 1);
                    int n = source.Read(at + from, buffer.AsSpan(from, to - from));
                    if (n > 0) lock (some) size = Math.Max(size, from + n);
                });
                var hits = new List<(long, int, int)>();
                Parallel.For(0, parts, i =>
                {
                    int from = Scan / parts * i, to = Math.Min(i == parts - 1 ? Scan : Scan / parts * (i + 1), size - Anchor + 1);
                    for (int p = from; p < to; p++)
                    {
                        ulong key = Key(buffer.AsSpan(p));
                        if (some[Slot(key)] == 0 || !byKey.TryGetValue(key, out var those)) continue;
                        foreach (var w in those)
                            if (buffer.AsSpan(p, Anchor).SequenceEqual(w.Bytes)) lock (hits) hits.Add((at + p - w.At, w.Block, p));
                    }
                });
                foreach (var (start, b, _) in hits.OrderBy(h => h.Item3))
                {
                    if (start < 0 || found.ContainsKey(b) || places.GetValueOrDefault(b) >= MaxPlaces || !tried.Add((b, start))) continue;
                    places[b] = places.GetValueOrDefault(b) + 1;
                    block.AsSpan().Clear();
                    source.Read(start, block.AsSpan(0, patch.BytesOf(b)));
                    if (patch.Matches(b, block)) found[b] = (index, start);
                }
                wanted.RemoveAll(w => found.ContainsKey(w.Block) || places.GetValueOrDefault(w.Block) >= MaxPlaces);
            }
        }

        // ---- what a wrong block holds ---------------------------------------------------------------------------
        /// <summary>romfs.unverified.txt: each wrong block, its place, and what of the game's data it holds; or no file when there
        /// is none. A crash report has a line from it. How many are in files that the game loads (music and movies are heard or
        /// seen when they are wrong, and stop nothing).</summary>
        public static int Report(string cfg, List<int> bad, int blockSize, string report)
        {
            if (bad.Count == 0) { File.Delete(report); return 0; }
            using var image = new RomfsImage(cfg);
            var parts = new List<(long From, long To, bool Loaded, string What)>();
            var files = Listings.Romfs(image);
            parts.Add((0, image.Read(0x48, 8).I64(0), true, "the RomFS's own header and tables"));
            parts.AddRange(files.Where(f => f.Name != "data.arc" && f.Size > 0).Select(f => (f.Offset, f.Offset + f.Size, true, "RomFS file " + f.Name)));
            var arc = files.First(f => f.Name == "data.arc");
            try
            {
                var table = new DataArc(image, arc.Offset);
                void Add(long at, long size, bool loaded, string what) => parts.Add((arc.Offset + at, arc.Offset + at + size, loaded, what));
                Add(0, 0x38, true, "data.arc's header");
                Add(table.TableAt, table.TableEnd - table.TableAt, true, "data.arc's file table");
                var names = new Dictionary<(long, uint), SortedSet<string>>();
                foreach (var (key, d) in table.Paths())
                {
                    if (d.Size == 0) continue;
                    if (!names.TryGetValue((d.Offset, d.Size), out var set)) names[(d.Offset, d.Size)] = set = new SortedSet<string>(StringComparer.Ordinal);
                    set.Add("0x" + key.Path.ToString("x10") + (key.Region > 0 ? " (region " + key.Region + ")" : ""));
                }
                foreach (var d in table.Reachable()) if (d.Size > 0) names.TryAdd((d.Offset, d.Size), null);
                foreach (var ((at, size), paths) in names)
                    Add(at, size, true, $"file data.arc+0x{at:x} (0x{size:x} bytes): " + (paths == null ? "reached by no path of its own" : "path hash40 " + string.Join(", ", paths)));
                foreach (var (key, at, size) in table.Streams())
                    if (size > 0) Add(at, size, false, $"stream data.arc+0x{at:x} (0x{size:x} bytes): hash40 0x{key.Path:x10}" + (key.Variant > 0 ? " (variant " + key.Variant + ")" : "") + ", music or a movie");
            }
            catch (GameFilesException e) { parts.Add((arc.Offset, arc.Offset + arc.Size, true, "data.arc, whose file table could not be read (" + e.Message + ")")); }
            var held = bad.ToDictionary(b => b, b => parts.Where(p => p.From < (b + 1L) * blockSize && (long)b * blockSize < p.To).OrderBy(p => p.Loaded ? 0 : 1).ToList());
            int loaded = held.Values.Count(h => h.Any(p => p.Loaded));
            var lines = new List<string>
            {
                "# 16 KB blocks of the updated RomFS whose bytes are unconfirmed: <block> <image offset>, then what",
                "# each holds, indented: \"loaded\" (the game reads it) or \"listed\" (music, movies, padding)",
                $"# {bad.Count} blocks, {loaded} inside files the game loads",
            };
            foreach (int b in bad)
            {
                lines.Add($"{b} 0x{(long)b * blockSize:x}");
                lines.AddRange(held[b].Count == 0 ? new[] { "  listed no file: padding between files" } : held[b].Select(p => "  " + (p.Loaded ? "loaded " : "listed ") + p.What));
            }
            RomfsFiles.Write(report, lines);
            return loaded;
        }
    }
}
