// SPDX-License-Identifier: GPL-3.0-or-later
// The keys of the player's console and the three uses of AES in the game's files (tools/nca.py has the same in Python).
// Key material is read from prod.keys and title.keys and is never shown or logged.
using System;
using System.Buffers;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO;
using System.Numerics;
using System.Runtime.InteropServices;
using System.Security.Cryptography;

namespace OpenSmash.Core.GameImport
{
    /// <summary>something about the game's files that stops the setup: the message is for the player</summary>
    public class GameFilesException : Exception
    {
        public GameFilesException(string message, Exception inner = null) : base(message, inner) { }
    }

    /// <summary>prod.keys and title.keys of a folder: a line "name = hex digits" each</summary>
    public sealed class KeySet
    {
        readonly Dictionary<string, byte[]> _prod, _title;

        public KeySet(string folder)
        {
            _prod = Load(Path.Combine(folder, "prod.keys"));
            _title = Load(Path.Combine(folder, "title.keys"));
        }

        public byte[] Prod(string name) => _prod.TryGetValue(name, out var key) ? key : null;
        public byte[] Title(string rightsId) => _title.TryGetValue(rightsId, out var key) ? key : null;

        static Dictionary<string, byte[]> Load(string path)
        {
            var keys = new Dictionary<string, byte[]>(StringComparer.OrdinalIgnoreCase);
            if (!File.Exists(path)) return keys;
            foreach (string line in File.ReadLines(path))
            {
                int at = line.IndexOf('=');
                if (at < 0) continue;
                try { keys[line.Substring(0, at).Trim()] = Convert.FromHexString(line.Substring(at + 1).Trim()); }
                catch (FormatException) { }
            }
            return keys;
        }
    }

    public static class GameCrypto
    {
        /// <summary>one AES-128 key, for any number of blocks (Aes cannot be used by several threads at once)</summary>
        static Aes Cipher(ReadOnlySpan<byte> key)
        {
            var aes = Aes.Create();
            aes.Key = key.ToArray();
            return aes;
        }

        public static byte[] DecryptEcb(byte[] key, ReadOnlySpan<byte> data)
        {
            using var aes = Cipher(key);
            return aes.DecryptEcb(data, PaddingMode.None);
        }

        /// <summary>AES-128-XTS with a big-endian sector number, as the console encrypts an NCA's header</summary>
        public static byte[] DecryptHeader(byte[] key32, ReadOnlySpan<byte> data, int sector = 0x200)
        {
            if (key32.Length != 32) throw new GameFilesException("prod.keys has a header_key of another length than it should");
            using var content = Cipher(key32.AsSpan(0, 16));
            using var tweaks = Cipher(key32.AsSpan(16));
            byte[] mask = new byte[data.Length], result = data.ToArray();
            Span<byte> tweak = stackalloc byte[16];
            for (int s = 0; s < data.Length / sector; s++)
            {
                tweak.Clear();
                BinaryPrimitives.WriteInt32BigEndian(tweak.Slice(12), s);
                tweaks.EncryptEcb(tweak, tweak, PaddingMode.None);
                for (int b = 0; b < sector; b += 16)
                {
                    tweak.CopyTo(mask.AsSpan(s * sector + b));
                    int carry = 0;
                    for (int i = 0; i < 16; i++) { int v = tweak[i] << 1 | carry; tweak[i] = (byte)v; carry = v >> 8; }
                    if (carry != 0) tweak[0] ^= 0x87;
                }
            }
            Xor(result, mask);
            content.DecryptEcb(result, result, PaddingMode.None);
            Xor(result, mask);
            return result;
        }

        /// <summary>AES-128-CTR, which decrypts and encrypts alike: the counter is `high` (8 bytes), then position / 16.
        /// `position` may be anywhere; the data is changed in place.</summary>
        public static void Ctr(byte[] key, ReadOnlySpan<byte> high, long position, Span<byte> data)
        {
            if (data.Length == 0) return;
            using var aes = Cipher(key);
            const int Step = 0x10000;
            byte[] stream = ArrayPool<byte>.Shared.Rent(Step);
            try
            {
                ulong upper = BinaryPrimitives.ReadUInt64LittleEndian(high);   // (as it lies in memory)
                int pad = (int)(position & 15), done = 0;
                long block = position >> 4;
                while (done < data.Length)
                {
                    int n = Math.Min(data.Length - done, Step - pad), blocks = (pad + n + 15) >> 4;
                    var words = MemoryMarshal.Cast<byte, ulong>(stream.AsSpan(0, blocks * 16));
                    for (int i = 0; i < blocks; i++)
                    {
                        words[i * 2] = upper;
                        words[i * 2 + 1] = BinaryPrimitives.ReverseEndianness((ulong)(block + i));
                    }
                    aes.EncryptEcb(stream.AsSpan(0, blocks * 16), stream.AsSpan(0, blocks * 16), PaddingMode.None);
                    Xor(data.Slice(done, n), stream.AsSpan(pad, n));
                    done += n;
                    block += blocks;
                    pad = 0;
                }
            }
            finally { ArrayPool<byte>.Shared.Return(stream); }
        }

        static void Xor(Span<byte> data, ReadOnlySpan<byte> with)
        {
            int i = 0;
            for (; i + Vector<byte>.Count <= data.Length; i += Vector<byte>.Count)
                (new Vector<byte>(data.Slice(i)) ^ new Vector<byte>(with.Slice(i))).CopyTo(data.Slice(i));
            for (; i < data.Length; i++) data[i] ^= with[i];
        }
    }
}
