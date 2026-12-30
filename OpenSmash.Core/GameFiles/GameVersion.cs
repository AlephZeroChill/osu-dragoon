// SPDX-License-Identifier: GPL-3.0-or-later
// The one version of the game that OpenSmash plays, 13.0.5, and how a file says which one it is (tools/game_version.py).
using System;
using System.IO;
using System.Linq;

namespace OpenSmash.Core.GameImport
{
    public static class GameVersion
    {
        public const string Required = "13.0.5";
        public const string MainBuildId = "21450C647B8C5940ED5B68218EA128FD3C5D597D";   // (of the game's program: tests/test_game_version.py compares the copies)
        public const uint UpdateTitleVersion = 0x1F0000, DataArcVersion = 0x0D0005;
        public const string Early = "an early release";

        /// <summary>a build id for a person: a version, or null</summary>
        public static string NameOf(string buildId) => buildId == MainBuildId ? Required : buildId == "4A3F8ED7DCCE3AD4541A3A2F7622B5B57FC8A55C" ? "11.0.0" : null;

        /// <summary>the build id of a program's main module (dump/exefs/main), or null</summary>
        public static string BuildIdOf(string main)
        {
            try
            {
                using var file = new FileImage(main);
                byte[] head = file.Read(0, 0x60);
                if (head.Length < 0x60 || !head.AsSpan(0, 4).SequenceEqual("NSO0"u8)) return null;
                string id = Convert.ToHexString(head, 0x40, 0x20).TrimEnd('0');
                return id == "" ? "0" : id;
            }
            catch (Exception e) when (e is IOException || e is UnauthorizedAccessException) { return null; }
        }

        /// <summary>the one message for a game that isn't 13.0.5: what was found, and what to do</summary>
        public static string Needs(string what, string where = null) =>
            $"OpenSmash needs version {Required} of the game, and {what}. Put the game's {Required} update (an .nsp file) {(where == null ? "" : "in " + where + ", ")}next to the game.";

        /// <summary>what version a program is, as far as its files tell; null when they don't</summary>
        public static string Of(GameContent program)
        {
            if (program.Kind == "update")
            {
                if (program.Version is not uint title) return program.DisplayVersion;
                if (title == UpdateTitleVersion) return Required;   // (the title version decides; the shown one only names it)
                return !string.IsNullOrEmpty(program.DisplayVersion) && program.DisplayVersion != Required ? program.DisplayVersion : "v" + (title >> 16);
            }
            if (!string.IsNullOrEmpty(program.DataVersion)) return program.DataVersion;
            if (program.DataVersion == "") return string.IsNullOrEmpty(program.DisplayVersion) ? Early : program.DisplayVersion;
            return program.DisplayVersion;
        }

        /// <summary>why a program can't be played, in a sentence for the setup screen; null: it is 13.0.5, or its files don't say</summary>
        public static string Problem(GameContent program)
        {
            string version = Of(program);
            if (version == null || version == Required) return null;
            if (program.Kind == "update")
                return $"OpenSmash needs version {Required}, and this is the game's update {version}: put the {Required} update (.nsp) in this folder instead.";
            string what = version == Early ? "an early release of the game" : "the game at " + version;
            return $"OpenSmash needs version {Required}, and this is {what} without its {Required} update: put that update (.nsp) in this folder.";
        }
    }
}
