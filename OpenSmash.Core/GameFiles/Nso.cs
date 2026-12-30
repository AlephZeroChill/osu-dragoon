// SPDX-License-Identifier: GPL-3.0-or-later
// Whether a module of the game's program (dump/exefs: main, sdk...) is whole: its three parts have hashes in its header. The
// runtime reads the module itself when the game starts (runtime/dragoon_modules.c) and does not check them again.
using System;
using System.IO;
using System.Security.Cryptography;

namespace OpenSmash.Core.GameImport
{
    public static class Nso
    {
        public static bool Whole(string path)
        {
            byte[] file = File.ReadAllBytes(path);
            if (file.Length < 0x100 || !file.AsSpan(0, 4).SequenceEqual("NSO0"u8)) return false;
            uint flags = file.U32(0xC);
            for (int i = 0; i < 3; i++)
            {
                long at = file.U32(0x10 + i * 0x10), size = file.U32(0x18 + i * 0x10), packed = file.U32(0x60 + i * 4);
                if (at + packed > file.Length || size > 0x20000000) return false;
                byte[] part = (flags >> i & 1) != 0 ? Unpack(file.AsSpan((int)at, (int)packed), (int)size) : file[(int)at..(int)(at + packed)];
                if (part == null || part.Length != size) return false;
                if ((flags >> (3 + i) & 1) != 0 && !SHA256.HashData(part).AsSpan().SequenceEqual(file.AsSpan(0xA0 + i * 0x20, 0x20))) return false;
            }
            return true;
        }

        /// <summary>an LZ4 block of exactly this size; null when it is not one</summary>
        static byte[] Unpack(ReadOnlySpan<byte> from, int size)
        {
            byte[] to = new byte[size];
            int i = 0, o = 0;
            static bool Length(ReadOnlySpan<byte> from, ref int i, ref int n)
            {
                if (n != 15) return true;
                for (int more = 255; more == 255; n += more) { if (i >= from.Length) return false; more = from[i++]; }
                return n >= 0;
            }
            while (i < from.Length)
            {
                int token = from[i++], literal = token >> 4, match = token & 15;
                if (!Length(from, ref i, ref literal) || literal > from.Length - i || literal > size - o) return null;
                from.Slice(i, literal).CopyTo(to.AsSpan(o));
                i += literal; o += literal;
                if (i >= from.Length) break;
                if (from.Length - i < 2) return null;
                int back = from[i] | from[i + 1] << 8;
                i += 2;
                if (!Length(from, ref i, ref match)) return null;
                match += 4;
                if (back == 0 || back > o || match > size - o) return null;
                if (back >= match) to.AsSpan(o - back, match).CopyTo(to.AsSpan(o));
                else for (int k = 0; k < match; k++) to[o + k] = to[o + k - back];
                o += match;
            }
            return o == size ? to : null;
        }
    }
}
