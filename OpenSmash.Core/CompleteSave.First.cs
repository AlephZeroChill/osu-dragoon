// SPDX-License-Identifier: GPL-3.0-or-later
// The first save: where a folder has no save yet, one with nothing in it but the unlocks is made before the game's first
// start, so that the first start already has them (the game itself makes a locked save a few seconds into it, and the
// complete save could only be applied before the second).
//
// Blank: system_data.bin as 13.0.5 makes it at a first start, packed. The bytes that differ from one such save to the next
// are 0 in it (a random id, below, and memory the game never set). The other files of a save the game makes by itself.
//
// Dlc: what the game would announce one by one at that first start for the add-on contents, as already given and shown: the
// 12 fighters (selectable, and their milestones 135-146), the Mii Fighter outfits, three songs and the gifts for the Spirit
// Board. Only for contents that dump/modules/aoc.cfg lists: the fighters when all 12 are there, the rest when everything
// is. With others the game does it by itself, as before. (Found by letting 13.0.5 announce them all and comparing the save before and after.)
using System;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using System.Linq;

namespace OpenSmash.Core
{
    public static partial class CompleteSave
    {
        public const int SaveId = 0x424070, DlcFighters = 12, DlcFighterMilestone = 135;
        const string DlcHatsMask = "00000000000000000080ffffffffffff1f", DlcBodiesMask = "000000000000000000000000ffffffffffffff03";
        static readonly (int At, byte Bits)[] DlcSongs = { (0x25e, 0x80), (0x266, 0x20), (0x272, 0x04) };

        /// <summary>the add-on contents' gifts (Spirit Board items and spirit points) as received: the counts, a flag, a mark a gift</summary>
        static readonly (int At, string Bytes)[] DlcGifts =
        {
            (0x4831c0, "0a1414000f000a000a0a000a0a0064001e00230000000001000100010000010000000000e02e"),
            (0x540290, "401f000000000000e02e"),
            (0x5506cc, "0d"),
            (0x5506dc, "401f"),
            (0x558980, "0100010001000100010001000100010001000100010001000100010001000000000000000100010001000100010001000100010001000100010001000100010001000100010001")
        };

        /// <summary>the add-on contents of 13.0.5, by index: 1-12 the fighters, the rest Mii Fighter outfits and the like</summary>
        static readonly int[] AllContents = new[] { (1, 12), (21, 22), (31, 82), (101, 115), (119, 136) }
            .SelectMany(r => Enumerable.Range(r.Item1, r.Item2 - r.Item1 + 1)).ToArray();

        /// <summary>a save as the game makes it at its first start, with an id of its own</summary>
        public static byte[] BlankSave()
        {
            var d = new byte[Size];
            using (var packed = new BrotliStream(new MemoryStream(Convert.FromBase64String(Blank)), CompressionMode.Decompress))
                packed.ReadExactly(d);
            Hex(Guid.NewGuid().ToString("N")).CopyTo(d, SaveId);
            return d;
        }

        /// <summary>the add-on contents installed here (dump/modules/aoc.cfg: an index at the start of each line)</summary>
        static HashSet<int> Contents(string root)
        {
            var have = new HashSet<int>();
            string list = Path.Combine(root, "dump", "modules", "aoc.cfg");
            if (File.Exists(list))
                foreach (string line in File.ReadLines(list))
                    if (int.TryParse(line.Split(' ')[0], out int index)) have.Add(index);
            return have;
        }

        /// <summary>the add-on contents' part of the first save; what it marked, "" for nothing</summary>
        public static string MarkDlc(byte[] d, ICollection<int> have, DateTime now)
        {
            if (!Enumerable.Range(1, DlcFighters).All(have.Contains)) return "";
            for (int n = BaseFighters; n < BaseFighters + DlcFighters; n++) d[Flags + 8 * n] = 1;
            MarkMilestones(d, Enumerable.Range(DlcFighterMilestone, DlcFighters), MilestoneRecord(now, 2));
            if (!AllContents.All(have.Contains)) return "the DLC fighters";
            Or(d, Hats, Hex(DlcHatsMask));
            Or(d, Bodies, Hex(DlcBodiesMask));
            foreach (var song in DlcSongs) d[song.At] |= song.Bits;
            foreach (var gift in DlcGifts) Hex(gift.Bytes).CopyTo(d, gift.At);
            return "the DLC fighters, outfits and gifts";
        }

        /// <summary>no save at all: no folder, or an empty one (a first start that ended before the game made its save). A folder
        /// with files but without system_data.bin is the game's to sort out.</summary>
        static bool HasNoSave(string root) =>
            !Directory.Exists(SaveDir(root)) || !Directory.EnumerateFiles(SaveDir(root), "*", SearchOption.AllDirectories).Any();

        /// <summary>the first save, for a folder that has none (HasNoSave)</summary>
        static string MakeFirst(string root, bool complete)
        {
            string dir = SaveDir(root), made = dir + ".first";
            if (Directory.Exists(dir)) Directory.Delete(dir, true);         // (empty: HasNoSave)
            byte[] d = BlankSave();
            var c = complete ? CompleteIn(d, DateTime.Now) : UnlockFightersIn(d, DateTime.Now);
            string dlc = complete ? MarkDlc(d, Contents(root), DateTime.Now) : "";
            if (Directory.Exists(made)) Directory.Delete(made, true);       // (one cut short)
            Directory.CreateDirectory(Path.Combine(made, "save_data"));
            using (var f = new FileStream(Path.Combine(made, "save_data", "system_data.bin"), FileMode.Create, FileAccess.Write, FileShare.None))
            {
                f.Write(d, 0, d.Length);
                f.Flush(true);
            }
            Directory.Move(made, dir);
            return "first save made: " + c + (dlc == "" ? "" : ", " + dlc + " marked as already shown");
        }

        const string Blank =
            "m/dKWwA+FzeHuETCqv7BDBnI0uSE1ajVKsJbUDoPDd0HfX1Cv987Hp7f339rn/veh0dmA5OExjQl/xDHiRVOQhqfq9NSGgUx4x3wJhqB8M4BBqiBlKahcPp4+6UvvTGixv01AEegON92v12W2K6Afo" +
            "bpB59RJEUY7y6Kg3db777C1w9lKNo1cZBnkno1fxRnaWZBIlH0FGVt/u+H9tBV+782KHnT11t/wN7K1bx/5fv95clvv09/qJYxMefhSbkAT4oG19Klexms0bG1IqX6mCgB6RzaiLbc/aj3qfu85/XG" +
            "pUDFihTGECa4V8d6/9SXUyeUHytsQReoqpwRJPyc0nj/Bv40fuGJT92Dbs0HL7GMZ9L1TgVh3a31v75khHHflN/uLLIzyguP3TMLNgCaiUcso01ambXj2nR4FQ2QA+sliflDSqFtgjB9wh6+2olBw4" +
            "J0YA29TZh+nSnKJNQQQYiEzBk8jUXg7jAYjPMZANeY6WsIWAOI0aIGduKQGscUk6lcIZ0zaKeoMACwdr22BCLSqMNaLeFRMIoF7v3XYaJKf9LDtU6rtWFSfdhfQImibdPZXEQZGQYAmz3URglSmE52" +
            "abQ0klBRMxjNqkhjMZHaPFpsLqMSGQYAARkEAEcb/Z+zKEo1tXWinFI0JEqlDmsyifp600nbT6J3gFCl4aqct28UvQPkQGiRIxZaAFKf9ARAdpOBwYK0LIAy2U0GmWtadFdIkbR16JroOoRh879Zi8" +
            "8gCQCQL7AVEbzEQtkT5oMdgVefArSgzfUVCeh1AflNwQjCyJFJXvXe1QBqAXUcnnpAAxrRhCpbmGuJVupvTX2pZADQho3bFu3QHh0w7IhOZjqjC1XQFd3MdEcP6iWgnuiF3uiDvugH6I8BGIhBGIwh" +
            "ABiKYXBtOGDExehIjMJojMFYAIwDwHhMAABMxCRMpn+/AGAKpmIa5EsaoKn7YA7vAxkSpUugf7Obu8PIzMzMBGQKgMHjw8THYZOvqeQzWUe3soBCAMBk4RwwVPh1AlkIsRWA8VjdfA286x+vUCceiB" +
            "c4AYBsb2XhXIOcAMAqWBDlDgg5AYB7ETN0ngfuA9ck6wAghyJGHK1b7+09pLiXNNuGVT6AT8TLeMHgAJgJdiYxBADRGc5PASTvpwBxyoFxIA5g7wk8///PYp61ttqlu6W22Ginjfb7j36nAJ1NLU11" +
            "iXP9YlN6x6/Ygo/PIcWcGBz9YnS8TSQu8jU9iy5CnqLi3jK7E0A3GHCG7EcddkE+eIllPJOudyoI626t//UlI4z7pvx2Z5GdUV547J5ZsGH5ZuIRy2iTVnbtuDYdXkUD5MB6SWJ+r1JomyBMn7CHr3" +
            "aSmx8f33gAbQU=";
    }
}
