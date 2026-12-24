// SPDX-License-Identifier: GPL-3.0-or-later
// What a folder of game files holds: which content is the game's program, which the update's, which DLC - and whether that is
// 13.0.5. The folder can have packages (.nsp, .xci, .nsz) in it or in the folders of it, contents on their own (.nca), or be an
// emulator's folder of installed contents. An update or DLC that is missing there is looked for in the emulators' folders.
// tools/gamefiles.py is the same in Python (for a build from source), and says more about each rule.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading;

namespace OpenSmash.Core.GameFiles
{
    /// <summary>one content found</summary>
    public sealed class GameContent
    {
        public string Path, Name, Container;   // (Container: the package it is in, null when it is a file of its own)
        public string Type;                    // program, meta, control, data...
        public string Kind;                    // base, update, dlc
        public string ContentId, Game, DisplayVersion, DataVersion;
        public string Data;                    // a program's data: plain, encrypted, patch; null: none
        public ulong TitleId, App;
        public uint? Version;
        public long Size;
        public bool Incomplete;

        /// <summary>its file, for a person</summary>
        public string Where => Container != null ? Name + " in " + Container : Name;
        public Nca Open(KeySet keys) => Package.OpenOne(Path, Container != null ? Name : null, keys);
    }

    public sealed class GameScan
    {
        public const ulong Smash = 0x01006A800016E000;
        static readonly string[] Types = { "program", "meta", "control", "manual", "data", "publicdata" };

        public string Folder;
        public List<GameContent> Contents = new List<GameContent>();
        public List<string> Unread = new List<string>();
        /// <summary>emulators' folders that the update or the DLC came from</summary>
        public List<string> ExtraFolders = new List<string>(), DlcFolders = new List<string>();
        /// <summary>the program to set up from; or why there is none</summary>
        public GameContent Program;
        public string Problem;

        public static string KindOf(ulong title) => (title & 0xFFF) switch { 0 => "base", 0x800 => "update", _ => "dlc" };
        public static ulong AppOf(ulong title) => (title & 0xFFF) switch { 0 => title, 0x800 => title - 0x800, _ => (title & ~0xFFFul) - 0x1000 };

        /// <summary>a folder looked at, and the choice of the program. `plain` makes a plain copy of an .nsz (minutes) and gives its
        /// path; without it an .nsz tells only what its header says.</summary>
        public static GameScan Of(string folder, string keysFolder, Func<string, string> plain = null, IEnumerable<string> emulators = null, CancellationToken stop = default)
        {
            var keys = new KeySet(keysFolder);
            var scan = new GameScan { Folder = Path.GetFullPath(folder) };
            var metas = new List<Meta>();
            var (contents, packages) = Files(folder, 2);
            foreach (var (path, name) in contents)
            {
                stop.ThrowIfCancellationRequested();
                scan.Try(name, () => scan.Add(new Nca(path, keys), path, name, null, metas));
            }
            foreach (var (path, name) in packages)
            {
                stop.ThrowIfCancellationRequested();
                scan.Try(name, () =>
                {
                    string from = plain != null && name.EndsWith(".nsz", StringComparison.OrdinalIgnoreCase) ? plain(path) : path;
                    foreach (var (inner, nca) in Package.Open(from, keys)) scan.Try(inner, () => scan.Add(nca, from, inner, name, metas));
                });
            }
            Apply(scan.Contents, metas);
            scan.LookIntoEmulators(keys, emulators ?? Emulators(keysFolder));
            scan.Choose();
            return scan;
        }

        void Try(string name, Action read)
        {
            // (cut off, or under keys we lack)
            try { read(); }
            catch (Exception e) when (e is GameFilesException || e is IOException || e is UnauthorizedAccessException || e is ArgumentException || e is OverflowException || e is IndexOutOfRangeException)
            {
                Unread.Add(name + ": " + e.Message);
            }
        }

        // ---- the files --------------------------------------------------------------------------------------------
        static readonly string[] PackageNames = { ".nsp", ".xci", ".nsz" };

        /// <summary>the contents (a file x.nca, or a folder x.nca with the file 00 in it: Ryujinx) and the packages of a folder and
        /// `depth` levels of folders in it</summary>
        public static (List<(string Path, string Name)> Contents, List<(string Path, string Name)> Packages) Files(string folder, int depth)
        {
            var contents = new List<(string, string)>();
            var packages = new List<(string, string)>();
            void Visit(string at, int level)
            {
                string[] names;
                try { names = Directory.GetFileSystemEntries(at).Select(Path.GetFileName).OrderBy(n => n, StringComparer.Ordinal).ToArray(); }
                catch (Exception e) when (e is IOException || e is UnauthorizedAccessException) { return; }
                foreach (string name in names)
                {
                    string path = Path.Combine(at, name);
                    if (name.EndsWith(".nca", StringComparison.OrdinalIgnoreCase))
                    {
                        if (File.Exists(path)) contents.Add((path, name));
                        else if (File.Exists(Path.Combine(path, "00"))) contents.Add((Path.Combine(path, "00"), name));
                    }
                    else if (PackageNames.Any(p => name.EndsWith(p, StringComparison.OrdinalIgnoreCase)) && File.Exists(path)) packages.Add((path, name));
                    else if (level < depth && Directory.Exists(path)) Visit(path, level + 1);
                }
            }
            Visit(folder, 0);
            return (contents, packages);
        }

        // ---- one content ------------------------------------------------------------------------------------------
        sealed record Meta(ulong Title, uint Version, byte Kind, List<string> Ids);
        static string MetaKind(byte kind) => kind switch { 0x80 => "base", 0x81 => "update", 0x82 => "dlc", _ => null };

        void Add(Nca nca, string path, string name, string container, List<Meta> metas, ulong? only = null)
        {
            using (nca)
            {
                if (only != null && AppOf(nca.TitleId) != only) return;
                string id = name.Length >= 36 && name.Substring(32).ToLowerInvariant() is ".nca" or ".cnmt.nca" ? name.Substring(0, 32).ToLowerInvariant() : null;
                var c = new GameContent
                {
                    Path = path, Name = name, Container = container, ContentId = id, Size = nca.Size, TitleId = nca.TitleId,
                    Type = nca.ContentType < Types.Length ? Types[nca.ContentType] : nca.ContentType.ToString(),
                    App = AppOf(nca.TitleId), Kind = KindOf(nca.TitleId),
                    // (a copy or a download cut short: the header still reads. A compressed body's size says nothing)
                    Incomplete = !nca.Compressed && nca.File.Size < nca.Base + nca.Size,
                };
                var section = nca.Section(0);
                if (nca.ContentType == 0)
                {
                    c.Data = section == null ? null : section.Plain ? "plain" : section.EncType == 4 ? "patch" : "encrypted";
                    if (c.Data == "patch") c.Kind = "update";   // (an update's program carries the game's own title id: its data says what it is)
                    else if (c.Data != null && c.App == Smash && !nca.Compressed) c.DataVersion = DataVersionOf(section);
                }
                else if (nca.ContentType == 1 && ReadMeta(nca) is Meta meta)
                {
                    c.Version = meta.Version;
                    c.Kind = MetaKind(meta.Kind) ?? c.Kind;
                    metas.Add(meta);
                }
                else if (nca.ContentType == 2 && !nca.Compressed && section != null)
                    foreach (var file in Listings.Romfs(section).Where(f => f.Name == "control.nacp").Take(1))
                    {
                        c.Game = section.Read(file.Offset, 0x200).Text(0);
                        c.DisplayVersion = section.Read(file.Offset + 0x3060, 0x10).Text(0);
                    }
                Contents.Add(c);
            }
        }

        /// <summary>13.0.5 and so on; "" for an early release's data.arc, which has no version; null when it can't be told</summary>
        static string DataVersionOf(Section section)
        {
            try { return DataArc.ReadVersion(section, DataArc.In(section).Offset) is uint v ? DataArc.Text(v) : ""; }
            catch (Exception e) when (e is GameFilesException || e is IOException || e is ArgumentException || e is OverflowException) { return null; }
        }

        /// <summary>the metadata (.cnmt) in a metadata content</summary>
        static Meta ReadMeta(Nca nca)
        {
            if (nca.Section(1) is not Section section) return null;
            foreach (var file in Listings.Files(section).Where(f => f.Name.EndsWith(".cnmt", StringComparison.Ordinal)))
            {
                byte[] m = section.Read(file.Offset, file.Size);
                int extended = BitConverter.ToUInt16(m, 0x0E), count = BitConverter.ToUInt16(m, 0x10);
                var ids = Enumerable.Range(0, count).Select(i => Convert.ToHexString(m, 0x20 + extended + i * 0x38 + 0x20, 16).ToLowerInvariant()).ToList();
                return new Meta((ulong)m.I64(0), m.U32(8), m[12], ids);
            }
            return null;
        }

        /// <summary>what the metadata says about each content: its kind and version. A content without an id for a name (a renamed
        /// file) keeps what its header says. Then a program gets the version that the control data of its game and kind shows.</summary>
        static void Apply(List<GameContent> contents, List<Meta> metas)
        {
            var byId = new Dictionary<string, Meta>();
            var byTitle = new Dictionary<ulong, uint>();
            foreach (var m in metas)
            {
                foreach (string id in m.Ids) byId[id] = m;
                byTitle[m.Title] = Math.Max(byTitle.GetValueOrDefault(m.Title), m.Version);
            }
            foreach (var c in contents)
                if (c.ContentId != null && byId.TryGetValue(c.ContentId, out var m))
                {
                    c.Version ??= m.Version;
                    if (c.Type != "meta") c.Kind = MetaKind(m.Kind) ?? c.Kind;
                }
                else if (c.Version == null && c.Kind != "update" && byTitle.TryGetValue(c.TitleId, out uint v)) c.Version = v;
            var shown = new Dictionary<(ulong, string), GameContent>();
            foreach (var c in contents) if (c.Type == "control" && !string.IsNullOrEmpty(c.DisplayVersion)) shown.TryAdd((c.App, c.Kind), c);
            foreach (var c in contents)
                if (c.Type != "control" && c.DisplayVersion == null && shown.TryGetValue((c.App, c.Kind), out var control)) { c.Game = control.Game; c.DisplayVersion = control.DisplayVersion; }
        }

        // ---- the emulators' folders ---------------------------------------------------------------------------------
        static readonly string[] YuzuAndForks = { "yuzu", "eden", "sudachi", "citron", "suyu" };

        /// <summary>the folders of installed contents of the emulators there are, first of the one that the keys are from</summary>
        public static List<string> Emulators(string keysFolder)
        {
            var found = new List<string>();
            string off = Environment.GetEnvironmentVariable("OPENSMASH_EMULATOR_REGISTERED")?.Trim().ToLowerInvariant();
            if (off is "0" or "off" or "false" or "no") return found;
            void Yuzu(string folder) { Add(folder, "nand", "user"); Add(folder, "sdmc", "Nintendo"); }
            void Ryujinx(string folder) { Add(folder, "bis", "user"); Add(folder, "sdcard", "Nintendo"); }
            void Add(params string[] parts)
            {
                string path = Path.GetFullPath(Path.Combine(parts.Append("Contents").Append("registered").ToArray()));
                if (Directory.Exists(path) && !found.Any(f => RomfsFiles.Same(f) == RomfsFiles.Same(path))) found.Add(path);
            }
            if (!string.IsNullOrEmpty(keysFolder) && Path.GetDirectoryName(Path.GetFullPath(keysFolder)) is string beside) { Yuzu(beside); Ryujinx(beside); }
            string home = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
            if (OperatingSystem.IsWindows())
            {
                string data = Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData);
                foreach (string name in YuzuAndForks) Yuzu(Path.Combine(data, name));
                Ryujinx(Path.Combine(data, "Ryujinx"));
            }
            else
            {
                string data = Environment.GetEnvironmentVariable("XDG_DATA_HOME") is { Length: > 0 } d ? d : Path.Combine(home, ".local", "share");
                string config = Environment.GetEnvironmentVariable("XDG_CONFIG_HOME") is { Length: > 0 } c ? c : Path.Combine(home, ".config");
                foreach (string name in YuzuAndForks) Yuzu(Path.Combine(data, name));
                Ryujinx(Path.Combine(config, "Ryujinx"));
                Yuzu(Path.Combine(home, ".var", "app", "org.yuzu_emu.yuzu", "data", "yuzu"));
                Ryujinx(Path.Combine(home, ".var", "app", "org.ryujinx.Ryujinx", "config", "Ryujinx"));
            }
            return found;
        }

        /// <summary>the game without its update or its DLC beside it: both may be installed in an emulator</summary>
        void LookIntoEmulators(KeySet keys, IEnumerable<string> folders)
        {
            bool Ours(GameContent c, string kind) => c.App == Smash && c.Kind == kind;
            if (!Contents.Any(c => c.Type == "program" && Ours(c, "base"))) return;
            bool update = !Contents.Any(c => c.Type == "program" && c.App == Smash && GameVersion.Of(c) == GameVersion.Required);
            bool dlc = !Contents.Any(c => Ours(c, "dlc")) && !Directory.Exists(Path.Combine(Folder, "dlc"));
            foreach (string folder in folders)
            {
                if (!update && !dlc) return;
                if (RomfsFiles.Same(folder) == RomfsFiles.Same(Folder)) continue;
                var there = new GameScan();
                var metas = new List<Meta>();
                foreach (var (path, name) in Files(folder, 2).Contents) there.Try(name, () => there.Add(new Nca(path, keys), path, name, null, metas, Smash));
                Apply(there.Contents, metas);
                bool used = false;
                if (update && there.Contents.Any(c => c.Type == "program" && c.Kind == "update" && GameVersion.Of(c) == GameVersion.Required))
                {
                    Contents.AddRange(there.Contents.Where(c => c.Kind == "update"));
                    update = false;
                    used = true;
                }
                if (dlc && there.Contents.Any(c => c.Kind == "dlc"))
                {
                    Contents.AddRange(there.Contents.Where(c => c.Kind == "dlc"));
                    DlcFolders.Add(folder);
                    dlc = false;
                    used = true;
                }
                if (used) ExtraFolders.Add(folder);
            }
        }

        // ---- which program ------------------------------------------------------------------------------------------
        void Choose()
        {
            GameContent program = null;
            string why = null;
            try { program = Pick(Contents); }
            catch (GameFilesException e) { why = e.Message; }
            Problem = FolderProblem(program) ?? (program != null ? GameVersion.Problem(program) : why);
            // (what is missing may be there and unreadable)
            if (Problem != null && Contents.Count > 0 && Unread.Count > 0) Problem += " (" + Unread[0] + ")";
            Program = Problem == null ? program : null;
        }

        /// <summary>The program to set up from: the update's rather than the game's own - but a game with 13.0.5 merged in rather than
        /// updates to other versions; of several updates 13.0.5's, else the newest; of the same one twice, the file of its own.</summary>
        public static GameContent Pick(IEnumerable<GameContent> contents)
        {
            var programs = contents.Where(c => c.Type == "program").ToList();
            if (programs.Count == 0) throw new GameFilesException("there is no program of a game among the files here");
            var ours = programs.Where(c => c.App == Smash).ToList();
            if (ours.Count > 0) programs = ours;
            else if (programs.Select(c => c.App).Distinct().Count() > 1)
                throw new GameFilesException("they are the programs of several games (" + string.Join(", ", programs.Select(c => c.App.ToString("X16")).Distinct().OrderBy(a => a)) + "), none of them Super Smash Bros. Ultimate's");
            var updates = programs.Where(c => c.Kind == "update").ToList();
            var merged = programs.Where(c => c.Kind == "base" && c.DataVersion == GameVersion.Required).ToList();
            if (updates.Count > 0 && merged.Count > 0 && updates.All(c => GameVersion.Of(c) is string v && v != GameVersion.Required)) { updates.Clear(); programs = merged; }
            if (updates.Count > 0)
            {
                programs = updates;
                var wanted = updates.Where(c => GameVersion.Of(c) == GameVersion.Required).ToList();
                if (updates.Count > 1 && wanted.Count > 0) programs = wanted;
                else if (updates.Count > 1 && updates.All(c => c.Version != null)) programs = updates.Where(c => c.Version == updates.Max(u => u.Version)).ToList();
            }
            if (programs.Count > 1 && (programs.All(c => c.ContentId != null && c.ContentId == programs[0].ContentId)
                                       || programs.All(c => c.Kind == programs[0].Kind && c.Version != null && c.Version == programs[0].Version)))
                programs = programs.OrderBy(c => c.Container != null).Take(1).ToList();
            if (programs.Count > 1) throw new GameFilesException("there are several programs of the game: " + string.Join(", ", programs.Select(c => c.Where)) + ". Keep only the 13.0.5 update and the game in the folder.");
            return programs[0];
        }

        /// <summary>the game's own program for an update's; null without one</summary>
        public GameContent BaseOf(GameContent program) =>
            Contents.Where(c => c.Type == "program" && c.Kind == "base" && c.App == program.App).OrderBy(c => c.Container != null).FirstOrDefault();

        /// <summary>whether a folder is where an emulator keeps what was installed into it; what to choose instead</summary>
        static string EmulatorHint(string folder)
        {
            string[] parts = folder.ToLowerInvariant().Split('\\', '/').Where(p => p != "").ToArray();
            if (parts.Length < 3 || parts[^1] != "registered" || parts[^2] != "contents") return null;
            if (parts.Contains("ryujinx"))
                return "Ryujinx does not keep games in this folder: choose the folder with the game's .nsp or .xci and its 13.0.5 update (Ryujinx lists it under " +
                       "Options > Settings > General > Game Directories).";
            if (parts[^3] is "user" or "nintendo")
                return "The emulator keeps only what was installed into it here (an update, DLC); the game itself stays where its file is: choose the folder with the game's .nsp or .xci.";
            return null;
        }

        /// <summary>why the folder can't be used, in a sentence for the setup screen; null: it can</summary>
        string FolderProblem(GameContent program)
        {
            string hint = EmulatorHint(Folder);
            string Say(string what, string otherwise) => what + " " + (hint ?? otherwise);
            if (Contents.Count == 0 && Unread.Count == 0)
                return Say("There are no game files here (.nsp, .xci, .nsz or .nca).", "Choose the folder with the game's .nsp or .xci and its 13.0.5 update.");
            var ours = Contents.Where(c => c.App == Smash).ToList();
            var others = Contents.Where(c => c.App != Smash).Select(c => c.App.ToString("X16")).Distinct().OrderBy(a => a).ToList();
            if (ours.Count == 0 && others.Count > 0)
                return Say("There are " + (others.Count == 1 ? "another game's files" : "the files of " + others.Count + " other games") + " here (" + string.Join(", ", others.Take(3)) +
                           "), but not Super Smash Bros. Ultimate's.", "Choose the folder with Super Smash Bros. Ultimate's .nsp or .xci and its 13.0.5 update.");
            if (Contents.Count == 0)
                return Unread.All(u => u.Contains("key")) ? "The game files here cannot be read with these keys: they are too old, or another console's. (" + Unread[0] + ")"
                                                          : "The game files here cannot be read. (" + Unread[0] + ")";
            var cut = new[] { program, program?.Data == "patch" ? BaseOf(program) : null }.FirstOrDefault(c => c != null && c.Incomplete);
            if (cut != null)
                return cut.Where + " is incomplete: the file ends before the game's data does (a download or an unpacking cut short, or one part of a split archive). Get the whole file again.";
            if (ours.Count > 0 && !ours.Any(c => c.Type == "program"))
                return Say("There " + (ours.All(c => c.Kind == "dlc") ? "is the game's DLC" : "are files of the game") + " here, but not the game itself (its .nsp or .xci).",
                           "Put the game's .nsp or .xci and its 13.0.5 update in this folder.");
            if (program?.Data == "patch" && BaseOf(program) == null)
                return Say("There is the game's update here, but not the game itself (its .nsp or .xci).", "Copy the game's .nsp or .xci into this folder.");
            return null;
        }

        /// <summary>what was found, a line each, for the log</summary>
        public List<string> Summary()
        {
            var lines = new List<string>();
            var ours = Contents.Where(c => c.App == Smash).ToList();
            foreach (var c in ours.Where(c => c.Type == "program"))
                lines.Add((c.Kind == "base" ? "the game" : "the game's update") + ": " + (GameVersion.Of(c) ?? (c.Version is uint v ? "v" + (v >> 16) : "version unknown")) + " - " + c.Where);
            int dlc = ours.Where(c => c.Kind == "dlc").Select(c => c.TitleId).Distinct().Count();
            if (dlc > 0) lines.Add("DLC: " + dlc + " add-on content" + (dlc == 1 ? "" : "s"));
            foreach (string folder in ExtraFolders) lines.Add("from an emulator: " + folder);
            int others = Contents.Where(c => c.App != Smash).Select(c => c.App).Distinct().Count();
            if (others > 0) lines.Add("(" + others + " other game" + (others == 1 ? "" : "s") + " here, not looked at)");
            if (Unread.Count > 0) lines.Add("(" + Unread.Count + " file" + (Unread.Count == 1 ? "" : "s") + " could not be read: " + Unread[0] + (Unread.Count > 1 ? ", ..." : "") + ")");
            return lines;
        }
    }
}
