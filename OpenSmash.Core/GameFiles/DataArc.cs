// SPDX-License-Identifier: GPL-3.0-or-later
// data.arc, the one big file in the game's data: which version it is, and where its files and streams lie (tools/arc.py has
// the same in Python, and its layout). Only 13.0.5's form of its tables is read; early releases have others.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using ZstdSharp;

namespace OpenSmash.Core.GameImport
{
    /// <summary>where a file's data is in data.arc, its size there and unpacked</summary>
    public readonly record struct Stored(long Offset, uint Size, uint Unpacked);

    public sealed class DataArc
    {
        const long Magic = unchecked((long)0xABCDEF9876543210), OriginalFileData = 0x8824AF68;
        const uint ZstdTable = 0x10, VersionedTable = 0x2992DD4;   // (the table's header when it is compressed; one with a version is this long)
        const int VersionField = 60;
        const string Damaged = "This copy of the game looks damaged or incomplete ({0}). Copy the game's files again.";

        readonly byte[] _t;
        readonly Dictionary<string, (long At, int Size, long Count)> _tables = new Dictionary<string, (long, int, long)>();
        readonly long _files;
        readonly int _regions;
        readonly long _bucketTable;
        readonly uint _buckets;
        public readonly uint Version;
        /// <summary>data.arc's own header and its file table, as places in it</summary>
        public readonly long TableAt, TableEnd;

        /// <summary>data.arc in an image of the game's data: where it starts, and its size</summary>
        public static Entry In(IImage image)
        {
            foreach (var e in Listings.Romfs(image)) if (e.Name == "data.arc") return e;
            throw new GameFilesException("there is no data.arc in the game's data");
        }

        static (long[] Header, byte[] Table) Head(IImage image, long at)
        {
            byte[] h = image.Read(at, 0x38);
            if (h.Length < 0x38 || h.I64(0) != Magic) throw new GameFilesException(string.Format(Damaged, "data.arc does not begin as the game's does"));
            var header = Enumerable.Range(0, 7).Select(i => h.I64(i * 8)).ToArray();
            byte[] table = image.Read(at + header[4], 16);
            if (table.Length < 16 || table.U32(0) < ZstdTable && table.U32(8) == 0) throw new GameFilesException(string.Format(Damaged, "data.arc's file table is not there"));
            return (header, table);
        }

        static bool Known(long[] header, byte[] table) => table.U32(0) == ZstdTable && header[2] >= OriginalFileData && table.U32(4) >= VersionedTable;

        /// <summary>the version field of data.arc at `at` (0x0D0005 for 13.0.5), from the table's start alone; null for an early
        /// release's, which has none</summary>
        public static uint? ReadVersion(IImage image, long at)
        {
            var (header, table) = Head(image, at);
            if (!Known(header, table)) return null;
            byte[] packed = image.Read(at + header[4] + table.U32(0), Math.Min(table.U32(8), 0x40000)), start = new byte[VersionField + 4];
            try
            {
                using var stream = new DecompressionStream(new MemoryStream(packed));
                stream.ReadExactly(start);
            }
            catch (Exception e) when (e is ZstdException || e is EndOfStreamException)
            {
                throw new GameFilesException(string.Format(Damaged, "data.arc's file table could not be decompressed"), e);
            }
            return start.U32(VersionField);
        }

        public static string Text(uint version) => (version >> 16) + "." + (version >> 8 & 0xFF) + "." + (version & 0xFF);

        public DataArc(IImage image, long at)
        {
            var (header, head) = Head(image, at);
            if (!Known(header, head))
                throw new GameFilesException("This game data is not version 13.0.5's: OpenSmash needs version 13.0.5 of the game. Put the game's 13.0.5 " +
                                             "update (an .nsp file) next to the game and set it up again.");
            _files = header[2];
            TableAt = header[4];
            TableEnd = header[4] + head.U32(0) + head.U32(8);
            try
            {
                using var unpack = new Decompressor();
                _t = new byte[head.U32(4)];
                if (unpack.Unwrap(image.Read(at + header[4] + head.U32(0), head.U32(8)), _t) != _t.Length) throw new ZstdException(ZstdSharp.Unsafe.ZSTD_ErrorCode.ZSTD_error_srcSize_wrong, "too short");
            }
            catch (ZstdException e) { throw new GameFilesException(string.Format(Damaged, "data.arc's file table could not be decompressed"), e); }

            uint N(int i) => _t.U32(i * 4);
            uint paths = N(1), infoIndices = N(2), folders = N(3), offsets = N(4), children = N(5), infos = N(6), infoToDatas = N(7), datas = N(8), offsets2 = N(9), datas2 = N(10);
            _regions = _t[56];
            Version = _t.U32(VersionField);
            uint moreFolders = _t.U32(64), moreInfos = _t.U32(76), more2 = _t.U32(80), moreDatas = _t.U32(84);
            long o = 0x58 + _regions * 12;
            uint quick = _t.U32(o), streams = _t.U32(o + 4), streamIndices = _t.U32(o + 8), streamDatas = _t.U32(o + 12);
            o += 16 + quick * 12L;
            void Table(string name, long count, int size) { _tables[name] = (o, size, count); o += count * size; }
            Table("stream_hash_to_entry", streams, 8);
            Table("stream_entries", streams, 12);
            Table("stream_indices", streamIndices, 4);
            Table("stream_datas", streamDatas, 16);
            uint groups = _t.U32(o), buckets = _t.U32(o + 4);
            _bucketTable = o + 8;
            _buckets = buckets;
            o += 8 + buckets * 8L;
            Table("hash_to_path", groups, 8);
            Table("paths", paths, 32);
            Table("info_indices", infoIndices, 8);
            Table("dir_hash_to_info", folders, 8);
            Table("dirs", folders, 0x34);
            Table("folder_offsets", (long)offsets + offsets2 + moreFolders, 0x1C);
            Table("child_hashes", children, 8);
            Table("infos", (long)infos + datas2 + moreInfos, 16);
            Table("info_to_datas", (long)infoToDatas + datas2 + more2, 12);
            Table("datas", (long)datas + datas2 + moreDatas, 16);
        }

        /// <summary>an entry's place in the table's bytes; -1 when it would lie behind them</summary>
        long At(string table, long index)
        {
            var (at, size, _) = _tables[table];
            long p = at + index * size;
            return p + size <= _t.Length ? p : -1;
        }

        long Count(string table) => _tables[table].Count;

        Stored? Data(long infoToData)
        {
            long i = At("info_to_datas", infoToData);
            if (i < 0) return null;
            long folder = At("folder_offsets", _t.U32(i)), data = At("datas", _t.U32(i + 4));
            if (folder < 0 || data < 0) return null;
            return new Stored(_files + _t.I64(folder) + _t.U32(data) * 4L, _t.U32(data + 4), _t.U32(data + 8));
        }

        const long Low40 = (1L << 40) - 1;

        static readonly uint[] CrcTable = MakeCrcTable();
        static uint[] MakeCrcTable()
        {
            var t = new uint[256];
            for (uint i = 0; i < 256; i++)
            {
                uint c = i;
                for (int k = 0; k < 8; k++) c = (c & 1) != 0 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
                t[i] = c;
            }
            return t;
        }

        /// <summary>smash-arc's hash40: (byte length &lt;&lt; 32) | IEEE CRC-32</summary>
        public static ulong Hash40(string text)
        {
            byte[] b = System.Text.Encoding.UTF8.GetBytes(text);
            uint crc = 0xFFFFFFFFu;
            for (int i = 0; i < b.Length; i++) crc = CrcTable[(crc ^ b[i]) & 0xFF] ^ (crc >> 8);
            return ((ulong)b.Length << 32) | (crc ^ 0xFFFFFFFFu);
        }

        /// <summary>locate a file by path (or its hash40) in data.arc: offset, stored size, unpacked size, compressed; null if absent</summary>
        public (long Offset, uint Stored, uint Size, bool Compressed)? Locate(string path) => Locate(Hash40(path));

        public (long Offset, uint Stored, uint Size, bool Compressed)? Locate(ulong hash)
        {
            if (_buckets == 0) return null;
            long bAt = _bucketTable + (long)(hash % _buckets) * 8L;
            if (bAt + 8 > _t.Length) return null;
            long lo = _t.U32(bAt), hi = lo + _t.U32(bAt + 4);
            ulong found = 0;
            bool ok = false;
            while (lo < hi)
            {
                long mid = (lo + hi) / 2;
                long p = At("hash_to_path", mid);
                if (p < 0) return null;
                ulong v = (ulong)_t.I64(p);
                ulong vh = v & (ulong)Low40;
                if (vh == hash) { found = v; ok = true; break; }
                if (vh < hash) lo = mid + 1; else hi = mid;
            }
            if (!ok) return null;
            long pathAt = At("paths", (long)(found >> 40));
            if (pathAt < 0) return null;
            ulong full = (ulong)_t.I64(pathAt);
            long idxAt = At("info_indices", (long)(full >> 40));
            if (idxAt < 0) return null;
            long infoAt = At("infos", _t.U32(idxAt + 4));
            if (infoAt < 0) return null;
            uint toData = _t.U32(infoAt + 8);
            bool regional = (_t.U32(infoAt + 12) & 0x8000) != 0;
            long i2d = At("info_to_datas", regional ? (long)toData + 1 : toData);
            if (i2d < 0) return null;
            long folder = At("folder_offsets", _t.U32(i2d)), data = At("datas", _t.U32(i2d + 4));
            if (folder < 0 || data < 0) return null;
            long off = _files + _t.I64(folder) + _t.U32(data) * 4L;
            uint stored = _t.U32(data + 4), unpacked = _t.U32(data + 8), flags = _t.U32(data + 12);
            return (off, stored, unpacked, (flags & 3) != 0);
        }

        /// <summary>read (and decompress if zstd-compressed) a file from data.arc; null if absent</summary>
        public byte[] Get(IImage image, long arcOffset, string path)
        {
            var where = Locate(path);
            if (where == null) return null;
            var (off, stored, unpacked, compressed) = where.Value;
            byte[] raw = image.Read(arcOffset + off, (int)stored);
            if (!compressed) return raw.Length == unpacked ? raw : null;
            byte[] dst = new byte[unpacked];
            using var unpack = new Decompressor();
            int got = unpack.Unwrap(raw, dst);
            return got == unpacked ? dst : null;
        }

        /// <summary>where the data of every path is (its hash; and the region, for a file that each region has its own of), in the table's order</summary>
        public IEnumerable<((long Path, int Region) Key, Stored Data)> Paths()
        {
            for (long i = 0; i < Count("paths"); i++)
            {
                long at = At("paths", i);
                if (at < 0) yield break;
                long full = _t.I64(at), index = At("info_indices", (long)((ulong)full >> 40));
                long info = index < 0 ? -1 : At("infos", _t.U32(index + 4));
                if (info < 0) continue;
                uint toData = _t.U32(info + 8);
                bool regional = (_t.U32(info + 12) & 0x8000) != 0;   // (an empty entry, then one for each region)
                for (int r = 0; r < (regional ? _regions : 1); r++)
                    if (Data(regional ? (long)toData + 1 + r : toData) is Stored where) yield return ((full & Low40, r), where);
            }
        }

        /// <summary>all data that a file can lead to</summary>
        public IEnumerable<Stored> Reachable()
        {
            for (long i = 0; i < Count("info_to_datas"); i++) if (Data(i) is Stored where) yield return where;
        }

        /// <summary>the music and movies, which lie outside of the files' part: hash and variant, place, size</summary>
        public IEnumerable<((long Path, int Variant) Key, long Offset, long Size)> Streams()
        {
            for (long i = 0; i < Count("stream_entries"); i++)
            {
                long at = At("stream_entries", i);
                if (at < 0) yield break;
                long full = _t.I64(at), index = (long)((ulong)full >> 40);
                uint flags = _t.U32(at + 8);
                for (int r = 0; r < ((flags & 3) == 0 ? 1 : (flags & 1) != 0 ? 14 : 5); r++)
                {
                    if (index + r >= Count("stream_indices")) break;
                    long d = _t.U32(At("stream_indices", index + r));
                    if (d < Count("stream_datas")) { long p = At("stream_datas", d); yield return ((full & Low40, r), _t.I64(p + 8), _t.I64(p)); }
                }
            }
        }
    }
}
