// SPDX-License-Identifier: GPL-3.0-or-later
// A game folder with nothing of the game in it: an original release (.nsp), its update (a patch over it, under a title key) and
// DLC, in the console's file formats, with made-up keys. Everything is encrypted and hashed here, with none of OpenSmash.Core's
// own code, so that the reader and this cannot be wrong in the same way.
using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using ZstdSharp;

sealed class MadeUpGame
{
    const ulong App = 0x01006A800016E000;
    const int Body = 0x4000, Block = 0x4000;
    static readonly byte[] HeaderKey = Numbers(32, 1), AreaKey = Numbers(16, 0x40), TitleKek = Numbers(16, 0x60), TitleKey = Numbers(16, 0x80), BodyKey = Numbers(16, 0xA0);
    static readonly byte[] Rights = Convert.FromHexString("01006a800016e8000000000000000001");

    public readonly byte[] Original, Updated;                                   // (the game's data before and after the update)
    public readonly Dictionary<string, byte[]> Program = new Dictionary<string, byte[]>();
    public byte[] Base, Update, UpdateMeta, Ticket, Dlc;                        // (the files)

    public MadeUpGame(uint dataVersion = 0x0D0005, uint titleVersion = 0x1F0000)
    {
        var random = new Random(7);
        byte[] arc = new byte[Block * 9 + 0x1234], other = new byte[0x2345], newArc;
        random.NextBytes(arc); random.NextBytes(other);
        Arc(arc, 0);
        Original = Romfs(("data.arc", arc), ("sound/other.bin", other));
        newArc = arc.Concat(new byte[0x3000]).ToArray();
        random.NextBytes(newArc.AsSpan(Block * 5 + 0x777, 0x5000));             // (a file in the middle that the update changed)
        Arc(newArc, dataVersion);
        Updated = Romfs(("data.arc", newArc), ("sound/other.bin", other), ("new.bin", Numbers(100, 9)));

        Program["main"] = Nso(Convert.FromHexString("21450C647B8C5940ED5B68218EA128FD3C5D597D"), packed: true);
        Program["sdk"] = Nso(Numbers(20, 3), packed: true);
        Program["subsdk0"] = Nso(Numbers(20, 5), packed: false);
        Program["rtld"] = Nso(Numbers(20, 7), packed: false);
        Program["main.npdm"] = Encoding.ASCII.GetBytes("META, made up");

        Base = Nca(0, App, null, Data(Original), Files(("main", Nso(Numbers(20, 11), false))));
        Update = Nca(0, App, Rights, Patch(), Files(Program.Select(f => (f.Key, f.Value)).ToArray()));
        UpdateMeta = Nca(1, App + 0x800, null, Files(("Patch.cnmt", Cnmt(App + 0x800, titleVersion, 0x81, App, 0, Name(2)))));
        Dlc = Nsp((Name(5) + ".cnmt.nca", Nca(1, App + 0x1001, null, Files(("AddOnContent.cnmt", Cnmt(App + 0x1001, 0x20000, 0x82, App, 0x1F0000, Name(6)))))));
        Ticket = new byte[0x2C0];
        BinaryPrimitives.WriteUInt32LittleEndian(Ticket, 0x10004);
        Ecb(TitleKek, TitleKey).CopyTo(Ticket, 0x180);
        Rights.CopyTo(Ticket, 0x2A0);
    }

    public byte[] BaseNsp => Nsp((Name(1) + ".nca", Base));
    public byte[] UpdateNsp => Nsp((Name(2) + ".nca", Update), (Name(3) + ".cnmt.nca", UpdateMeta), ("x.tik", Ticket));
    public static string Name(int n) => new string('0', 31) + n;

    /// <summary>the folder with the game as a player has it, and the one with the keys</summary>
    public void Write(string game, string keys)
    {
        Directory.CreateDirectory(Path.Combine(game, "dlc")); Directory.CreateDirectory(keys);
        File.WriteAllBytes(Path.Combine(game, "Game [v0].nsp"), BaseNsp);
        File.WriteAllBytes(Path.Combine(game, "Update.nsp"), UpdateNsp);
        File.WriteAllBytes(Path.Combine(game, "dlc", "Fighter.nsp"), Dlc);
        string Key(string name, byte[] key) => name + " = " + Convert.ToHexString(key).ToLowerInvariant();
        File.WriteAllLines(Path.Combine(keys, "prod.keys"), new[] { Key("header_key", HeaderKey), Key("key_area_key_application_00", AreaKey), Key("titlekek_00", TitleKek), "not a key" });
    }

    static byte[] Numbers(int count, int from) => Enumerable.Range(from, count).Select(i => (byte)i).ToArray();
    static void Put(byte[] to, int at, long value) => BinaryPrimitives.WriteInt64LittleEndian(to.AsSpan(at), value);
    static void Put32(byte[] to, int at, uint value) => BinaryPrimitives.WriteUInt32LittleEndian(to.AsSpan(at), value);
    static byte[] Round(byte[] data, int to) => data.Concat(new byte[(to - data.Length % to) % to]).ToArray();

    // ---- encryption ------------------------------------------------------------------------------------------------
    static byte[] Ecb(byte[] key, byte[] data) { using var aes = Aes.Create(); aes.Key = key; return aes.EncryptEcb(data, PaddingMode.None); }

    static byte[] Header(byte[] data)
    {
        var o = new List<byte>();
        for (int sector = 0; sector < data.Length / 0x200; sector++)
        {
            byte[] number = new byte[16]; number[15] = (byte)sector;
            byte[] tweak = Ecb(HeaderKey[16..], number);
            for (int b = 0; b < 0x20; b++)
            {
                byte[] x = data.Skip(sector * 0x200 + b * 16).Take(16).ToArray();
                for (int i = 0; i < 16; i++) x[i] ^= tweak[i];
                x = Ecb(HeaderKey[..16], x);
                for (int i = 0; i < 16; i++) x[i] ^= tweak[i];
                o.AddRange(x);
                int carry = 0;
                for (int i = 0; i < 16; i++) { int v = tweak[i] << 1 | carry; tweak[i] = (byte)v; carry = v >> 8; }
                if (carry != 0) tweak[0] ^= 0x87;
            }
        }
        return o.ToArray();
    }

    /// <summary>AES-CTR of bytes at `at` of the file; high: the counter's upper half</summary>
    static byte[] Ctr(byte[] key, byte[] high, long at, byte[] data)
    {
        if (at % 16 != 0) throw new ArgumentException("not at a block");
        byte[] counters = new byte[(data.Length + 15) / 16 * 16], o = data.ToArray();
        for (int i = 0; i < counters.Length; i += 16) { high.CopyTo(counters, i); BinaryPrimitives.WriteInt64BigEndian(counters.AsSpan(i + 8), (at + i) / 16); }
        byte[] stream = Ecb(key, counters);
        for (int i = 0; i < o.Length; i++) o[i] ^= stream[i];
        return o;
    }

    // ---- contents ----------------------------------------------------------------------------------------------------
    /// <summary>a console's firmware: files with a font each, one without any, and one under keys that nobody here has</summary>
    public void WriteFirmware(string folder, string[] fonts)
    {
        Directory.CreateDirectory(folder);
        for (int n = 0; n < fonts.Length; n++)
            File.WriteAllBytes(Path.Combine(folder, Name(20 + n) + ".nca"), Nca(4, 0x0100000000000810 + (ulong)n, null, Data(Romfs((fonts[n], Font(fonts[n]))))));
        File.WriteAllBytes(Path.Combine(folder, Name(40) + ".nca"), Nca(4, 0x0100000000000800, null, Data(Romfs(("words.txt", Numbers(50, 1))))));
        byte[] locked = Nca(4, 0x0100000000000801, Rights, Data(Romfs(("locked.bfttf", Numbers(50, 2)))));
        File.WriteAllBytes(Path.Combine(folder, Name(41) + ".nca"), locked);
    }

    public static byte[] Font(string name) => Encoding.ASCII.GetBytes("the font " + name);

    sealed record Part(byte[] Header, Func<byte[], long, byte[]> Encrypted);   // (its header; its bytes under a key, at a place)

    static byte[] Nca(int type, ulong title, byte[] rights, params Part[] parts)
    {
        byte[] h = new byte[0xC00], key = rights == null ? BodyKey : TitleKey, body = new byte[Body - 0xC00];
        "NCA3"u8.CopyTo(h.AsSpan(0x200));
        h[0x205] = (byte)type;
        BinaryPrimitives.WriteUInt64LittleEndian(h.AsSpan(0x210), title);
        if (rights != null) rights.CopyTo(h, 0x230);
        else { byte[] area = new byte[0x40]; BodyKey.CopyTo(area, 0x20); Ecb(AreaKey, area).CopyTo(h, 0x300); }
        for (int i = 0; i < parts.Length; i++)
        {
            long at = 0xC00 + body.Length;
            body = body.Concat(Round(parts[i].Encrypted(key, at), 0x200)).ToArray();
            Put32(h, 0x240 + i * 16, (uint)(at / 0x200));
            Put32(h, 0x244 + i * 16, (uint)((0xC00 + body.Length) / 0x200));
            parts[i].Header.CopyTo(h, 0x400 + i * 0x200);
        }
        Put(h, 0x208, 0xC00 + body.Length);
        return Header(h).Concat(body).ToArray();
    }

    static byte[] High(byte[] header) => header[0x140..0x148].Reverse().ToArray();

    static Part Files(params (string, byte[])[] files)
    {
        byte[] h = new byte[0x200], data = new byte[0x200].Concat(Partition(files)).ToArray();
        h[2] = 1; h[3] = 2; h[4] = 3; h[0x140] = 9;
        Put(h, 0x40, 0x200); Put(h, 0x48, data.Length - 0x200);
        return new Part(h, (key, at) => Ctr(key, High(h), at, data));
    }

    const int BaseImageAt = 0x600;   // (where the hash levels end)
    static Part Data(byte[] image)
    {
        byte[] h = new byte[0x200];
        h[3] = 3; h[4] = 3; h[0x140] = 5;
        Put(h, 0x18 + 5 * 0x18, BaseImageAt); Put(h, 0x20 + 5 * 0x18, image.Length);
        return new Part(h, (key, at) => Ctr(key, High(h), at, new byte[BaseImageAt].Concat(image).ToArray()));
    }

    /// <summary>the update's data: a map whose pieces are its own bytes or the original's, which it finds by comparing</summary>
    Part Patch()
    {
        byte[] image = Round(Updated, Block), hashes = Round(Enumerable.Range(0, image.Length / Block).SelectMany(b => SHA256.HashData(image.AsSpan(b * Block, Block))).ToArray(), Block);
        // (the new section: its hashes, all the update's own; then the image)
        var map = new List<(long At, long Source, bool Own)> { (0, 0, true) };
        var own = new List<byte>(hashes);
        int same = 0;
        for (int i = 0; i < image.Length;)
        {
            // (a run of the original's bytes in place, or 0x10 of the update's own)
            for (same = 0; i + same < Original.Length && i + same < image.Length && image[i + same] == Original[i + same]; same++) { }
            same = same < 0x40 ? 0 : same & ~15;
            if (same > 0) { map.Add((hashes.Length + i, BaseImageAt + i, false)); i += same; continue; }
            if (map.Count == 1 || !map[^1].Own) map.Add((hashes.Length + i, own.Count, true));
            own.AddRange(image.AsSpan(i, 16).ToArray()); i += 16;
        }
        byte[] first = Table(map.Select(m => { byte[] e = new byte[0x14]; Put(e, 0, m.At); Put(e, 8, m.Source); Put32(e, 16, m.Own ? 1u : 0); return e; }), hashes.Length + image.Length);
        int half = own.Count / 2 & ~15, mapAt = own.Count;
        byte[] second = Table(new[] { (0L, 21u), (half, 22u) }.Select(r => { byte[] e = new byte[0x10]; Put(e, 0, r.Item1); Put32(e, 12, r.Item2); return e; }), mapAt);

        byte[] h = new byte[0x200];
        h[3] = 3; h[4] = 4; h[0x140] = 30; h[0x144] = 7;
        "IVFC"u8.CopyTo(h.AsSpan(8));
        Put(h, 0x18 + 4 * 0x18, 0); Put(h, 0x20 + 4 * 0x18, hashes.Length); Put32(h, 0x28 + 4 * 0x18, 14);
        Put(h, 0x18 + 5 * 0x18, hashes.Length); Put(h, 0x20 + 5 * 0x18, Updated.Length); Put32(h, 0x28 + 5 * 0x18, 14);
        Put(h, 0x100, mapAt); Put(h, 0x108, first.Length); "BKTR"u8.CopyTo(h.AsSpan(0x110));
        Put(h, 0x120, mapAt + first.Length); Put(h, 0x128, second.Length); "BKTR"u8.CopyTo(h.AsSpan(0x130));
        byte[] Counter(byte n) => new byte[] { 0, 0, 0, 7, 0, 0, 0, n };
        return new Part(h, (key, at) => Ctr(key, Counter(21), at, own.Take(half).ToArray())
            .Concat(Ctr(key, Counter(22), at + half, own.Skip(half).ToArray()))
            .Concat(Ctr(key, High(h), at + mapAt, first.Concat(second).ToArray())).ToArray());
    }

    static byte[] Table(IEnumerable<byte[]> entries, long end)
    {
        byte[] head = new byte[0x4000], node = new byte[0x4000];
        var list = entries.ToList();
        Put32(head, 4, 1); Put(head, 8, end);
        Put32(node, 4, (uint)list.Count); Put(node, 8, end);
        for (int i = 0, at = 0x10; i < list.Count; at += list[i++].Length) list[i].CopyTo(node, at);
        return head.Concat(node).ToArray();
    }

    static byte[] Cnmt(ulong title, uint version, byte kind, ulong app, uint needs, string content)
    {
        byte[] m = new byte[0x20 + 0x18 + 0x38];
        BinaryPrimitives.WriteUInt64LittleEndian(m, title); Put32(m, 8, version); m[12] = kind; m[0x0E] = 0x18; m[0x10] = 1;
        BinaryPrimitives.WriteUInt64LittleEndian(m.AsSpan(0x20), app); Put32(m, 0x28, needs);
        Convert.FromHexString(content).CopyTo(m, 0x38 + 0x20);
        return m;
    }

    // ---- lists of files -----------------------------------------------------------------------------------------------
    static byte[] Partition((string Name, byte[] Data)[] files)
    {
        byte[] names = Encoding.UTF8.GetBytes(string.Concat(files.Select(f => f.Name + "\0"))), head = new byte[0x10 + files.Length * 0x18];
        "PFS0"u8.CopyTo(head);
        Put32(head, 4, (uint)files.Length); Put32(head, 8, (uint)names.Length);
        long at = 0; int name = 0;
        for (int i = 0; i < files.Length; i++)
        {
            Put(head, 0x10 + i * 0x18, at); Put(head, 0x18 + i * 0x18, files[i].Data.Length); Put32(head, 0x20 + i * 0x18, (uint)name);
            at += files[i].Data.Length; name += Encoding.UTF8.GetByteCount(files[i].Name) + 1;
        }
        return head.Concat(names).Concat(files.SelectMany(f => f.Data)).ToArray();
    }

    public static byte[] Nsp(params (string, byte[])[] files) => Partition(files);

    /// <summary>a RomFS of files in the root and in folders of it</summary>
    static byte[] Romfs(params (string Path, byte[] Data)[] files)
    {
        const uint None = 0xFFFFFFFF;
        string[] folders = files.Select(f => f.Path.Contains('/') ? f.Path.Split('/')[0] : "").Where(f => f != "").Distinct().Prepend("").ToArray();
        byte[] Padded(string name) => Round(Encoding.UTF8.GetBytes(name), 4);
        int[] folderAt = new int[folders.Length], fileAt = new int[files.Length];
        for (int i = 1; i < folders.Length; i++) folderAt[i] = folderAt[i - 1] + 0x18 + Padded(folders[i - 1]).Length;
        string Leaf(int i) => files[i].Path.Split('/')[^1];
        int FolderOf(int i) => Array.IndexOf(folders, files[i].Path.Contains('/') ? files[i].Path.Split('/')[0] : "");
        for (int i = 1; i < files.Length; i++) fileAt[i] = fileAt[i - 1] + 0x20 + Padded(Leaf(i - 1)).Length;
        uint Next(int i) => Enumerable.Range(i + 1, files.Length - i - 1).Where(k => FolderOf(k) == FolderOf(i)).Select(k => (uint)fileAt[k]).DefaultIfEmpty(None).First();
        var folderTable = new List<byte>(); var fileTable = new List<byte>(); var data = new List<byte>();
        for (int i = 0; i < folders.Length; i++)
        {
            byte[] e = new byte[0x18];
            Put32(e, 4, i > 0 && i + 1 < folders.Length ? (uint)folderAt[i + 1] : None);
            Put32(e, 8, i == 0 && folders.Length > 1 ? (uint)folderAt[1] : None);
            Put32(e, 0xC, Enumerable.Range(0, files.Length).Where(k => FolderOf(k) == i).Select(k => (uint)fileAt[k]).DefaultIfEmpty(None).First());
            Put32(e, 0x10, None); Put32(e, 0x14, (uint)Encoding.UTF8.GetByteCount(folders[i]));
            folderTable.AddRange(e); folderTable.AddRange(Padded(folders[i]));
        }
        for (int i = 0; i < files.Length; i++)
        {
            byte[] e = new byte[0x20];
            Put32(e, 0, (uint)folderAt[FolderOf(i)]); Put32(e, 4, Next(i)); Put(e, 8, data.Count); Put(e, 0x10, files[i].Data.Length);
            Put32(e, 0x18, None); Put32(e, 0x1C, (uint)Encoding.UTF8.GetByteCount(Leaf(i)));
            fileTable.AddRange(e); fileTable.AddRange(Padded(Leaf(i)));
            data.AddRange(Round(files[i].Data, 16));
        }
        byte[] h = new byte[0x200];   // (the files' data from here on, the tables behind it)
        Put(h, 0, 0x50); Put(h, 0x48, h.Length);
        Put(h, 0x18, h.Length + data.Count); Put(h, 0x20, folderTable.Count);
        Put(h, 0x38, h.Length + data.Count + folderTable.Count); Put(h, 0x40, fileTable.Count);
        return h.Concat(data).Concat(folderTable).Concat(fileTable).ToArray();
    }

    /// <summary>data.arc's start: as 13.0.5's with this version, or an early release's (0)</summary>
    static void Arc(byte[] arc, uint version)
    {
        BinaryPrimitives.WriteUInt64LittleEndian(arc, 0xABCDEF9876543210);
        for (int i = 1; i < 7; i++) Put(arc, i * 8, 0x1000);
        byte[] table = new byte[0x100], packed;
        Put32(table, 60, version);
        using (var zstd = new Compressor()) packed = zstd.Wrap(table).ToArray();
        Put32(arc, 0x1000, 0x10); Put32(arc, 0x1004, 0x2992DD4); Put32(arc, 0x1008, (uint)packed.Length); Put32(arc, 0x100C, 0);
        if (version != 0) Put(arc, 16, 0x8824AF68);
        packed.CopyTo(arc, 0x1010);
    }

    /// <summary>a module of a program: three parts, the first of them LZ4 when `packed`, all with their hashes</summary>
    static byte[] Nso(byte[] id, bool packed)
    {
        byte[][] parts = { new byte[4001], Numbers(200, 1), Numbers(99, 100) };
        for (int i = 0; i < 4001; i++) parts[0][i] = id[i % 4];
        byte[] h = new byte[0x100];
        "NSO0"u8.CopyTo(h);
        Put32(h, 0xC, packed ? 0b111001u : 0b111000);
        id.CopyTo(h, 0x40);
        var body = new List<byte>();
        for (int i = 0; i < 3; i++)
        {
            byte[] stored = i == 0 && packed ? Repeated(parts[0], 4) : parts[i];
            Put32(h, 0x10 + i * 16, (uint)(0x100 + body.Count)); Put32(h, 0x18 + i * 16, (uint)parts[i].Length); Put32(h, 0x60 + i * 4, (uint)stored.Length);
            SHA256.HashData(parts[i]).CopyTo(h, 0xA0 + i * 0x20);
            body.AddRange(stored);
        }
        return h.Concat(body).ToArray();
    }

    /// <summary>an LZ4 block of data that repeats every `period` bytes: the first ones, a match that overlaps itself, five at the end</summary>
    static byte[] Repeated(byte[] data, int period)
    {
        var o = new List<byte> { (byte)(period << 4 | 15) };
        o.AddRange(data.Take(period)); o.Add((byte)period); o.Add(0);
        int more = data.Length - period - 5 - 4 - 15;
        for (; more >= 255; more -= 255) o.Add(255);
        o.Add((byte)more); o.Add(5 << 4);
        o.AddRange(data.TakeLast(5));
        return o.ToArray();
    }

    /// <summary>the original release's package as an .nsz: its content's body decrypted and compressed, in one piece or in blocks</summary>
    public byte[] BaseNsz(bool blocks)
    {
        var parts = new List<(long At, long Size, byte[] High)>();
        byte[] body = Base[Body..];
        foreach (var (at, size, counter) in new[] { ((long)Body, (long)Round(new byte[BaseImageAt + Original.Length], 0x200).Length, (byte)5) }) parts.Add((at, size, new byte[] { 0, 0, 0, 0, 0, 0, 0, counter }));
        parts.Add((Body + parts[0].Size, Base.Length - Body - parts[0].Size, new byte[] { 0, 0, 0, 0, 0, 0, 0, 9 }));
        foreach (var p in parts) Ctr(BodyKey, p.High, p.At, body[(int)(p.At - Body)..(int)(p.At - Body + p.Size)]).CopyTo(body, p.At - Body);
        var o = new List<byte>(Base[..Body]);
        o.AddRange("NCZSECTN"u8.ToArray()); o.AddRange(BitConverter.GetBytes((long)parts.Count));
        foreach (var p in parts)
        {
            foreach (long v in new[] { p.At, p.Size, 3L, 0L }) o.AddRange(BitConverter.GetBytes(v));
            o.AddRange(BodyKey); o.AddRange(p.High); o.AddRange(new byte[8]);
        }
        using var zstd = new Compressor();
        if (!blocks) o.AddRange(zstd.Wrap(body).ToArray());
        else
        {
            const int each = 0x8000;
            var packed = Enumerable.Range(0, (body.Length + each - 1) / each).Select(i => body.Skip(i * each).Take(each).ToArray()).Select((b, i) => i == 1 ? b : zstd.Wrap(b).ToArray()).ToList();   // (one stored as it is)
            for (int i = 0; i < packed.Count; i++) if (packed[i].Length >= each) packed[i] = body.Skip(i * each).Take(each).ToArray();
            o.AddRange("NCZBLOCK"u8.ToArray()); o.AddRange(new byte[] { 2, 1, 0, 15 });
            o.AddRange(BitConverter.GetBytes(packed.Count)); o.AddRange(BitConverter.GetBytes((long)body.Length));
            foreach (var b in packed) o.AddRange(BitConverter.GetBytes(b.Length));
            foreach (var b in packed) o.AddRange(b);
        }
        return Nsp((Name(1) + ".ncz", o.ToArray()));
    }
}
