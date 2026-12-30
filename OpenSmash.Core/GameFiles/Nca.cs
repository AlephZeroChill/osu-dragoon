// SPDX-License-Identifier: GPL-3.0-or-later
// The console's file formats, as far as the game needs them: an NCA (one content: the program, its data, its metadata),
// the packages that hold several (.nsp, .xci), and what is inside (an ExeFS, a RomFS). tools/nca.py is the same in Python.
using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using Microsoft.Win32.SafeHandles;

namespace OpenSmash.Core.GameImport
{
    /// <summary>a file somewhere in another one</summary>
    public readonly record struct Entry(string Name, long Offset, long Size);

    /// <summary>something that can be read at any place, by several threads at once</summary>
    public interface IImage
    {
        /// <summary>fills the buffer from there on; the number of bytes there were</summary>
        int Read(long offset, Span<byte> into);
    }

    public static class Images
    {
        /// <summary>size bytes, or fewer at the end</summary>
        public static byte[] Read(this IImage image, long offset, long size)
        {
            if (size < 0 || size > 0x40000000) throw new GameFilesException("a file of the game is damaged (a size of " + size + " bytes)");
            byte[] data = new byte[size];
            int n = image.Read(offset, data);
            if (n < size) Array.Resize(ref data, n);
            return data;
        }

        public static uint U32(this byte[] data, long at) => BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(checked((int)at), 4));
        public static long I64(this byte[] data, long at) => BinaryPrimitives.ReadInt64LittleEndian(data.AsSpan(checked((int)at), 8));

        /// <summary>the UTF-8 text at `at`, up to its zero byte</summary>
        public static string Text(this byte[] data, long at)
        {
            var rest = data.AsSpan(checked((int)at));
            int end = rest.IndexOf((byte)0);
            return Encoding.UTF8.GetString(end < 0 ? rest : rest.Slice(0, end));
        }

        /// <summary>a file inside the image, written to a file of its own</summary>
        public static void CopyTo(this IImage image, Entry entry, string path)
        {
            Directory.CreateDirectory(Path.GetDirectoryName(Path.GetFullPath(path)));
            using var o = File.Create(path);
            for (long done = 0; done < entry.Size;)
            {
                byte[] part = image.Read(entry.Offset + done, Math.Min(4 << 20, entry.Size - done));
                if (part.Length == 0) throw new GameFilesException(entry.Name + ": the file ends before it does (a copy or a download cut short). Get the whole file again.");
                o.Write(part);
                done += part.Length;
            }
        }
    }

    /// <summary>a file on the disk</summary>
    public sealed class FileImage : IImage, IDisposable
    {
        readonly SafeFileHandle _file;
        public string Path { get; }
        public long Size { get; }

        public FileImage(string path)
        {
            Path = path;
            _file = File.OpenHandle(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            Size = RandomAccess.GetLength(_file);
        }

        public int Read(long offset, Span<byte> into)
        {
            int done = 0;
            while (done < into.Length && offset >= 0)
            {
                int n = RandomAccess.Read(_file, into.Slice(done), offset + done);
                if (n == 0) break;
                done += n;
            }
            return done;
        }

        public void Dispose() => _file.Dispose();
    }

    /// <summary>one of an NCA's up to four sections, decrypted as it is read. As an image: its payload (the ExeFS, the RomFS).</summary>
    public sealed class Section : IImage
    {
        readonly Nca _nca;
        public readonly int Index;
        public readonly long Start, End, DataOffset, DataSize;
        public readonly int FsType, HashType, EncType;   // 0 RomFS, 1 files; 2 files, 3 RomFS; 1 none, 3 CTR, 4 an update's (BKTR)
        public readonly byte[] CounterHigh = new byte[8], Header;

        public Section(Nca nca, int index, long start, long end, byte[] header)
        {
            _nca = nca; Index = index; Start = start; End = end; Header = header;
            FsType = header[2]; HashType = header[3]; EncType = header[4];
            for (int i = 0; i < 8; i++) CounterHigh[i] = header[0x147 - i];
            int at = HashType == 2 ? 0x40 : HashType == 3 ? 0x18 + 5 * 0x18 : -1;   // (a list of files, or a RomFS: its last level)
            DataOffset = at < 0 ? 0 : header.I64(at);
            DataSize = at < 0 ? end - start : header.I64(at + 8);
        }

        /// <summary>whether it lies in the file as it is</summary>
        public bool Plain => EncType == 1 || _nca.Plaintext;

        public int Read(long offset, Span<byte> into) => ReadRaw(DataOffset + offset, into, CounterHigh);

        /// <summary>from the section's own start, with this upper half of the counter (an update's differs from region to region)</summary>
        public int ReadRaw(long offset, Span<byte> into, ReadOnlySpan<byte> counterHigh)
        {
            int n = _nca.File.Read(_nca.Base + Start + offset, into);
            if (Plain) return n;
            if (EncType != 3 && EncType != 4) throw new GameFilesException("section " + Index + " is encrypted in a way that the game's are not");
            GameCrypto.Ctr(_nca.BodyKey, counterHigh, Start + offset, into.Slice(0, n));
            return n;
        }
    }

    /// <summary>one content of the game: a file of its own, or one inside a package at `at`</summary>
    public sealed class Nca : IDisposable
    {
        public const int HeaderSize = 0xC00;
        public readonly FileImage File;
        public readonly long Base, Size;
        public readonly bool Plaintext;       // (some dumps store it decrypted, header and all)
        public readonly int ContentType;      // 0 program, 1 metadata, 2 control, 3 manual, 4 data, 5 public data
        public readonly ulong TitleId;
        public readonly byte[] BodyKey;
        public readonly List<Section> Sections = new List<Section>();
        /// <summary>its body is compressed (an .nsz's): only the header can be read</summary>
        public bool Compressed;

        public Nca(string path, KeySet keys, long at = 0, IReadOnlyDictionary<string, byte[]> tickets = null)
        {
            File = new FileImage(path);
            Base = at;
            try
            {
                byte[] raw = File.Read(at, HeaderSize);
                if (raw.Length < HeaderSize) throw new GameFilesException("the file is too short for a file of the game");
                Plaintext = IsNca3(raw);
                byte[] headerKey = keys.Prod("header_key") ?? throw new GameFilesException("prod.keys has no header_key");
                byte[] h = Plaintext ? raw : GameCrypto.DecryptHeader(headerKey, raw);
                if (!IsNca3(h)) throw new GameFilesException("not a file of a Switch game (or keys of another console generation: bad header_key?)");
                ContentType = h[0x205];
                Size = h.I64(0x208);
                TitleId = (ulong)h.I64(0x210);
                int generation = Math.Max(h[0x206], h[0x220]) is var g && g > 0 ? g - 1 : 0;
                byte[] rights = h[0x230..0x240];
                if (Plaintext) BodyKey = null;   // (nothing to decrypt)
                else if (rights.Any(b => b != 0))
                {
                    string id = Convert.ToHexString(rights).ToLowerInvariant();
                    byte[] key = null, kek = keys.Prod("titlekek_" + generation.ToString("x2"));
                    if (tickets == null || !tickets.TryGetValue(id, out key)) key = keys.Title(id);
                    if (key == null || kek == null) throw new GameFilesException("missing title key or titlekek for this content");
                    BodyKey = GameCrypto.DecryptEcb(kek, key);
                }
                else
                {
                    string name = "key_area_key_" + new[] { "application", "ocean", "system" }[Math.Min(2, (int)h[0x207])] + "_" + generation.ToString("x2");
                    byte[] kak = keys.Prod(name) ?? throw new GameFilesException("missing " + name);
                    BodyKey = GameCrypto.DecryptEcb(kak, h.AsSpan(0x300, 0x40))[0x20..0x30];
                }
                for (int i = 0; i < 4; i++)
                {
                    long start = h.U32(0x240 + i * 0x10), end = h.U32(0x244 + i * 0x10);
                    if (end != 0) Sections.Add(new Section(this, i, start * 0x200, end * 0x200, h[(0x400 + i * 0x200)..(0x600 + i * 0x200)]));
                }
            }
            catch { File.Dispose(); throw; }
        }

        static bool IsNca3(byte[] header) => header.AsSpan(0x200, 4).SequenceEqual("NCA3"u8);

        /// <summary>the first section of a kind: 0 a RomFS, 1 a list of files (the ExeFS, metadata); null without one</summary>
        public Section Section(int fsType) => Sections.FirstOrDefault(s => s.FsType == fsType);
        public void Dispose() => File.Dispose();
    }

    /// <summary>the lists of files: a package's (PFS0, HFS0), an ExeFS (PFS0) and a RomFS</summary>
    public static class Listings
    {
        /// <summary>the files of the PFS0 or (hfs) HFS0 at `at`</summary>
        public static List<Entry> Partition(IImage image, long at, bool hfs, string where)
        {
            byte[] head = image.Read(at, 0x10);
            if (head.Length < 0x10)
                throw new GameFilesException(where + ": the file ends before it - the .nsp/.xci/.nca is incomplete (a download or an unpacking " +
                                             "cut short, or one part of a split archive). Get the whole file again.");
            if (!head.AsSpan(0, 4).SequenceEqual(hfs ? "HFS0"u8 : "PFS0"u8)) throw new GameFilesException(where + ": not a list of files - wrong key?");
            int each = hfs ? 0x40 : 0x18;
            long count = head.U32(4), names = head.U32(8);
            byte[] table = image.Read(at + 0x10, count * each + names);
            if (table.Length < count * each + names) throw new GameFilesException(where + ": the file ends in its list of files: it is incomplete. Get the whole file again.");
            var files = new List<Entry>();
            for (int i = 0; i < count; i++)
                files.Add(new Entry(table.Text(count * each + table.U32(i * each + 16)), at + 0x10 + table.Length + table.I64(i * each), table.I64(i * each + 8)));
            return files;
        }

        public static List<Entry> Files(Section section) => Partition(section, 0, false, "section " + section.Index);

        /// <summary>every file of a RomFS, in its own order: a folder's files, then its folders'</summary>
        public static List<Entry> Romfs(IImage image)
        {
            byte[] h = image.Read(0, 0x50);
            if (h.Length < 0x50 || h.I64(0) != 0x50) throw new GameFilesException("the game's data is not where it should be (not a RomFS)");
            byte[] folders = image.Read(h.I64(0x18), h.I64(0x20)), files = image.Read(h.I64(0x38), h.I64(0x40));
            long data = h.I64(0x48);
            var found = new List<Entry>();
            const uint None = 0xFFFFFFFF;
            void Walk(uint folder, string path, int depth)
            {
                if (depth > 64) throw new GameFilesException("the game's data is damaged (its folders have no end)");
                string name = Encoding.UTF8.GetString(folders, (int)folder + 0x18, (int)folders.U32(folder + 0x14));
                if (name.Length > 0) path += name + "/";
                for (uint f = folders.U32(folder + 0xC); f != None; f = files.U32(f + 4))
                    found.Add(new Entry(path + Encoding.UTF8.GetString(files, (int)f + 0x20, (int)files.U32(f + 0x1C)), data + files.I64(f + 8), files.I64(f + 16)));
                for (uint d = folders.U32(folder + 8); d != None; d = folders.U32(d + 4)) Walk(d, path, depth + 1);
            }
            try { Walk(0, "", 0); }
            catch (ArgumentException e) { throw new GameFilesException("the game's data is damaged (its list of files)", e); }
            return found;
        }
    }

    /// <summary>packages: an .nsp (or .nsz), an .xci, or a content on its own</summary>
    public static class Package
    {
        public enum Kind { Nsp, Xci, Nca }

        /// <summary>by what is in it, not by its name</summary>
        public static Kind KindOf(FileImage file)
        {
            byte[] head = file.Read(0, 0x200);
            return head.AsSpan().StartsWith("PFS0"u8) ? Kind.Nsp : head.Length == 0x200 && head.AsSpan(0x100, 4).SequenceEqual("HEAD"u8) ? Kind.Xci : Kind.Nca;
        }

        public static List<Entry> Files(FileImage file)
        {
            string name = Path.GetFileName(file.Path);
            switch (KindOf(file))
            {
                case Kind.Nsp: return Listings.Partition(file, 0, false, name);
                case Kind.Xci:
                    foreach (var part in Listings.Partition(file, file.Read(0x130, 8).I64(0), true, name))
                        if (part.Name == "secure") return Listings.Partition(file, part.Offset, true, name);
                    throw new GameFilesException(name + ": the .xci has no secure partition");
                default: return new List<Entry> { new Entry(name, 0, file.Size) };
            }
        }

        /// <summary>the title keys of an .nsp's own tickets, by rights id (a game card's contents need none)</summary>
        public static Dictionary<string, byte[]> Tickets(FileImage file)
        {
            var keys = new Dictionary<string, byte[]>(StringComparer.OrdinalIgnoreCase);
            if (KindOf(file) != Kind.Nsp) return keys;
            foreach (var entry in Files(file).Where(e => e.Name.EndsWith(".tik", StringComparison.Ordinal)))
            {
                byte[] t = file.Read(entry.Offset, entry.Size);
                if (t.Length < 4) continue;
                int body = t.U32(0) switch { 0x10000 or 0x10003 => 0x240, 0x10001 or 0x10004 => 0x140, 0x10002 or 0x10005 => 0x80, _ => -1 };
                if (body < 0 || t.Length < body + 0x170 || t[body + 0x141] != 0) continue;   // (a ticket for one console needs that console's key)
                keys[Convert.ToHexString(t, body + 0x160, 16)] = t[(body + 0x40)..(body + 0x50)];
            }
            return keys;
        }

        /// <summary>a package's contents whose name ends so, opened in place. Those under a key we lack are left out; if that
        /// is all of them, it says why. An .nsz's compressed ones (.ncz) can only tell their header.</summary>
        public static List<(string Name, Nca Nca)> Open(string path, KeySet keys, string suffix = ".nca")
        {
            var found = new List<(string, Nca)>();
            string firstError = null;
            using var file = new FileImage(path);
            var tickets = Tickets(file);
            var entries = KindOf(file) == Kind.Nca ? new List<Entry> { new Entry(Path.GetFileName(path), 0, file.Size) } : Files(file);
            bool cut = entries.Any(e => e.Offset + e.Size > file.Size);
            foreach (var entry in entries)
            {
                bool compressed = entry.Name.EndsWith(".ncz", StringComparison.OrdinalIgnoreCase);
                string name = compressed ? entry.Name.Substring(0, entry.Name.Length - 4) + ".nca" : entry.Name;
                if (!name.EndsWith(suffix, StringComparison.OrdinalIgnoreCase)) continue;
                try { found.Add((name, new Nca(path, keys, entry.Offset, tickets) { Compressed = compressed })); }
                catch (GameFilesException e) { firstError ??= cut ? "the file is incomplete (a download or a copy cut short). Get the whole file again." : name + ": " + e.Message; }
            }
            if (found.Count == 0 && firstError != null) throw new GameFilesException(cut ? firstError : "no readable content - " + firstError);
            return found;
        }

        /// <summary>one content: of a package by its name (`inner`), or the file itself</summary>
        public static Nca OpenOne(string path, string inner, KeySet keys)
        {
            if (string.IsNullOrEmpty(inner)) return new Nca(path, keys);
            Nca wanted = null;
            foreach (var (name, nca) in Open(path, keys))
                if (wanted == null && name.Equals(inner, StringComparison.OrdinalIgnoreCase)) wanted = nca;
                else nca.Dispose();
            return wanted ?? throw new GameFilesException(Path.GetFileName(path) + " holds no " + inner);
        }
    }
}
