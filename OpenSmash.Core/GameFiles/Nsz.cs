// SPDX-License-Identifier: GPL-3.0-or-later
// A compressed package (.nsz) made plain (.nsp) once, in dump/nsz: its .ncz entries are contents whose body is compressed with
// zstd (from 0x4000 on, decrypted before), with the keys and counters to encrypt it again in front. tools/nsz.py is the same.
using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading;
using ZstdSharp;

namespace OpenSmash.Core.GameFiles
{
    public static class Nsz
    {
        const int Header = 0x4000;
        sealed record Part(long At, long Size, long Crypto, byte[] Key, byte[] Counter);

        /// <summary>the plain copy of an .nsz in `folder`: made now unless it is there from this very file (its size and time)</summary>
        public static string Plain(string path, string folder, Action<string> log, CancellationToken stop)
        {
            string made = Path.Combine(folder, Path.GetFileNameWithoutExtension(path) + ".nsp"), stamp = made + ".src";
            var info = new FileInfo(path);
            string wanted = info.Length + " " + new DateTimeOffset(info.LastWriteTimeUtc).ToUnixTimeSeconds();
            if (File.Exists(made) && File.Exists(stamp) && File.ReadAllText(stamp).Trim() == wanted) return made;
            log("  " + info.Name + ": compressed (.nsz): making a plain copy in dump/nsz (once, some minutes)");
            Directory.CreateDirectory(folder);
            if (new DriveInfo(Path.GetFullPath(folder)).AvailableFreeSpace < info.Length + info.Length / 10)
                throw new GameFilesException($"There is no room for a plain copy of {info.Name}: it needs more than {info.Length / 1e9:N0} GB in {folder}. Free some space, or use an .nsp of the game.");
            Convert(path, made, stop);
            File.WriteAllText(stamp, wanted + "\n");
            return made;
        }

        public static void Convert(string path, string to, CancellationToken stop)
        {
            string partial = to + ".partial";
            using (var file = new FileImage(path))
            using (var o = File.Create(partial))
            {
                var entries = Listings.Partition(file, 0, false, Path.GetFileName(path));
                string[] names = entries.Select(e => e.Name.EndsWith(".ncz", StringComparison.OrdinalIgnoreCase) ? e.Name.Substring(0, e.Name.Length - 4) + ".nca" : e.Name).ToArray();
                byte[] strings = Encoding.UTF8.GetBytes(string.Concat(names.Select(n => n + "\0")));
                int head = 16 + 24 * entries.Count + strings.Length, room = (head + 0x1F) & ~0x1F;
                byte[] table = new byte[room];
                "PFS0"u8.CopyTo(table);
                BinaryPrimitives.WriteInt32LittleEndian(table.AsSpan(4), entries.Count);
                BinaryPrimitives.WriteInt32LittleEndian(table.AsSpan(8), room - 16 - 24 * entries.Count);
                strings.CopyTo(table, 16 + 24 * entries.Count);
                o.Write(table);
                int name = 0;
                for (int i = 0; i < entries.Count; i++)
                {
                    long at = o.Position;
                    if (names[i] == entries[i].Name) Copy(file, entries[i], o, stop); else Unpack(file, entries[i], o, stop);
                    var row = table.AsSpan(16 + i * 24);
                    BinaryPrimitives.WriteInt64LittleEndian(row, at - room);
                    BinaryPrimitives.WriteInt64LittleEndian(row.Slice(8), o.Position - at);
                    BinaryPrimitives.WriteInt32LittleEndian(row.Slice(16), name);
                    name += Encoding.UTF8.GetByteCount(names[i]) + 1;
                }
                o.Position = 0;
                o.Write(table);
            }
            File.Move(partial, to, true);
        }

        static void Copy(IImage file, Entry entry, Stream o, CancellationToken stop)
        {
            for (long done = 0; done < entry.Size;)
            {
                stop.ThrowIfCancellationRequested();
                byte[] data = file.Read(entry.Offset + done, Math.Min(4 << 20, entry.Size - done));
                if (data.Length == 0) throw new GameFilesException("the .nsz is incomplete: get the whole file again");
                o.Write(data);
                done += data.Length;
            }
        }

        /// <summary>an entry of a file as a stream</summary>
        sealed class Reader : Stream
        {
            readonly IImage _file; readonly long _from, _size; long _at;
            public Reader(IImage file, long from, long size) { _file = file; _from = from; _size = size; }
            public override int Read(Span<byte> into) { int n = _file.Read(_from + _at, into.Slice(0, (int)Math.Min(into.Length, _size - _at))); _at += n; return n; }
            public override int Read(byte[] into, int at, int count) => Read(into.AsSpan(at, count));
            public override bool CanRead => true;
            public override bool CanSeek => false;
            public override bool CanWrite => false;
            public override long Length => _size;
            public override long Position { get => _at; set => throw new NotSupportedException(); }
            public override void Flush() { }
            public override long Seek(long offset, SeekOrigin origin) => throw new NotSupportedException();
            public override void SetLength(long value) => throw new NotSupportedException();
            public override void Write(byte[] from, int at, int count) => throw new NotSupportedException();
        }

        static void Unpack(IImage file, Entry entry, Stream o, CancellationToken stop)
        {
            o.Write(file.Read(entry.Offset, Header));
            long at = entry.Offset + Header, end = entry.Offset + entry.Size;
            byte[] head = file.Read(at, 16);
            if (head.Length < 16 || !head.AsSpan(0, 8).SequenceEqual("NCZSECTN"u8)) throw new GameFilesException("the .nsz is damaged (" + entry.Name + ")");
            byte[] rows = file.Read(at + 16, head.I64(8) * 64);
            var parts = Enumerable.Range(0, (int)head.I64(8)).Select(i => new Part(rows.I64(i * 64), rows.I64(i * 64 + 8), rows.I64(i * 64 + 16),
                rows[(i * 64 + 32)..(i * 64 + 48)], rows[(i * 64 + 48)..(i * 64 + 56)])).ToList();
            at += 16 + rows.Length;
            long place = Header;
            void Put(Span<byte> data)   // (encrypted again, where the content is)
            {
                foreach (var p in parts.Where(p => p.Crypto is 3 or 4))
                {
                    long from = Math.Max(place, p.At), to = Math.Min(place + data.Length, p.At + p.Size);
                    if (from < to) GameCrypto.Ctr(p.Key, p.Counter, from, data.Slice((int)(from - place), (int)(to - from)));
                }
                o.Write(data);
                place += data.Length;
            }
            byte[] blocks = file.Read(at, 24);
            try
            {
                if (blocks.Length == 24 && blocks.AsSpan(0, 8).SequenceEqual("NCZBLOCK"u8))
                {
                    int size = 1 << blocks[11];
                    long count = blocks.U32(12), whole = blocks.I64(16);
                    byte[] sizes = file.Read(at + 24, count * 4), unpacked = new byte[size];
                    at += 24 + count * 4;
                    using var unpack = new Decompressor();
                    for (long i = 0; i < count; i++)
                    {
                        stop.ThrowIfCancellationRequested();
                        byte[] packed = file.Read(at, sizes.U32(i * 4));
                        at += packed.Length;
                        int wanted = (int)(i == count - 1 ? Math.Min(size, Header + whole - place) : size);
                        if (packed.Length >= wanted) Put(packed);   // (stored as it is)
                        else Put(unpacked.AsSpan(0, unpack.Unwrap(packed, unpacked)));
                    }
                    return;
                }
                using var stream = new DecompressionStream(new Reader(file, at, end - at));
                byte[] buffer = new byte[1 << 20];
                for (int n; (n = stream.Read(buffer, 0, buffer.Length)) > 0;) { stop.ThrowIfCancellationRequested(); Put(buffer.AsSpan(0, n)); }
            }
            catch (Exception e) when (e is ZstdException || e is EndOfStreamException) { throw new GameFilesException("the .nsz is damaged or incomplete (" + entry.Name + "): get the whole file again", e); }
        }
    }
}
