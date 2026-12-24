// SPDX-License-Identifier: GPL-3.0-or-later
// The setup of an OpenSmash whose program came finished: what the game needs of the player's own files, in dump/ of its folder.
//   dump/exefs            the game's program (main, sdk, subsdk0...), which the runtime reads when the game starts
//   dump/modules/romfs.*  where the game's data is: in the player's own files, which stay where they are (GameData.cs)
//   dump/modules/aoc.cfg  the DLC there is; aoc.none: none
//   dump/fonts            the console's fonts from a firmware; fonts.none: the open ones that OpenSmash has
//   dump/build_folders.txt, game_source.txt, version.txt: where all that is from
// It takes seconds and copies nothing big. It can be done again at any time: over the same files, or over others.
// tools/build_game.py does the same for a build from source, step by step, and says more about each file.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Runtime.Intrinsics.X86;
using System.Text;
using System.Threading;

namespace OpenSmash.Core.GameFiles
{
    /// <summary>Firmware: a folder; "" for none; null for as it was</summary>
    public sealed record SetupFolders(string Game, string Keys, string Firmware = null);

    public sealed class GameSetup
    {
        public static readonly string[] Steps = { "Your game files", "The game's program", "The fonts", "The game's data and its update", "Your DLC" };
        static readonly string[] Program = { "main", "main.npdm", "rtld", "sdk", "subsdk0" };
        static readonly string[] Fonts = { "nintendo_udsg-r_std_003.bfttf", "nintendo_udsg-r_org_zh-cn_003.bfttf", "nintendo_udsg-r_ext_zh-cn_003.bfttf",
                                           "nintendo_udjxh-db_zh-tw_003.bfttf", "nintendo_udsg-r_ko_003.bfttf", "nintendo_ext_003.bfttf" };
        readonly string _root, _dump, _modules;
        readonly Action<string> _log;
        readonly CancellationToken _stop;

        GameSetup(string root, Action<string> log, CancellationToken stop)
        {
            _root = Path.GetFullPath(root); _log = log; _stop = stop;
            _dump = Path.Combine(_root, "dump");
            _modules = Path.Combine(_dump, "modules");
        }

        void Step(int i) { _stop.ThrowIfCancellationRequested(); _log($"[{i + 1}/{Steps.Length}] {Steps[i]}"); }

        /// <summary>why this PC cannot run the program, or null</summary>
        static string PcProblem(string root)
        {
            if (!(Avx2.IsSupported && Bmi2.IsSupported && Fma.IsSupported && Lzcnt.IsSupported))
                return "This PC's processor has no AVX2, which OpenSmash needs (Intel since 2013, AMD since 2015). In a virtual machine, the host has to pass it through.";
            if (OperatingSystem.IsLinux() && !VulkanIsThere())
                return "No Vulkan driver is installed. The game draws through Vulkan: install your graphics card's driver (Mesa's covers AMD and Intel; NVIDIA has its own), then set up again.";
            // (the game's program, and what the game writes as it runs: shaders, saves)
            long free = new DriveInfo(root).AvailableFreeSpace;
            return free >= 1L << 30 || File.Exists(Path.Combine(root, "dump", "exefs", "main")) ? null
                : $"There are only {free / 1e9:N1} GB free in {root}, and OpenSmash needs 1 GB there: free some space, or move OpenSmash to a disk with room.";
        }

        static bool VulkanIsThere()
        {
            if (!NativeLibrary.TryLoad("libvulkan.so.1", out _)) return false;
            if (new[] { "VK_ICD_FILENAMES", "VK_DRIVER_FILES", "VK_ADD_DRIVER_FILES" }.Any(n => !string.IsNullOrEmpty(Environment.GetEnvironmentVariable(n)))) return true;
            string home = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
            var folders = (Environment.GetEnvironmentVariable("XDG_DATA_DIRS") is { Length: > 0 } d ? d.Split(':') : Array.Empty<string>())
                .Concat(new[] { "/usr/share", "/usr/local/share", "/etc", "/run/opengl-driver/share", Path.Combine(home, ".local", "share") });
            return folders.Where(f => f != "").Select(f => Path.Combine(f, "vulkan", "icd.d")).Any(f => Directory.Exists(f) && Directory.EnumerateFiles(f, "*.json").Any());
        }

        public static string KeysProblem(string folder) => File.Exists(Path.Combine(folder ?? "", "prod.keys")) ? null : "There is no prod.keys in " + folder + ".";

        /// <summary>the folders that the last setup read</summary>
        public static Dictionary<string, string> SavedFolders(string root)
        {
            var saved = new Dictionary<string, string>();
            string path = Path.Combine(root, "dump", "build_folders.txt");
            if (File.Exists(path))
                foreach (string line in File.ReadLines(path))
                    if (line.IndexOf('=') is int at && at > 0) saved[line.Substring(0, at)] = line.Substring(at + 1).Trim();
            return saved;
        }

        /// <summary>Run, and everything it says in build/logs/installer_window.log as well</summary>
        public static void RunLogged(string root, SetupFolders folders, Action<string> log, CancellationToken stop = default)
        {
            string path = Path.Combine(root, "build", "logs", "installer_window.log");
            Directory.CreateDirectory(Path.GetDirectoryName(path));
            using var file = new StreamWriter(path, false) { AutoFlush = true };
            try { Run(root, folders, line => { file.WriteLine(line); log(line); }, stop); }
            catch (Exception e) { file.WriteLine(e is GameFilesException || e is OperationCanceledException ? "ERROR: " + e.Message : "ERROR: " + e); throw; }
        }

        public static void Run(string root, SetupFolders folders, Action<string> log, CancellationToken stop = default)
        {
            if (PcProblem(root) is string problem) throw new GameFilesException(problem);
            if (!Directory.Exists(folders.Game)) throw new GameFilesException("There is no folder " + folders.Game + ".");
            if (KeysProblem(folders.Keys) is string none) throw new GameFilesException(none);
            new GameSetup(root, log, stop).Run(folders);
        }

        void Run(SetupFolders folders)
        {
            Directory.CreateDirectory(_modules);
            var keys = new KeySet(folders.Keys);
            Step(0);
            var scan = GameScan.Of(folders.Game, folders.Keys, path => Nsz.Plain(path, Path.Combine(_dump, "nsz"), _log, _stop), null, _stop);
            foreach (string line in scan.Summary()) _log("  " + line);
            if (scan.Program == null) throw new GameFilesException(scan.Problem);
            _log("  program: " + scan.Program.Where);
            var saved = SavedFolders(_root);
            string firmware = folders.Firmware ?? saved.GetValueOrDefault("firmware") ?? "";
            if (firmware != "" && !Directory.Exists(firmware)) firmware = "";
            RomfsFiles.Write(Path.Combine(_dump, "build_folders.txt"),
                             new[] { "game=" + Path.GetFullPath(folders.Game), "keys=" + Path.GetFullPath(folders.Keys) }.Concat(firmware != "" ? new[] { "firmware=" + Path.GetFullPath(firmware) } : Array.Empty<string>()));

            Step(1);
            using (var nca = scan.Program.Open(keys)) CopyProgram(nca, scan.Program, folders.Game);
            Step(2);
            SetUpFonts(folders.Game, folders.Firmware ?? "", keys);
            Step(3);
            ConnectData(scan, folders.Game, keys);
            Step(4);
            FindDlc(scan, folders, keys);

            RomfsFiles.Write(Path.Combine(_root, "version.txt"), new[]
            {
                GameVersion.Required, "# game version of this folder: the version, then what it is made of", "main " + GameVersion.MainBuildId, "data.arc " + GameVersion.Required,
            });
            // (older versions wrote the game's program out as the recompiled game has it: 150 MB)
            foreach (string name in new[] { "main", "subsdk0", "sdk" })
                foreach (string kind in new[] { ".module.bin", ".reloc.bin" }) File.Delete(Path.Combine(_modules, name + kind));
            _log("");
            _log("Done: the game is ready.");
        }

        // ---- the program --------------------------------------------------------------------------------------------
        void CopyProgram(Nca nca, GameContent program, string game)
        {
            string exefs = Path.Combine(_dump, "exefs"), partial = exefs + ".partial";
            if (Directory.Exists(partial)) Directory.Delete(partial, true);
            var section = nca.Section(1) ?? throw new GameFilesException(program.Where + " is not the game's program.");
            var files = Listings.Files(section);
            string[] missing = Program.Where(n => !files.Any(f => f.Name == n)).ToArray();
            if (missing.Length > 0) throw new GameFilesException(program.Where + " has no " + string.Join(", ", missing) + ": it is not the game's program.");
            // (in order: main, which says the version, may be the last)
            foreach (var file in files) { _stop.ThrowIfCancellationRequested(); section.CopyTo(file with { Name = program.Where }, Path.Combine(partial, Path.GetFileName(file.Name))); }
            string id = GameVersion.BuildIdOf(Path.Combine(partial, "main"));
            if (id != GameVersion.MainBuildId)
            {
                Directory.Delete(partial, true);
                string said = GameVersion.Of(program), name = GameVersion.NameOf(id) ?? (said != GameVersion.Required ? said : null);
                throw new GameFilesException(GameVersion.Needs("the program in " + program.Where + " is " + (name != null ? "version " + name : "another version"), game));
            }
            foreach (string name in Program.Where(n => !n.Contains('.')))
                if (!Nso.Whole(Path.Combine(partial, name))) throw new GameFilesException(program.Where + " is damaged (" + name + " is not as it should be). Get the whole file again.");
            Directory.CreateDirectory(exefs);
            foreach (string file in Directory.GetFiles(partial)) File.Move(file, Path.Combine(exefs, Path.GetFileName(file)), true);
            Directory.Delete(partial, true);
            RomfsFiles.Write(Path.Combine(_dump, "game_source.txt"), new[]
            {
                program.App.ToString("X16") + " " + program.Kind + " " + (program.Version is uint v ? v.ToString() : "-"),
                program.DisplayVersion + "\t" + program.Path + "\t" + (program.Container != null ? program.Name : ""),
            });
            _log("  version " + GameVersion.Required);
        }

        // ---- the fonts ------------------------------------------------------------------------------------------------
        string[] MissingFonts(string folder) => Fonts.Where(n => !File.Exists(Path.Combine(folder, n))).ToArray();

        void SetUpFonts(string game, string firmware, KeySet keys)
        {
            string fonts = Path.Combine(_dump, "fonts"), none = fonts + ".none";
            if (MissingFonts(fonts).Length > 0)
            {
                string own = Path.Combine(game, "fonts");
                if (MissingFonts(own).Length == 0)
                {
                    Directory.CreateDirectory(fonts);
                    foreach (string n in Fonts) File.Copy(Path.Combine(own, n), Path.Combine(fonts, n), true);
                    _log("  the console's fonts, from " + own);
                }
                else if (firmware != "") FontsOf(firmware, fonts, keys);
            }
            else _log("  the console's fonts are there already");
            string[] missing = MissingFonts(fonts);
            if (missing.Length == 0) { File.Delete(none); return; }
            string open = Path.Combine(_root, "third_party", "fonts_open");
            string[] gone = Fonts.Select(n => Path.ChangeExtension(n, ".ttf")).Where(n => !File.Exists(Path.Combine(open, n))).ToArray();
            if (gone.Length > 0) throw new GameFilesException("OpenSmash's own fonts are missing in " + open + " (" + string.Join(", ", gone) + "): unpack OpenSmash again.");
            if (firmware != "")
                _log("  WARNING: these fonts were not in " + firmware + ": " + string.Join(", ", missing) + ". Most often the firmware is newer than your keys. OpenSmash's own are used for them.");
            else _log("  OpenSmash's own fonts (for the console's, choose your firmware's folder in the settings)");
            RomfsFiles.Write(none, new[] { "no firmware was given: the game uses the open fonts of third_party/fonts_open; give --firmware to take your firmware's" });
        }

        void FontsOf(string firmware, string fonts, KeySet keys)
        {
            foreach (var (path, name) in GameScan.Files(firmware, 0).Contents)
            {
                _stop.ThrowIfCancellationRequested();
                try
                {
                    using var nca = new Nca(path, keys);
                    if (nca.Section(0) is not Section section) continue;
                    foreach (var file in Listings.Romfs(section).Where(f => f.Name.EndsWith(".bfttf", StringComparison.Ordinal)))
                    {
                        section.CopyTo(file, Path.Combine(fonts, Path.GetFileName(file.Name)));
                        _log("  " + Path.GetFileName(file.Name));
                    }
                }
                catch (Exception e) when (e is GameFilesException || e is IOException || e is ArgumentException || e is OverflowException) { }   // (no fonts in it, or under keys we lack)
            }
        }

        // ---- the data -------------------------------------------------------------------------------------------------
        void ConnectData(GameScan scan, string game, KeySet keys)
        {
            foreach (string name in RomfsFiles.Relocate(_modules)) _log("  dump/modules/" + name + ": this folder was moved or copied: its files are named by their place here now");
            string cfg = Path.Combine(_modules, "romfs.cfg"), whole = Path.Combine(_modules, "romfs_vanilla.cfg"), stamp = Path.Combine(_modules, "romfs.made.txt");
            string image = Path.Combine(game, "romfs.bin");
            var program = scan.Program;
            var own = program.Data == "patch" ? scan.BaseOf(program) : null;
            string[] sources = File.Exists(image) ? new[] { image } : own != null ? new[] { own.Path, program.Path } : new[] { program.Path };
            // (made from these very files already: a game with an earlier update merged in takes minutes. Mods read romfs.cfg with theirs
            // in it, and keep it as it was beside it)
            string made = string.Join("\n", sources.Select(Path.GetFullPath).Select(p => new FileInfo(p) is var f ? $"{f.Length} {new DateTimeOffset(f.LastWriteTimeUtc).ToUnixTimeMilliseconds()} {p}" : p));
            if (File.Exists(stamp) && File.ReadAllText(stamp).Trim() == made && RomfsFiles.Whole(cfg)) _log("  already connected");
            else
            {
                File.Delete(stamp);
                if (File.Exists(image)) PlainImage(image, cfg);
                else if (program.Data == null)
                    throw new GameFilesException(program.Where + " holds no game data: get the whole file again.");
                else if (own != null)
                {
                    string baseCfg = Path.Combine(_modules, "romfs_base.cfg");
                    using var first = own.Open(keys);
                    using var patch = new UpdatePatch(program.Open(keys));
                    RomfsFiles.WritePlain(baseCfg, first);
                    UpdateOverBase.Apply(patch, baseCfg, keys, first.Base, _modules, Environment.GetEnvironmentVariable("SSBU_VERIFY_UPDATE") == "1", _log, _stop);
                }
                else using (var nca = program.Open(keys)) RomfsFiles.WritePlain(cfg, nca);
                try { CheckData(cfg, game); }
                catch { File.Delete(cfg); throw; }   // (or the game would look ready)
                if (File.Exists(whole)) File.Copy(cfg, whole, true);
                RomfsFiles.Write(stamp, new[] { made });
            }
            _log("  read where it is: " + string.Join(", ", sources.Select(Path.GetFileName)) + " must stay in " + Path.GetDirectoryName(Path.GetFullPath(sources[0])));
        }

        static void PlainImage(string image, string cfg)
        {
            using (var file = new FileImage(image))
                if (file.Read(0, 8) is var head && (head.Length < 8 || head.I64(0) != 0x50))
                    throw new GameFilesException(image + " is not the game's data as a plain RomFS image (unencrypted, with the 13.0.5 update applied). Remove it, and OpenSmash reads the data from the game's own files instead.");
            RomfsFiles.Write(cfg, new[] { Path.GetFullPath(image), "0" });
        }

        static void CheckData(string cfg, string game)
        {
            using var data = new RomfsImage(cfg);
            uint? version = DataArc.ReadVersion(data, DataArc.In(data).Offset);
            if (version != GameVersion.DataArcVersion)
                throw new GameFilesException(GameVersion.Needs("the game's data is " + (version is uint v ? "version " + DataArc.Text(v) : "an early release's"), game));
        }

        // ---- the DLC --------------------------------------------------------------------------------------------------
        void FindDlc(GameScan scan, SetupFolders folders, KeySet keys)
        {
            string list = Path.Combine(_modules, "aoc.cfg"), none = Path.Combine(_modules, "aoc.none"), folder = Path.Combine(folders.Game, "dlc");
            var paths = new List<string>();
            // (the game's dlc folder, however deep; else what the scan found)
            if (Directory.Exists(folder))
                paths.AddRange(Directory.EnumerateFiles(folder, "*", new EnumerationOptions { RecurseSubdirectories = true, IgnoreInaccessible = true }));
            paths.AddRange(scan.Contents.Where(c => c.Kind == "dlc" && c.App == scan.Program.App).Select(c => c.Path));
            var found = Dlc.Find(paths.Distinct(), keys, scan.Program.App, _stop);
            bool had = File.Exists(list);
            if (found.Count == 0 && !had) { _log("  none"); RomfsFiles.Write(none, new[] { "no DLC was found in the game files; give --game to look again" }); return; }
            int count = found.Count == 0 ? Dlc.Read(list).Count : Dlc.Add(list, found, scan.Program.App);   // (DLC added in the settings from elsewhere stays)
            File.Delete(none);
            _log($"  {count} add-on contents");
        }
    }

    /// <summary>aoc.cfg: a line "index title-id v-version ..." for each add-on content, which the runtime tells the game about</summary>
    public static class Dlc
    {
        static readonly string[] Packages = { ".nsp", ".xci", ".nsz", ".nca" };

        /// <summary>the add-on contents of a game in these files, from their metadata: index -> line; of one twice, the newest</summary>
        public static SortedDictionary<int, string> Find(IEnumerable<string> paths, KeySet keys, ulong app, CancellationToken stop)
        {
            var found = new SortedDictionary<int, string>();
            foreach (string path in paths.Where(p => Packages.Any(e => p.EndsWith(e, StringComparison.OrdinalIgnoreCase)) || Path.GetFileName(p) == "00"))
            {
                stop.ThrowIfCancellationRequested();
                try
                {
                    foreach (var (_, nca) in Package.Open(path, keys, ".cnmt.nca") is { Count: > 0 } inside ? inside : new List<(string, Nca)> { ("", new Nca(path, keys)) })
                        using (nca)
                        {
                            if (nca.ContentType != 1 || nca.Section(1) is not Section section) continue;
                            foreach (var file in Listings.Files(section).Where(f => f.Name.EndsWith(".cnmt", StringComparison.Ordinal)))
                            {
                                byte[] m = section.Read(file.Offset, file.Size);
                                if (m[12] != 0x82) continue;   // (add-on content: its header has the game's title id, and the version it needs)
                                ulong title = (ulong)m.I64(0), owner = (ulong)m.I64(0x20);
                                if (owner != app) continue;
                                int index = (int)(title - (owner + 0x1000));
                                string line = $"{index} {title:X16} v{m.U32(8) >> 16} needs application v{m.U32(0x28) >> 16}";
                                if (!found.TryGetValue(index, out string have) || VersionOf(have) < VersionOf(line)) found[index] = line;
                            }
                        }
                }
                catch (Exception e) when (e is GameFilesException || e is IOException || e is UnauthorizedAccessException || e is ArgumentException || e is IndexOutOfRangeException || e is OverflowException) { }   // (under a key we lack: not one we can say anything about)
            }
            return found;
        }

        static int VersionOf(string line) => line.Split(' ') is { Length: > 2 } words && words[2].StartsWith('v') && int.TryParse(words[2].AsSpan(1), out int v) ? v : -1;

        public static SortedDictionary<int, string> Read(string path)
        {
            var lines = new SortedDictionary<int, string>();
            if (File.Exists(path))
                foreach (string line in File.ReadLines(path))
                    if (int.TryParse(line.Split(' ', '\t')[0], out int index) && index > 0) lines[index] = line.TrimEnd();
            return lines;
        }

        /// <summary>adds these to the list; how many it has then</summary>
        public static int Add(string path, SortedDictionary<int, string> found, ulong app)
        {
            var lines = Read(path);
            foreach (var (index, line) in found) if (!lines.TryGetValue(index, out string have) || VersionOf(have) < VersionOf(line)) lines[index] = line;
            RomfsFiles.Write(path, lines.Values.Prepend($"# add-on content of {app:X16}: <index> <title id> <version> (tools/nca.py aoc-cfg)"));
            return lines.Count;
        }
    }
}
