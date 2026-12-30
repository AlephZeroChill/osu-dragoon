// SPDX-License-Identifier: GPL-3.0-or-later
// The setup of a finished package (OpenSmash.Core/GameFiles) over a made-up game: MadeUpGame.cs.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using OpenSmash.Core;
using OpenSmash.Core.GameImport;

static class GameFilesChecks
{
    public static void Run(Action<bool, string> check)
    {
        string root = Path.Combine(Path.GetTempPath(), "opensmash game files " + Guid.NewGuid().ToString("N"));
        string emulators = Environment.GetEnvironmentVariable("OPENSMASH_EMULATOR_REGISTERED");
        Environment.SetEnvironmentVariable("OPENSMASH_EMULATOR_REGISTERED", "0");   // (this PC's own are no part of it)
        try
        {
            Setup(check, root);
            Problems(check, Path.Combine(root, "problems"));
            Compressed(check, Path.Combine(root, "nsz"));
            Emulator(check, Path.Combine(root, "emulator"));
            Picks(check);
            Entries(check, Path.Combine(root, "dlc"));
            Fonts(check, Path.Combine(root, "fonts"));
        }
        finally
        {
            Environment.SetEnvironmentVariable("OPENSMASH_EMULATOR_REGISTERED", emulators);
            if (Directory.Exists(root)) Directory.Delete(root, true);
        }
    }

    /// <summary>a folder of OpenSmash as a package has it, as far as the setup looks</summary>
    static string Home(string root)
    {
        string fonts = Path.Combine(root, "third_party", "fonts_open");
        Directory.CreateDirectory(fonts);
        foreach (string n in new[] { "nintendo_udsg-r_std_003", "nintendo_udsg-r_org_zh-cn_003", "nintendo_udsg-r_ext_zh-cn_003", "nintendo_udjxh-db_zh-tw_003", "nintendo_udsg-r_ko_003", "nintendo_ext_003" })
            File.WriteAllText(Path.Combine(fonts, n + ".ttf"), "a font");
        return root;
    }

    static string[] SetUp(string home, string game, string keys)
    {
        var said = new List<string>();
        GameSetup.RunLogged(home, new SetupFolders(game, keys), said.Add);
        return said.ToArray();
    }

    static string Failure(Action act)
    {
        try { act(); return "(it went through)"; }
        catch (GameFilesException e) { return e.Message; }
    }

    static void Fonts(Action<bool, string> check, string root)
    {
        string home = Home(Path.Combine(root, "home")), game = Path.Combine(root, "game"), keys = Path.Combine(root, "keys"), firmware = Path.Combine(root, "firmware");
        string fonts = Path.Combine(home, "dump", "fonts");
        string[] names = Directory.GetFiles(Path.Combine(home, "third_party", "fonts_open")).Select(f => Path.GetFileNameWithoutExtension(f) + ".bfttf").ToArray();
        var made = new MadeUpGame();
        made.Write(game, keys);
        string[] With(string folder) { var said = new List<string>(); GameSetup.Run(home, new SetupFolders(game, keys, folder), said.Add); return said.ToArray(); }

        made.WriteFirmware(Path.Combine(root, "half"), names[..3]);
        var half = With(Path.Combine(root, "half"));
        check(half.Any(l => l.Contains("WARNING") && names[3..].All(l.Contains) && !names[..3].Any(l.Contains)) && File.Exists(fonts + ".none"), "fonts: those that a firmware lacks are named, and the game has OpenSmash's own");
        made.WriteFirmware(firmware, names);
        With(firmware);
        check(names.All(n => File.ReadAllBytes(Path.Combine(fonts, n)).SequenceEqual(MadeUpGame.Font(n))) && !File.Exists(fonts + ".none"), "fonts: the console's, out of its firmware");
        check(Directory.GetFiles(fonts).Length == names.Length, "fonts: and nothing else of it");
        Directory.Delete(firmware, true);
        check(With("").Any(l => l.Contains("there already")) && names.All(n => File.Exists(Path.Combine(fonts, n))) && !File.Exists(fonts + ".none"), "fonts: they stay when the firmware is gone");
    }

    static uint Crc(byte[] data)   // (written out by the definition, bit by bit from the highest: not as the launcher has it)
    {
        static uint Turned(uint v, int bits) { uint r = 0; for (int i = 0; i < bits; i++) r |= (v >> i & 1) << (bits - 1 - i); return r; }
        uint crc = 0xFFFFFFFF;
        foreach (byte b in data)
        {
            crc ^= Turned(b, 8) << 24;
            for (int i = 0; i < 8; i++) crc = (crc & 0x80000000) != 0 ? crc << 1 ^ 0x04C11DB7 : crc << 1;
        }
        return Turned(~crc, 32);
    }

    /// <summary>the first line of a romfs.crypt, as tools/nca.py write_crypt and runtime/hle_fs.c rom_crypt_open have it</summary>
    static bool Headed(string[] lines) => lines[0] == "#romfs.crypt\t" + (lines.Length - 1) + "\t"
        + Crc(Encoding.UTF8.GetBytes(string.Concat(lines.Skip(1).Select(l => l[(l.IndexOf('\t') + 1)..] + "\n")))).ToString("x8");

    static byte[] Whole(string cfg) { using var image = new RomfsImage(cfg); return Images.Read(image, 0, image.Size); }

    static void Setup(Action<bool, string> check, string root)
    {
        string home = Home(Path.Combine(root, "home")), game = Path.Combine(root, "game"), keys = Path.Combine(root, "keys"), modules = Path.Combine(home, "dump", "modules");
        var made = new MadeUpGame();
        made.Write(game, keys);
        var said = SetUp(home, game, keys);
        check(GameSetup.Steps.Select((s, i) => $"[{i + 1}/5] {s}").SequenceEqual(said.Where(l => l.StartsWith("["))), "setup: its steps, in order");
        check(File.ReadAllLines(Path.Combine(home, "build", "logs", "installer_window.log")).SequenceEqual(said), "setup: its log has every line");
        check(made.Program.All(f => File.ReadAllBytes(Path.Combine(home, "dump", "exefs", f.Key)).SequenceEqual(f.Value)), "setup: the update's program");
        check(Whole(Path.Combine(modules, "romfs.cfg")).SequenceEqual(made.Updated), "setup: the game's data with the update over it, byte for byte");
        check(!made.Updated.SequenceEqual(made.Original) && Whole(Path.Combine(modules, "romfs_base.cfg")).Take(made.Original.Length).SequenceEqual(made.Original), "setup: and the original's beside it");
        check(Directory.GetFiles(modules).Sum(f => new FileInfo(f).Length) < 20000, "setup: the data stays where it is");
        check(File.ReadAllLines(Path.Combine(modules, "aoc.cfg")).Skip(1).SequenceEqual(new[] { "1 01006A800016F001 v2 needs application v31" }), "setup: the DLC");
        check(File.ReadLines(Path.Combine(home, "version.txt")).First() == "13.0.5" && File.Exists(Path.Combine(home, "dump", "fonts.none")), "setup: the version, and no firmware's fonts");
        var saved = GameSetup.SavedFolders(home);
        check(saved["game"] == game && saved["keys"] == keys && !saved.ContainsKey("firmware"), "setup: the folders for the next time");
        check(!File.ReadAllText(Path.Combine(home, "build", "logs", "installer_window.log")).Contains("header_key"), "setup: no key is ever written down");

        // romfs.crypt: its first line fits (the game refuses the data otherwise), and what 0.6.4's tools wrote for the same file goes
        string crypt = Path.Combine(modules, "romfs.crypt"), update = Path.Combine(game, "Update.nsp");
        string[] wrote = File.ReadAllLines(crypt);
        check(Headed(wrote) && wrote.Count(l => l.Split('\t')[1] == "=" && l.StartsWith(update + "\t")) > 3, "setup: romfs.crypt has its sum, and samples of the update");
        check(GameSource.Missing(home).Count == 0 && GameSource.Fits(home, update, update) == "", "setup: the samples are the update's own bytes");
        var old = wrote.Skip(1).Append(update + "\t=\t0\t16\t00000000").Append(update + "\t0\t99999999\t7\t" + new string('0', 32) + "\t" + new string('0', 16)).Append("elsewhere.nsp" + wrote.First(l => l.Split('\t').Length == 6)[wrote.First(l => l.Split('\t').Length == 6).IndexOf('\t')..]).ToArray();
        File.WriteAllLines(crypt, old.Prepend("#romfs.crypt\t1\t00000000"));
        File.SetLastWriteTimeUtc(update, DateTime.UtcNow.AddMinutes(-9));
        SetUp(home, game, keys);
        string[] anew = File.ReadAllLines(crypt);
        check(Headed(anew) && anew.Count(l => l.StartsWith("elsewhere.nsp")) == 1 && anew.Where(l => !l.StartsWith("elsewhere.nsp") && !l.StartsWith("#")).ToHashSet().SetEquals(wrote.Skip(1)),
              "setup again: romfs.crypt is written anew, without the old lines and samples of the same file");
        check(Whole(Path.Combine(modules, "romfs.cfg")).SequenceEqual(made.Updated), "setup again: the data is right");
        check(Encoding.UTF8.GetBytes("123456789") is var nine && Crc(nine) == 0xCBF43926, "the sum is the usual CRC-32");

        // again, with mods on: they read romfs.cfg with theirs in it, and it stays
        string cfg = Path.Combine(modules, "romfs.cfg"), vanilla = Path.Combine(modules, "romfs_vanilla.cfg");
        File.Copy(cfg, vanilla);
        File.AppendAllText(cfg, Path.Combine(game, "Update.nsp") + "\n");
        string modded = File.ReadAllText(cfg);
        check(SetUp(home, game, keys).Any(l => l.Contains("already connected")) && File.ReadAllText(cfg) == modded, "setup again: the same files are not connected again, and mods stay on");
        File.SetLastWriteTimeUtc(Path.Combine(game, "Update.nsp"), DateTime.UtcNow.AddMinutes(-5));
        check(!SetUp(home, game, keys).Any(l => l.Contains("already connected")) && File.ReadAllText(cfg) != modded && File.ReadAllText(cfg) == File.ReadAllText(vanilla),
              "setup again: another file is, and is what the game without mods reads");

        // what older versions left, and a folder that was moved
        foreach (string n in new[] { "main.module.bin", "sdk.reloc.bin", "libhook.module.bin" }) File.WriteAllText(Path.Combine(modules, n), "old");
        string moved = Path.Combine(root, "home moved");
        Directory.Move(home, moved);
        modules = Path.Combine(moved, "dump", "modules");
        SetUp(moved, game, keys);
        check(Whole(Path.Combine(modules, "romfs.cfg")).SequenceEqual(made.Updated), "setup in a folder that was moved");
        check(!File.Exists(Path.Combine(modules, "main.module.bin")) && !File.Exists(Path.Combine(modules, "sdk.reloc.bin")) && File.Exists(Path.Combine(modules, "libhook.module.bin")),
              "setup: the game's modules that older versions wrote are gone, a plugin's are not");

        // the data as one plain image
        File.WriteAllBytes(Path.Combine(game, "romfs.bin"), made.Updated);
        SetUp(moved, game, keys);
        check(File.ReadAllLines(Path.Combine(modules, "romfs.cfg"))[1] == "0" && Whole(Path.Combine(modules, "romfs.cfg")).SequenceEqual(made.Updated), "setup: a romfs.bin in the game folder is used as it is");
        File.WriteAllBytes(Path.Combine(game, "romfs.bin"), made.Original);
        check(Failure(() => SetUp(moved, game, keys)).Contains("the game's data is an early release's"), "setup: one of another version is not");
    }

    static void Problems(Action<bool, string> check, string root)
    {
        string home = Home(Path.Combine(root, "home")), keys = Path.Combine(root, "keys");
        int n = 0;
        void Says(string words, Action<string> change, string what, MadeUpGame made = null)
        {
            string game = Path.Combine(root, "game" + ++n);
            (made ?? new MadeUpGame()).Write(game, keys);
            change(game);
            string said = Failure(() => SetUp(home, game, keys));
            check(said.Contains(words), "a problem: " + what + ": " + said);
            check(!File.Exists(Path.Combine(home, "dump", "modules", "romfs.cfg")), "and nothing is set up from it");
        }
        void Damage(string file, int at) { byte[] b = File.ReadAllBytes(file); b[at] ^= 1; File.WriteAllBytes(file, b); }
        Says("There are no game files here", g => { Directory.Delete(g, true); Directory.CreateDirectory(g); }, "an empty folder");
        Says("without its 13.0.5 update", g => File.Delete(Path.Combine(g, "Update.nsp")), "no update");
        Says("but not the game itself", g => File.Delete(Path.Combine(g, "Game [v0].nsp")), "no game");
        Says("(Update.nsp: the file is incomplete", g => { using var f = File.OpenWrite(Path.Combine(g, "Update.nsp")); f.SetLength(f.Length / 2); }, "half an update");
        Says("this is the game's update v30", g => { }, "an earlier update", new MadeUpGame(titleVersion: 30 << 16));
        Says("the game's data is version 13.0.4", g => { }, "an update that says 13.0.5 with another one's data", new MadeUpGame(dataVersion: 0x0D0004));
        Says("is damaged", g =>
        {   // (a byte of its program: main's third part, in the ExeFS at the update's end)
            var made = new MadeUpGame();
            byte[] file = File.ReadAllBytes(Path.Combine(g, "Update.nsp"));
            int start = file.AsSpan().IndexOf(made.Update.AsSpan(0, 64)), names = "main\0sdk\0subsdk0\0rtld\0main.npdm\0".Length;
            int exefs = made.Update.Length - (0x200 + 0x10 + 5 * 0x18 + names + made.Program.Values.Sum(v => v.Length) + 0x1FF) / 0x200 * 0x200;
            Damage(Path.Combine(g, "Update.nsp"), start + exefs + 0x200 + 0x10 + 5 * 0x18 + names + made.Program["main"].Length - 3);
        }, "a byte that is not as it was");
        File.Delete(Path.Combine(keys, "prod.keys"));
        check(Failure(() => GameSetup.Run(home, new SetupFolders(root, keys), _ => { })).Contains("no prod.keys"), "a problem: no keys");
        string cut = Path.Combine(root, "last");
        new MadeUpGame().Write(cut, keys);
        File.WriteAllLines(Path.Combine(keys, "prod.keys"), File.ReadAllLines(Path.Combine(keys, "prod.keys")).Where(l => !l.StartsWith("titlekek")));
        check(Failure(() => SetUp(home, cut, keys)) is var said && said.Contains("13.0.5 update"), "a problem: a key that is missing: " + said);
    }

    static void Compressed(Action<bool, string> check, string root)
    {
        var made = new MadeUpGame();
        foreach (bool blocks in new[] { false, true })
        {
            string home = Home(Path.Combine(root, "home" + blocks)), game = Path.Combine(root, "game" + blocks), keys = Path.Combine(root, "keys");
            made.Write(game, keys);
            File.Delete(Path.Combine(game, "Game [v0].nsp"));
            string packed = Path.Combine(game, "Game [v0].nsz"), plain = Path.Combine(home, "dump", "nsz", "Game [v0].nsp");
            File.WriteAllBytes(packed, made.BaseNsz(blocks));
            var scan = GameScan.Of(game, keys);
            check(scan.Problem == null && !Directory.Exists(Path.Combine(home, "dump", "nsz")), "a compressed game: known without unpacking it");
            SetUp(home, game, keys);
            var inner = Package.Open(plain, new KeySet(keys)).Single().Nca;
            check(Images.Read(inner.File, inner.Base, inner.Size).SequenceEqual(made.Base), "a compressed game" + (blocks ? " in blocks" : "") + ": its plain copy is the very file");
            inner.Dispose();
            check(Whole(Path.Combine(home, "dump", "modules", "romfs.cfg")).SequenceEqual(made.Updated), "a compressed game: its data");
            DateTime before = File.GetLastWriteTimeUtc(plain);
            SetUp(home, game, keys);
            check(File.GetLastWriteTimeUtc(plain) == before, "a compressed game: unpacked once");
        }
    }

    static void Emulator(Action<bool, string> check, string root)
    {
        // the game's own file in a folder, its update and DLC installed in the emulator that the keys are from
        string home = Home(Path.Combine(root, "home")), game = Path.Combine(root, "game"), keys = Path.Combine(root, "eden", "keys");
        string installed = Path.Combine(root, "eden", "nand", "user", "Contents", "registered");
        var made = new MadeUpGame();
        made.Write(game, keys);
        File.AppendAllText(Path.Combine(keys, "title.keys"), "01006a800016e8000000000000000001 = " + Convert.ToHexString(made.Ticket, 0x180, 16) + "\n");
        foreach (var (name, data) in new[] { (MadeUpGame.Name(2) + ".nca", made.Update), (MadeUpGame.Name(3) + ".cnmt.nca", made.UpdateMeta) })
        {
            Directory.CreateDirectory(Path.Combine(installed, name));
            File.WriteAllBytes(Path.Combine(installed, name, "00"), data);
        }
        File.Delete(Path.Combine(game, "Update.nsp"));
        check(GameScan.Of(game, keys).Problem != null, "an emulator's update: not looked for when that is switched off");
        Environment.SetEnvironmentVariable("OPENSMASH_EMULATOR_REGISTERED", null);
        try
        {
            check(GameScan.Emulators(keys).First() == installed, "the emulators: first the one that the keys are from");
            var said = SetUp(home, game, keys);
            check(said.Any(l => l.Contains("from an emulator: " + installed)) && Whole(Path.Combine(home, "dump", "modules", "romfs.cfg")).SequenceEqual(made.Updated), "an emulator's update over the game's own file");
        }
        finally { Environment.SetEnvironmentVariable("OPENSMASH_EMULATOR_REGISTERED", "0"); }
        check(GameScan.Of(installed, keys).Problem.Contains("The emulator keeps only updates and DLC here."), "the emulator's own folder: what to choose instead");
    }

    static void Picks(Action<bool, string> check)
    {
        GameContent Program(string name, string kind, string shown = null, uint? version = null, string data = null, ulong app = GameScan.Smash, string container = null, string id = null) =>
            new GameContent { Name = name, Path = name, Kind = kind, Type = "program", App = app, TitleId = app, DisplayVersion = shown, Version = version, DataVersion = data, Container = container, ContentId = id };
        string Pick(params GameContent[] of) => Failure(() => throw new GameFilesException(GameScan.Pick(of).Name));
        var game = Program("game", "base", "1.0.0");
        check(Pick(game) == "game", "which program: the only one");
        check(Pick(game, Program("u", "update", "13.0.5", 0x1F0000)) == "u", "which program: the update's rather than the game's");
        check(Pick(game, Program("u30", "update", "13.0.4", 30 << 16), Program("u31", "update", "13.0.5", 31 << 16)) == "u31", "which program: of two updates 13.0.5's");
        check(Pick(game, Program("u30", "update", "13.0.4", 30 << 16), Program("u20", "update", "10.0.0", 20 << 16)) == "u30", "which program: else the newest");
        check(Pick(Program("dump", "base", "13.0.5", data: "13.0.5"), Program("u20", "update", "10.0.0", 20 << 16)) == "dump", "which program: a dump with 13.0.5 merged in rather than an old update");
        check(Pick(game, Program("in", "update", "13.0.5", 0x1F0000, container: "u.nsp", id: "ab"), Program("own", "update", "13.0.5", 0x1F0000, id: "ab")) == "own", "which program: of the same one twice, the file of its own");
        check(Pick(game, Program("other", "base", app: 0x0100000000010000)) == "game", "which program: other games beside it don't matter");
        check(Pick(Program("a", "base", app: 0x0100000000010000), Program("b", "base", app: 0x0100000000020000)).Contains("several games"), "which program: two other games");
        check(Pick().Contains("no program"), "which program: none");
        check(GameScan.KindOf(0x01006A800016F00C) == "dlc" && GameScan.AppOf(0x01006A800016F00C) == GameScan.Smash && GameScan.KindOf(0x01006A800016E800) == "update" && GameScan.AppOf(0x01006A800016E800) == GameScan.Smash, "title ids");
    }

    static void Entries(Action<bool, string> check, string folder)
    {
        string list = Path.Combine(folder, "aoc.cfg");
        Directory.CreateDirectory(folder);
        File.WriteAllLines(list, new[] { "# old", "1 01006A800016F001 v3 needs application v31", "2 01006A800016F002 v1" });
        int count = Dlc.Add(list, new SortedDictionary<int, string> { [1] = "1 01006A800016F001 v2", [2] = "2 01006A800016F002 v5", [12] = "12 01006A800016F00C v0" }, GameScan.Smash);
        check(count == 3 && File.ReadAllLines(list).Skip(1).SequenceEqual(new[] { "1 01006A800016F001 v3 needs application v31", "2 01006A800016F002 v5", "12 01006A800016F00C v0" }), "the list of DLC: the newer of each, and none lost");
        string entry = Shortcuts.Entry("/home/a player/Open$mash");
        check(entry.Contains("Exec=bash \"/home/a player/Open\\$mash/opensmash-launcher.sh\"\n") && entry.Contains("Path=/home/a player/Open$mash\n"), "the applications menu's entry, quoted");
    }
}
