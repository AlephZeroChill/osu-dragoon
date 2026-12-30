// SPDX-License-Identifier: GPL-3.0-or-later
// The update's patch put over the player's game. When that is the original release, the patch says where every piece is.
// A console dumps the game with an earlier update merged in, though, and then the patch's places point nowhere useful: but
// every piece it asks for is data of the original release, which the merged game still has, moved file by file. So the pieces
// are found again:
//   1. data.arc's file tables (of both versions) give every file's place in the new image and in the base: a new file inside a
//      base piece takes its bytes from the same file there, or else from any file of the same sizes; music and movies likewise,
//      and the padding between files from its neighbours, or zeros;
//   2. every 16 KB block of the new image has a hash in the update, so each choice is checked. A block that does not match is
//      solved again with more candidates: the shift of the nearest confirmed data in the original's own order, the same bytes
//      elsewhere in the new image, zeros - for one piece, then for several at once;
//   3. the few still wrong are looked for by their hash (UpdateCheck.Recover).
// tools/update.py is the same in Python, with what this came to for the versions that players have.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Threading;
using System.Threading.Tasks;

namespace OpenSmash.Core.GameImport
{
    public sealed class UpdateOverBase : IDisposable
    {
        enum From : byte { Zeros, Base, Update }
        /// <summary>where a piece's bytes come from: the base's file at (its place in the new section + Value), the update's own at Value, or zeros</summary>
        readonly record struct Choice(From From, long Value);
        static readonly Choice Zeros = new Choice(From.Zeros, 0);

        /// <summary>[At, End) of the new section. Own: the update's bytes from Source on; else the original's from Source on, found
        /// in the base by one of the Candidates</summary>
        sealed class Part
        {
            public long At, End, Source;
            public bool Own;
            public List<Choice> Candidates = new List<Choice>();
            public Choice? Pick;

            public Choice Best => Pick ?? (Candidates.Count > 0 ? Candidates[0] : Zeros);

            /// <summary>cut there: this keeps the front, the new one has the rest</summary>
            public Part Split(long at)
            {
                Choice Moved(Choice c) => c.From == From.Update ? c with { Value = c.Value + (at - At) } : c;
                var rest = new Part { At = at, End = End, Own = Own, Source = Source + (at - At), Candidates = Candidates.Select(Moved).ToList(), Pick = Pick is Choice p ? Moved(p) : null };
                End = at;
                return rest;
            }
        }

        readonly UpdatePatch _patch;
        readonly RomfsImage _base;
        readonly KeySet _keys;
        readonly long _nca;       // (where the base's NCA starts in its file)
        readonly Action<string> _log;
        readonly CancellationToken _stop;
        List<Part> _parts = new List<Part>();
        long[] _starts = Array.Empty<long>();

        public UpdateOverBase(UpdatePatch patch, string baseCfg, KeySet keys, long nca, Action<string> log, CancellationToken stop)
        {
            _patch = patch; _keys = keys; _nca = nca; _log = log; _stop = stop;
            _base = new RomfsImage(baseCfg);
            if (_base.Layers != null) { _base.Dispose(); throw new GameFilesException("the game's data is an update already: give the game's own"); }
        }

        public void Dispose() => _base.Dispose();
        SourceImage BaseFile => _base.Source(0);

        void Set(List<Part> parts) { _parts = parts; _starts = parts.Select(p => p.At).ToArray(); }

        // ---- the original release itself -----------------------------------------------------------------------
        /// <summary>where the base's data section starts in its file, which the patch counts from; null when the file is not an NCA</summary>
        long? BaseSection()
        {
            try
            {
                using var nca = Open();
                var s = nca.Section(0);
                return s == null || s.HashType != 3 || nca.Base + s.Start + s.DataOffset != _base.Base ? null : nca.Base + s.Start;
            }
            catch (GameFilesException) { return null; }
        }

        Nca Open()
        {
            using var file = new FileImage(_base.Paths[0]);
            return new Nca(_base.Paths[0], _keys, _nca, _nca != 0 ? Package.Tickets(file) : null);
        }

        /// <summary>the pieces as the patch has them: the original's at their places in the base's section</summary>
        void ExactParts(long section)
        {
            var parts = new List<Part>();
            foreach (var p in _patch.Pieces(_patch.ImageAt, _patch.ImageSize))
            {
                var part = new Part { At = p.At, End = p.At + p.Length, Own = p.Own, Source = p.Source };
                if (!p.Own) part.Pick = new Choice(From.Base, section + p.Source - p.At);
                parts.Add(part);
            }
            Set(parts);
        }

        /// <summary>whether the base is the release that the patch was made for: 256 blocks across the image have the update's hashes</summary>
        bool IsOriginal(long section)
        {
            ExactParts(section);
            var blocks = _parts.Where(p => !p.Own).Select(p => (int)((p.At - _patch.ImageAt) / _patch.BlockSize)).Distinct().OrderBy(b => b).ToArray();
            int step = Math.Max(1, blocks.Length / 256);
            return blocks.Length > 0 && Enumerable.Range(0, (blocks.Length + step - 1) / step).All(i => Right(blocks[i * step], null));
        }

        // ---- checking a block ------------------------------------------------------------------------------------
        void Bytes(Part p, long from, Span<byte> into, Choice choice)
        {
            if (p.Own) { _patch.Own(p.Source + (from - p.At), into); return; }
            switch (choice.From)
            {
                case From.Base: into.Slice(BaseFile.Read(from + choice.Value, into)).Fill(0xFE); break;   // (nothing there: no right bytes)
                case From.Update: _patch.Own(choice.Value + (from - p.At), into); break;
                default: into.Clear(); break;
            }
        }

        /// <summary>the parts that a block has something of</summary>
        List<int> PartsOf(int block)
        {
            long from = _patch.ImageAt + (long)block * _patch.BlockSize, to = Math.Min(from + _patch.BlockSize, _patch.ImageAt + _patch.ImageSize);
            var found = new List<int>();
            for (int k = Math.Max(0, UpdatePatch.Before(_starts, from)); k < _parts.Count && _parts[k].At < to; k++) found.Add(k);
            return found;
        }

        [ThreadStatic] static byte[] _block;

        /// <summary>whether a block has the update's hash with these choices, the others as they are</summary>
        bool Right(int block, IReadOnlyDictionary<int, Choice> choices)
        {
            if (_block == null || _block.Length != _patch.BlockSize) _block = new byte[_patch.BlockSize];
            long from = _patch.ImageAt + (long)block * _patch.BlockSize, to = Math.Min(from + _patch.BlockSize, _patch.ImageAt + _patch.ImageSize);
            _block.AsSpan().Clear();
            foreach (int k in PartsOf(block))
            {
                var p = _parts[k];
                long a = Math.Max(from, p.At), e = Math.Min(to, p.End);
                Bytes(p, a, _block.AsSpan((int)(a - from), (int)(e - a)), choices != null && choices.TryGetValue(k, out var c) ? c : p.Best);
            }
            return _patch.Matches(block, _block);
        }

        /// <summary>the candidates that give different bytes for a part in this block</summary>
        List<Choice> Different(int k, int block, IEnumerable<Choice> candidates)
        {
            var p = _parts[k];
            long at = _patch.ImageAt + (long)block * _patch.BlockSize, a = Math.Max(at, p.At), e = Math.Min(at + _patch.BlockSize, Math.Min(_patch.ImageAt + _patch.ImageSize, p.End));
            byte[] bytes = new byte[e - a];
            var seen = new HashSet<string>();
            var found = new List<Choice>();
            foreach (var c in candidates)
            {
                Bytes(p, a, bytes, c);
                if (seen.Add(Convert.ToHexString(SHA256.HashData(bytes)))) found.Add(c);
            }
            return found;
        }

        // ---- 1. the two data.arc's -------------------------------------------------------------------------------
        /// <summary>the new image, with what comes from the original read by `original` (its place there, the place in the section)</summary>
        sealed class NewImage : IImage
        {
            public UpdatePatch Patch;
            public long At;
            public Func<long, long, long> Original;   // -> where in the base's file
            public IImage Base;
            public int Read(long offset, Span<byte> into)
            {
                foreach (var p in Patch.Pieces(At + offset, into.Length))
                {
                    var part = into.Slice((int)(p.At - At - offset), (int)p.Length);
                    if (p.Own) Patch.Own(p.Source, part);
                    else part.Slice(Base.Read(Original(p.Source, p.At), part)).Clear();
                }
                return into.Length;
            }
        }

        sealed class Extent { public long Size; public List<long> Places = new List<long>(); public HashSet<(long, long)> Sizes = new HashSet<(long, long)>(); }
        readonly Dictionary<long, Extent> _files = new Dictionary<long, Extent>();             // (a file's start in the new section -> its places in the base)
        readonly Dictionary<(long, long), List<long>> _bySizes = new Dictionary<(long, long), List<long>>();   // (sizes -> starts in the new section)
        long[] _fileStarts;

        void ReadTables()
        {
            // the RomFS's header, and data.arc's, may be the original's data too: read at the same place of the base's until the
            // pieces are found (everything is checked in the end)
            var image = new NewImage { Patch = _patch, At = _patch.ImageAt, Base = BaseFile, Original = (_, at) => _base.Base + (at - _patch.ImageAt) };
            long arcNew = _patch.ImageAt + DataArc.In(image).Offset, arcOld = _base.Base + DataArc.In(_base).Offset;
            long original = 0;
            foreach (var p in _patch.Pieces(arcNew, 0x1000)) if (!p.Own) { original = p.Source - (p.At - arcNew); break; }
            var fresh = new DataArc(new NewImage { Patch = _patch, At = arcNew, Base = BaseFile, Original = (source, _) => arcOld + (source - original) }, 0);
            var old = new DataArc(_base, arcOld - _base.Base);
            _log($"  data.arc {DataArc.Text(fresh.Version)} over the game's {DataArc.Text(old.Version)}: finding every file's data");

            var oldPaths = new Dictionary<(long, int), Stored>();
            foreach (var (key, d) in old.Paths()) oldPaths[key] = d;
            var oldStreams = new Dictionary<(long, int), (long Offset, long Size)>();
            foreach (var (key, offset, size) in old.Streams()) oldStreams[key] = (offset, size);
            var places = new Dictionary<(long, long), HashSet<long>>();
            void Place(long stored, long size, long offset)
            {
                if (stored == 0) return;
                if (!places.TryGetValue((stored, size), out var set)) places[(stored, size)] = set = new HashSet<long>();
                set.Add(arcOld + offset);
            }
            foreach (var d in old.Reachable().Concat(oldPaths.Values)) Place(d.Size, d.Unpacked, d.Offset);
            foreach (var s in oldStreams.Values) Place(s.Size, s.Size, s.Offset);
            var bySizes = places.ToDictionary(p => p.Key, p => p.Value.OrderBy(o => o).ToArray());

            Extent At(long offset)
            {
                if (!_files.TryGetValue(arcNew + offset, out var e)) _files[arcNew + offset] = e = new Extent();
                return e;
            }
            var paths = new Dictionary<(long, int), Stored>();
            foreach (var (key, d) in fresh.Paths()) paths[key] = d;
            foreach (var (key, d) in paths)
            {
                if (d.Size == 0) continue;
                var e = At(d.Offset);
                if (oldPaths.TryGetValue(key, out var t) && t.Size == d.Size && !e.Places.Contains(arcOld + t.Offset)) e.Places.Add(arcOld + t.Offset);
                e.Sizes.Add((d.Size, d.Unpacked));
            }
            var streams = new Dictionary<(long, int), (long Offset, long Size)>();
            foreach (var (key, offset, size) in fresh.Streams()) streams[key] = (offset, size);
            foreach (var (key, s) in streams)
            {
                if (s.Size == 0) continue;
                var e = At(s.Offset);
                if (oldStreams.TryGetValue(key, out var t) && t.Size == s.Size && !e.Places.Contains(arcOld + t.Offset)) e.Places.Add(arcOld + t.Offset);
                e.Sizes.Add((s.Size, s.Size));
            }
            foreach (var d in fresh.Reachable()) if (d.Size > 0) At(d.Offset).Sizes.Add((d.Size, d.Unpacked));
            foreach (var (at, e) in _files)
            {
                e.Size = e.Sizes.Max(s => s.Item1);
                var seen = new HashSet<long>(e.Places);
                foreach (var sizes in e.Sizes.OrderBy(s => s))
                {
                    if (bySizes.TryGetValue(sizes, out var those)) foreach (long o in those) if (seen.Add(o)) e.Places.Add(o);
                    if (!_bySizes.TryGetValue(sizes, out var starts)) _bySizes[sizes] = starts = new List<long>();
                    starts.Add(at);
                }
            }
            _fileStarts = _files.Keys.OrderBy(k => k).ToArray();
        }

        void PartsByFile()
        {
            var parts = new List<Part>();
            foreach (var p in _patch.Pieces(_patch.ImageAt, _patch.ImageSize))
            {
                long from = p.At, to = p.At + p.Length;
                if (p.Own) { parts.Add(new Part { At = from, End = to, Own = true, Source = p.Source }); continue; }
                int j = Array.BinarySearch(_fileStarts, from);
                if (j < 0) j = ~j;
                while (j > 0 && _fileStarts[j - 1] + _files[_fileStarts[j - 1]].Size > from) j--;
                var found = new List<(long At, long End, List<Choice> Shifts)>();
                long at = from;
                for (; j < _fileStarts.Length && _fileStarts[j] < to; j++)
                {
                    long start = _fileStarts[j];
                    var e = _files[start];
                    if (start + e.Size <= at) continue;
                    long a = Math.Max(at, start), end = Math.Min(to, start + e.Size);
                    if (a > at) found.Add((at, a, null));
                    found.Add((a, end, e.Places.Select(o => new Choice(From.Base, o - start)).ToList()));
                    at = end;
                }
                if (at < to) found.Add((at, to, null));
                for (int q = 0; q < found.Count; q++)
                {
                    var (a, end, shifts) = found[q];
                    if (shifts == null)   // (padding between files: as its neighbours, or zeros)
                    {
                        shifts = new List<Choice>();
                        foreach (int r in new[] { q - 1, q + 1 })
                            if (r >= 0 && r < found.Count && found[r].Shifts != null) foreach (var c in found[r].Shifts.Take(2)) if (!shifts.Contains(c)) shifts.Add(c);
                        shifts.Add(Zeros);
                    }
                    parts.Add(new Part { At = a, End = end, Source = p.Source + (a - from), Candidates = shifts });
                }
            }
            Set(parts);
        }

        // ---- 2. every block checked ------------------------------------------------------------------------------
        static IEnumerable<Choice[]> Combinations(IReadOnlyList<List<Choice>> options)
        {
            var at = new int[options.Count];
            while (true)
            {
                yield return at.Select((i, k) => options[k][i]).ToArray();
                int n = options.Count - 1;
                while (n >= 0 && ++at[n] == options[n].Count) at[n--] = 0;
                if (n < 0) yield break;
            }
        }

        static double Space(IEnumerable<List<Choice>> options) => options.Aggregate(1.0, (n, o) => n * o.Count);

        static Dictionary<int, Choice> With(IReadOnlyList<int> parts, IReadOnlyList<Choice> choices)
        {
            var d = new Dictionary<int, Choice>();
            for (int i = 0; i < parts.Count; i++) d[parts[i]] = choices[i];
            return d;
        }

        /// <summary>every block with each part's first choice; one that fails tries the combinations of its parts that are not decided
        /// yet. The first block in which a part is right decides it. The blocks that stay wrong.</summary>
        List<int> FirstPass()
        {
            const int AtOnce = 4096;
            var decided = new bool[_parts.Count];
            var bad = new List<int>();
            for (int first = 0; first < _patch.Blocks; first += AtOnce)
            {
                int count = Math.Min(AtOnce, _patch.Blocks - first), from = first;
                var right = new bool[count];
                // (several blocks at once with the choices as they are; a part decided otherwise meanwhile: its later blocks again)
                Parallel.For(0, count, new ParallelOptions { MaxDegreeOfParallelism = UpdateCheck.Threads, CancellationToken = _stop }, i => right[i] = Right(from + i, null));
                var changed = new HashSet<int>();
                for (int i = 0; i < count; i++)
                {
                    int b = first + i;
                    var parts = PartsOf(b);
                    var open = parts.Where(k => !_parts[k].Own && !decided[k]).ToList();
                    var picks = new Dictionary<int, Choice>();
                    if (!(changed.Count > 0 && parts.Any(changed.Contains) ? Right(b, null) : right[i]))
                    {
                        var options = open.Select(k => Different(k, b, _parts[k].Candidates) is var o && o.Count > 0 ? o : new List<Choice> { Zeros }).ToList();
                        picks = null;
                        if (Space(options) <= 50000)
                            foreach (var combination in Combinations(options))
                                if (Right(b, With(open, combination))) { picks = With(open, combination); break; }
                        if (picks == null) { bad.Add(b); continue; }
                    }
                    foreach (int k in open)
                    {
                        var pick = picks.TryGetValue(k, out var c) ? c : _parts[k].Best;
                        if (pick != _parts[k].Best) changed.Add(k);
                        _parts[k].Pick = pick;
                        decided[k] = true;
                    }
                }
                if (first / 0x10000 != (first + count) / 0x10000) _log($"  checked {(first + count) * 100L / _patch.Blocks}% of the game's data, {bad.Count:N0} blocks not found yet");
            }
            return bad;
        }

        /// <summary>each wrong block on its own, with more candidates, until no more can be solved</summary>
        List<int> Solve(List<int> bad)
        {
            var cuts = new SortedSet<long>();
            foreach (int b in bad)
            {
                long at = _patch.ImageAt + (long)b * _patch.BlockSize;
                cuts.Add(at);
                cuts.Add(Math.Min(at + _patch.BlockSize, _patch.ImageAt + _patch.ImageSize));
            }
            long[] cut = cuts.ToArray();
            var parts = new List<Part>();
            foreach (var part in _parts)
            {
                var p = part;
                for (int i = UpdatePatch.Before(cut, p.At) + 1; i < cut.Length && cut[i] < p.End; i++) { var rest = p.Split(cut[i]); parts.Add(p); p = rest; }
                parts.Add(p);
            }
            Set(parts);
            var wrong = new HashSet<int>(bad);
            for (int round = 1; round < 6 && bad.Count > 0; round++)
            {
                var sure = _parts.Where(p => !p.Own && p.Pick is { From: From.Base } && !wrong.Contains((int)((p.At - _patch.ImageAt) / _patch.BlockSize)))
                                 .Select(p => (p.Source, Shift: p.Pick.Value.Value + p.At - p.Source)).OrderBy(p => p).ToArray();
                long[] sources = sure.Select(p => p.Source).ToArray();
                var still = new List<int>();
                foreach (int b in bad)
                {
                    _stop.ThrowIfCancellationRequested();
                    if (SolveBlock(b, sure, sources, wrong)) wrong.Remove(b); else still.Add(b);
                }
                _log($"  {bad.Count - still.Count:N0} more blocks found, {still.Count:N0} left");
                if (still.Count == bad.Count) break;
                bad = still;
            }
            return bad;
        }

        /// <summary>the shifts of the confirmed data nearest to a part in the original release's own order</summary>
        static IEnumerable<Choice> Nearby(Part p, (long Source, long Shift)[] sure, long[] sources, int width = 8)
        {
            int i = UpdatePatch.Before(sources, p.Source);
            for (int j = i - width; j <= i + width; j++)
                if (j >= 0 && j < sure.Length) yield return new Choice(From.Base, p.Source + sure[j].Shift - p.At);
        }

        /// <summary>the same bytes elsewhere in the new image (in a file of the same sizes), confirmed there</summary>
        List<Choice> Duplicates(Part p, HashSet<int> wrong)
        {
            var found = new List<Choice>();
            for (int i = UpdatePatch.Before(_fileStarts, p.At); i >= 0 && _fileStarts[i] > p.At - 0x400000 && found.Count < 40; i--)
            {
                long start = _fileStarts[i];
                foreach (var sizes in _files[start].Sizes.OrderBy(s => s))
                {
                    if (start > p.At || p.End > start + sizes.Item1) continue;
                    foreach (long other in _bySizes[sizes])
                    {
                        long a = other + (p.At - start);
                        int j = UpdatePatch.Before(_starts, a);
                        if (other == start || j < 0 || _parts[j].End < a + (p.End - p.At) || wrong.Contains((int)((a - _patch.ImageAt) / _patch.BlockSize))) continue;
                        var t = _parts[j];
                        Choice c;
                        if (t.Own) c = new Choice(From.Update, t.Source + (a - t.At));
                        else if (t.Pick is { From: From.Base } pick) c = new Choice(From.Base, a + pick.Value - p.At);
                        else continue;
                        if (!found.Contains(c)) found.Add(c);
                    }
                }
            }
            return found;
        }

        bool SolveBlock(int b, (long, long)[] sure, long[] sources, HashSet<int> wrong)
        {
            var those = PartsOf(b).Where(k => !_parts[k].Own).ToList();
            var options = new Dictionary<int, List<Choice>>();
            foreach (int k in those)
            {
                var p = _parts[k];
                var all = (p.Pick is Choice own ? new[] { own } : Array.Empty<Choice>()).Concat(p.Candidates).Concat(Nearby(p, sure, sources)).Concat(Duplicates(p, wrong)).Append(Zeros);
                options[k] = Different(k, b, all.Distinct());
            }
            bool Accept(Dictionary<int, Choice> picks)
            {
                if (!Right(b, picks)) return false;
                foreach (var (k, c) in picks) _parts[k].Pick = c;
                return true;
            }
            var now = those.ToDictionary(k => k, k => options[k][0]);
            if (Accept(now)) return true;
            // one shift for all of the block's parts (files that lie together moved together)
            foreach (long shift in those.SelectMany(k => options[k].Where(c => c.From == From.Base).Select(c => _parts[k].At + c.Value - _parts[k].Source)).Distinct())
                if (Accept(those.ToDictionary(k => k, k => new Choice(From.Base, _parts[k].Source + shift - _parts[k].At)))) return true;
            // one, two, then three parts at a time, within a number of tries
            double budget = 200000;
            for (int n = 1; n <= 3; n++)
                foreach (var some in Choose(those, n))
                {
                    var open = some.Select(k => options[k]).ToList();
                    double space = Space(open);
                    if (space > 20000) continue;
                    foreach (var combination in Combinations(open))
                    {
                        var picks = new Dictionary<int, Choice>(now);
                        for (int i = 0; i < some.Length; i++) picks[some[i]] = combination[i];
                        if (Accept(picks)) return true;
                    }
                    if ((budget -= space) < 0) return false;
                }
            return false;
        }

        static IEnumerable<int[]> Choose(List<int> from, int n)
        {
            if (n > from.Count) yield break;
            var at = Enumerable.Range(0, n).ToArray();
            while (true)
            {
                yield return at.Select(i => from[i]).ToArray();
                int k = n - 1;
                while (k >= 0 && at[k] == from.Count - n + k) k--;
                if (k < 0) yield break;
                at[k]++;
                for (int m = k + 1; m < n; m++) at[m] = at[m - 1] + 1;
            }
        }

        // ---- 3. the result ---------------------------------------------------------------------------------------
        /// <summary>the image's layers: source 0 is the base's file, 1 the update's (own: what its bytes' places count from there)</summary>
        List<Layer> Layers(long own)
        {
            var layers = new List<Layer>();
            foreach (var p in _parts)
            {
                long at = p.At - _patch.ImageAt;
                var best = p.Best;   // (one never confirmed: the best guess)
                var layer = p.Own ? new Layer(at, 1, own + p.Source) : best.From == From.Update ? new Layer(at, 1, own + best.Value)
                          : best.From == From.Base ? new Layer(at, 0, p.At + best.Value) : new Layer(at, Layer.Zeros, 0);
                if (layers.Count > 0 && layers[^1] is var last && last.Source == layer.Source && (layer.Source == Layer.Zeros || last.Offset + (at - last.At) == layer.Offset)) continue;
                layers.Add(layer);
            }
            return layers;
        }

        /// <summary>pieces of the update's data for romfs.crypt, spread over it, with its first and last region: the game looks at
        /// them at each start, and says so when the file is another one (as tools/update.py patch_samples)</summary>
        static List<(long, int)> Samples(long start, long end, List<CryptRegion> regions)
        {
            const int Count = 64, Size = 4096;
            var at = new SortedSet<long>(Enumerable.Range(0, Count).Select(i => end * i / Count)) { Math.Max(0, end - Size) };
            if (regions.Count > 0) at.UnionWith(new[] { regions[0].From - start, regions[^1].From - start, Math.Max(0, regions[0].To - start - Size) });
            return at.Where(a => a < end).Select(a => (start + a, (int)Math.Min(Size, end - a))).ToList();
        }

        /// <summary>The game's data with its update: romfs.cfg, romfs.layers and romfs.crypt in `modules`, over the base that `baseCfg`
        /// names (`nca`: where its NCA starts in its file). Nothing is copied: both files are read where they are. The number of
        /// blocks that could not be confirmed (romfs.unverified.txt lists them).</summary>
        public static int Apply(UpdatePatch patch, string baseCfg, KeySet keys, long nca, string modules, bool checkAll, Action<string> log, CancellationToken stop)
        {
            using var over = new UpdateOverBase(patch, baseCfg, keys, nca, log, stop);
            bool original = over.BaseSection() is long section && over.IsOriginal(section);
            if (original) log("  the game is the release that the update was made for");
            else
            {
                log("  the game has an earlier update merged in: finding its data again, checked against the update's hashes (some minutes)");
                over.ReadTables();
                over.PartsByFile();
                var wrong = over.FirstPass();
                if (wrong.Count > 0) over.Solve(wrong);
            }
            string cfg = Path.Combine(modules, "romfs.cfg"), map = Path.GetFullPath(Path.Combine(modules, "romfs.layers")), report = Path.Combine(modules, "romfs.unverified.txt");
            string update = Path.GetFullPath(patch.Nca.File.Path);
            long own = patch.Nca.Base + patch.Data.Start;
            long end = over._parts.Where(p => p.Own || p.Pick is { From: From.Update }).Max(p => (p.Own ? p.Source : p.Pick.Value.Value) + (p.End - p.At));
            var regions = new List<CryptRegion>();
            if (!patch.Data.Plain)
                for (int k = 0; k < patch.RegionAt.Length && patch.RegionAt[k] < end; k++)
                {
                    long to = Math.Min(end, patch.RegionTo(k));
                    if (to > patch.RegionAt[k]) regions.Add(new CryptRegion(own + patch.RegionAt[k], own + to, patch.Nca.Base, patch.Nca.BodyKey, patch.CounterOf(k)));
                }
            RomfsFiles.AddCrypt(cfg, update, patch.Nca.Base, regions, Samples(own, end, regions));
            RomfsFiles.WriteLayers(map, patch.ImageSize, over.Layers(own));
            RomfsFiles.Write(cfg, new[] { "layered", map, over._base.Paths[0], update });
            File.Delete(Path.Combine(modules, "romfs_patch.bin"));   // (an older version's copy of the update)
            File.Delete(Path.Combine(modules, "romfs.verify_pending"));   // (tools/update.py's: its check is done here)
            if (original && !checkAll) { File.Delete(report); return 0; }
            var bad = UpdateCheck.Recover(patch, cfg, UpdateCheck.Verify(patch, cfg, log, stop), log, stop);
            int loaded = UpdateCheck.Report(cfg, bad, patch.BlockSize, report);
            if (bad.Count > 0)
                log($"  WARNING: {bad.Count:N0} blocks of 16 KB of the game's data ({loaded:N0} of them inside files the game loads) could not be confirmed against " +
                    "the update's hashes: the game given as the base has an earlier update merged in. dump/modules/romfs.unverified.txt lists them. The game " +
                    "is set up all the same; if it crashes while loading, the crash may come from these blocks (every crash report says so). The game's original " +
                    "release (1.0.0) with the 13.0.5 update next to it, or a dump with 13.0.5 merged in, gives data with every block confirmed.");
            return bad.Count;
        }
    }
}
