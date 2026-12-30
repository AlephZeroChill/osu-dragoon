using System.Buffers.Binary;
using System.IO.Compression;
using System.Net;
using System.Net.Http;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using OpenSmash.Core;
using OpenSmash.Core.GameImport;
using OpenSmash.Core.Hdr;

/// <summary>Unit tests for native C# HDR install, motion baking, ARCropolis workspace, standard plugins, and Dragoon FileCheck.</summary>
static class NativeHdrChecks
{
    static void Check(bool ok, string message) { if (!ok) throw new Exception("FAIL: " + message); Console.WriteLine("PASS " + message); }

    sealed class FakeHandler(Func<HttpRequestMessage, HttpResponseMessage> respond) : HttpMessageHandler
    {
        protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken cancellationToken)
            => Task.FromResult(respond(request));
    }

    public static void Run(string root)
    {
        TestMotion(root);
        TestArcWorkspace(root);
        TestPortNro();
        TestHdrManagerEndToEnd(root);
        TestFileCheckDragoonRawNro(root);
    }

    static void TestMotion(string root)
    {
        // Build a synthetic motion_list.bin with one motion ("wait1")
        var baseMotions = new Dictionary<ulong, HdrMotion.MotionEntry>
        {
            [DataArc.Hash40("wait1")] = new HdrMotion.MotionEntry
            {
                GameScript = DataArc.Hash40("game_wait1"),
                Flags = 0x0002,
                BlendFrames = 4,
                Animations = { (DataArc.Hash40("wait1.nuanmb"), 0) },
                Scripts = { DataArc.Hash40("effect_wait1") },
                Extra = (0, 0, 12, false),
            },
        };
        byte[] bin = HdrMotion.WriteMotionList(DataArc.Hash40("fighter/mario/motion/body"), baseMotions);
        var (path, parsed) = HdrMotion.ReadMotionList(bin);
        Check(path == DataArc.Hash40("fighter/mario/motion/body") && parsed.Count == 1, "HdrMotion: motion_list.bin round-trips");
        Check(HdrMotion.WriteMotionList(path, parsed).SequenceEqual(bin), "HdrMotion: binary write is deterministic");

        // Apply a YAML patch adding a new move and modifying wait1
        const string yaml = """
# comment
wait1:
  blend_frames: 6
  flags:
    loop: false
    turn: true
  extra:
    cancel_frame: 15
    freeze_during_hitstop: true
special_air_lw:
  game_script: game_specialairlw
  blend_frames: 2
  animations:
    - name: special_air_lw.nuanmb
      unk: 1
  scripts:
    - effect_specialairlw
""";
        var patch = HdrMotion.LoadPatch(yaml);
        var updated = HdrMotion.Apply(parsed, patch);
        Check(updated.Count == 2, "HdrMotion: YAML patch adds new motion");
        var wait1 = updated[DataArc.Hash40("wait1")];
        Check(wait1.BlendFrames == 6 && wait1.Flags == 0x0001 && wait1.Extra == (0, 0, 15, true), "HdrMotion: YAML patch edits flags, blend, extra");
        var newMove = updated[DataArc.Hash40("special_air_lw")];
        Check(newMove.Animations.Count == 1 && newMove.Animations[0].Unk == 1 && newMove.Scripts.Count == 1, "HdrMotion: YAML patch parses inline map list");

        // Bake into mods/hdr-motion and verify Current() & Stamp()
        string tree = Path.Combine(root, "native-hdr-motion");
        string patchDir = Path.Combine(tree, "mods", "hdr", "fighter", "mario", "motion", "body");
        Directory.CreateDirectory(patchDir);
        File.WriteAllText(Path.Combine(patchDir, "motion_patch.yaml"), yaml);
        int written = HdrMotion.Bake(tree, HdrManager.Mods, getVanilla: p => p == "fighter/mario/motion/body/c00/motion_list.bin" ? bin : null);
        Check(written == 8, "HdrMotion: Bake writes c00-c07 motion_list.bin");
        Check(HdrMotion.Current(tree, HdrManager.Mods), "HdrMotion: Current() is true after Bake");
        File.AppendAllText(Path.Combine(patchDir, "motion_patch.yaml"), "\n# changed\n");
        Check(!HdrMotion.Current(tree, HdrManager.Mods), "HdrMotion: Current() detects modified YAML");
    }

    static void TestArcWorkspace(string root)
    {
        string tree = Path.Combine(root, "native-hdr-ws");
        string cfg = Path.Combine(tree, "dump", "skyline", "sd", "ultimate", "arcropolis", "config", "0000", "0000");
        Directory.CreateDirectory(cfg);
        File.WriteAllText(Path.Combine(cfg, "version"), "1");
        File.WriteAllText(Path.Combine(cfg, "workspace_list"), "{\"Default\":\"presets\"}");
        File.WriteAllText(Path.Combine(cfg, "workspace"), "Default");
        ulong otherH = ArcWorkspace.ModHash("my_skin");
        ulong hdrH = ArcWorkspace.ModHash("hdr");
        File.WriteAllText(Path.Combine(cfg, "mod_cache"), $"[{otherH}]");
        File.WriteAllText(Path.Combine(cfg, "presets"), $"[{otherH}]");

        Check(ArcWorkspace.Ready(tree, new[] { "my_skin" }, new[] { "hdr" }), "ArcWorkspace: recognizes known mod_cache form");
        var done = ArcWorkspace.Prepare(tree, new[] { "hdr" }, new[] { "hdr", "my_skin" }, hdrInPlay: false);
        Check(done.Count == 1, "ArcWorkspace: Prepare writes HDR workspace");
        Check(File.ReadAllText(Path.Combine(cfg, "hdr_preset")).Contains(hdrH.ToString()), "ArcWorkspace: hdr_preset contains HDR hash");
        Check(!File.ReadAllText(Path.Combine(cfg, "presets")).Contains(hdrH.ToString()), "ArcWorkspace: Default preset excludes HDR");

        Check(ArcWorkspace.Activate(tree, true) && ArcWorkspace.ActiveIs(tree, ArcWorkspace.Workspace), "ArcWorkspace: Activate(true) switches to HDR");
        Check(ArcWorkspace.Activate(tree, false) && ArcWorkspace.ActiveIs(tree, ArcWorkspace.Default), "ArcWorkspace: Activate(false) restores Default");
    }

    static void TestPortNro()
    {
        // Build minimal NRO0 with movz x0, #0x1234; movk x0, #0x00AB, lsl #16 -> 0xAB1234 => 0xCD5678
        byte[] nro = new byte[0x100];
        Encoding.ASCII.GetBytes("NRO0").CopyTo(nro, 0x10);
        BinaryPrimitives.WriteUInt32LittleEndian(nro.AsSpan(0x20), 0x80);
        BinaryPrimitives.WriteUInt32LittleEndian(nro.AsSpan(0x24), 0x10);
        uint movz = 0x52800000u | (0x1234u << 5) | 0u;
        uint movk = 0x72800000u | (1u << 21) | (0x00ABu << 5) | 0u;
        BinaryPrimitives.WriteUInt32LittleEndian(nro.AsSpan(0x80), movz);
        BinaryPrimitives.WriteUInt32LittleEndian(nro.AsSpan(0x84), movk);
        var (ported, count, missing) = StdPlugins.PortNro(nro, new Dictionary<ulong, ulong> { [0xAB1234ul] = 0xCD5678ul });
        Check(count == 1 && missing.Count == 0, "StdPlugins.PortNro: rewrites movz+movk chain");
        uint newZ = BinaryPrimitives.ReadUInt32LittleEndian(ported.AsSpan(0x80));
        uint newK = BinaryPrimitives.ReadUInt32LittleEndian(ported.AsSpan(0x84));
        Check(((newZ >> 5) & 0xFFFF) == 0x5678 && ((newK >> 5) & 0xFFFF) == 0x00CD, "StdPlugins.PortNro: new halves match target");
    }

    static void TestHdrManagerEndToEnd(string root)
    {
        string tree = Path.Combine(root, "native-hdr-e2e");
        Directory.CreateDirectory(Path.Combine(tree, "tools"));
        Directory.CreateDirectory(Path.Combine(tree, "skyline", "plugins"));
        Directory.CreateDirectory(Path.Combine(tree, "dump", "skyline", "sd", "ultimate", "arcropolis", "resources"));
        Directory.CreateDirectory(Path.Combine(tree, "dump", "modules"));

        // Pre-populate standard plugins so EnsureAsync doesn't touch the network
        File.WriteAllBytes(Path.Combine(tree, "skyline", "plugins", "libarcropolis.nro"), Encoding.ASCII.GetBytes("NRO0 arcropolis v4.1.1"));
        File.WriteAllBytes(Path.Combine(tree, "skyline", "plugins", "libnro_hook.nro"), Encoding.ASCII.GetBytes("NRO0 nro_hook v0.4.0"));
        File.WriteAllBytes(Path.Combine(tree, "skyline", "plugins", "libsmashline_plugin.nro"), Encoding.ASCII.GetBytes("NRO0 smashline v2.0.0 smashline_replace_fighter_vtable"));
        File.WriteAllText(Path.Combine(tree, "dump", "skyline", "sd", "ultimate", "arcropolis", "resources", "ok.txt"), "ok");

        // Plant legacy stale modules.txt + .module.bin to verify CleanLegacyPluginModules cleans them
        File.WriteAllText(Path.Combine(tree, "dump", "modules", "modules.txt"), "arcropolis\nhdr\n");
        File.WriteAllBytes(Path.Combine(tree, "dump", "modules", "arcropolis.module.bin"), new byte[] { 1, 2, 3 });
        File.WriteAllBytes(Path.Combine(tree, "dump", "modules", "arcropolis.reloc.bin"), new byte[] { 1, 2, 3 });
        File.WriteAllText(Path.Combine(tree, "dump", "modules", "romfs.cfg"), "keep\n0\n");

        // Build synthetic HDR switch-package.zip
        byte[] zipBytes;
        using (var ms = new MemoryStream())
        {
            using (var zip = new ZipArchive(ms, ZipArchiveMode.Create, leaveOpen: true))
            {
                void Add(string name, string content)
                {
                    var e = zip.CreateEntry(name);
                    using var w = new StreamWriter(e.Open(), new UTF8Encoding(false));
                    w.Write(content);
                }
                Add("ultimate/mods/hdr/ui/hdr_version.txt", "v0.50.12-beta\n");
                Add("ultimate/mods/hdr/ui/script/menu/main/main_menu_layer_online.lua",
                    "local x = 1\nself.button_table[button.ONLINE_MELEE_ROOM] = {\n        parts = \"set_parts_btn_00\",\n        sequence = SEQUENCE_ONLINE_MELEE_ROOM\n    }\nself.footer_table[button.ONLINE_MELEE_ROOM] = {\n        label = \"mnu_onl_mel_top_help_room\"\n    }\n");
                Add("ultimate/mods/hdr-assets/a.txt", "assets");
                Add("ultimate/mods/hdr-stages/s.txt", "stages");
                Add("ultimate/stage-alts/list.txt", "alts");
                Add("atmosphere/contents/01006A800016E000/romfs/skyline/plugins/libstage_alts.nro", "NRO0 stage_alts");
                Add("atmosphere/contents/01006A800016E000/romfs/skyline/plugins/libstage_config.nro", "NRO0 stage_config");
            }
            zipBytes = ms.ToArray();
        }
        string sha = Convert.ToHexString(SHA256.HashData(zipBytes)).ToLowerInvariant();
        File.WriteAllText(Path.Combine(tree, "tools", "hdr_pin.json"),
            $$"""{"version":"v0.50.12","package":{"name":"switch-package.zip","url":"https://example.test/hdr.zip","size":{{zipBytes.Length}},"sha256":"{{sha}}"},"deltas":[]}""");
        File.WriteAllText(Path.Combine(tree, "online_server.txt"), "auto\n");
        File.WriteAllText(Path.Combine(tree, "online_protocol.txt"), "3\n");

        using var http = new HttpClient(new FakeHandler(req => new HttpResponseMessage(HttpStatusCode.OK) { Content = new ByteArrayContent(zipBytes) }));
        int lastPct = 0;
        HdrManager.DownloadAsync(tree, p => lastPct = p, null, CancellationToken.None, http).GetAwaiter().GetResult();

        Check(lastPct == 100 && HdrManager.InstalledVersion(tree) == "v0.50.12", "HdrManager.DownloadAsync: installs HDR natively without Python");
        Check(File.Exists(Path.Combine(tree, "skyline", "plugins", "libstage_alts.nro")), "HdrManager: copies HDR stage plugins into skyline/plugins");
        Check(File.ReadAllText(Path.Combine(tree, "mods", "hdr", "ui", "script", "menu", "main", "main_menu_layer_online.lua")).Contains("SEQUENCE_ONLINE_MELEE_ANYONE"),
            "HdrManager: applies Quickplay menu patch");
        Check(!File.Exists(Path.Combine(tree, "dump", "modules", "modules.txt")) && File.Exists(Path.Combine(tree, "dump", "modules", "romfs.cfg")),
            "HdrManager: removes stale legacy modules.txt while keeping romfs.cfg");

        // Enter & leave HDR mode
        HdrManager.SetOnlyAsync(tree, true, null, CancellationToken.None, http).GetAwaiter().GetResult();
        Check(File.ReadAllText(Path.Combine(tree, "online_server.txt")).Contains("hdr2"), "HdrManager.SetOnly(true): sets HDR Quickplay queue code");
        Check(File.ReadAllText(Path.Combine(tree, "online_protocol.txt")).Trim() == "2", "HdrManager.SetOnly(true): sets netplay protocol to 2");
        var plugs = File.ReadAllLines(Path.Combine(tree, "dump", "skyline", "plugins.txt"));
        Check(plugs.Contains("arcropolis") && plugs.Contains("smashline") && plugs.Contains("stage_alts"), "HdrManager.SetOnly(true): writes HDR plugins.txt");
        var mods = File.ReadAllLines(Path.Combine(tree, "dump", "skyline", "mods.txt"));
        Check(mods.Contains("hdr") && mods.Contains("hdr-assets") && mods.Contains("hdr-stages"), "HdrManager.SetOnly(true): writes HDR mods.txt");

        HdrManager.SetOnlyAsync(tree, false, null, CancellationToken.None, http).GetAwaiter().GetResult();
        Check(File.ReadAllText(Path.Combine(tree, "online_server.txt")).Trim() == "auto", "HdrManager.SetOnly(false): restores online_server.txt");
        Check(File.ReadAllText(Path.Combine(tree, "online_protocol.txt")).Trim() == "3", "HdrManager.SetOnly(false): restores online_protocol.txt");
        Check(!File.ReadAllLines(Path.Combine(tree, "dump", "skyline", "plugins.txt")).Contains("stage_alts"), "HdrManager.SetOnly(false): drops HDR stage plugins in Play mode");

        // Uninstall HDR
        HdrManager.RemoveAsync(tree, null, CancellationToken.None).GetAwaiter().GetResult();
        Check(HdrManager.InstalledVersion(tree) == null && !Directory.Exists(Path.Combine(tree, "mods", "hdr")), "HdrManager.RemoveAsync: removes HDR cleanly");
        Check(!File.Exists(Path.Combine(tree, "skyline", "plugins", "libstage_alts.nro")), "HdrManager.RemoveAsync: removes HDR stage plugins");
    }

    static void TestFileCheckDragoonRawNro(string root)
    {
        string tree = Path.Combine(root, "native-hdr-filecheck");
        string exe = BuildCommit.Program(tree);
        Directory.CreateDirectory(Path.GetDirectoryName(exe)!);
        File.WriteAllText(exe, "binary");
        File.WriteAllText(Path.Combine(Path.GetDirectoryName(exe)!, "dragoon.txt"), "Dragoon\n");
        Directory.CreateDirectory(Path.Combine(tree, "skyline", "plugins"));
        File.WriteAllBytes(Path.Combine(tree, "skyline", "plugins", "libarcropolis.nro"), new byte[] { 1, 2, 3, 4 });
        File.WriteAllBytes(Path.Combine(tree, "skyline", "plugins", "libsmashline_plugin.nro"), new byte[] { 1, 2, 3, 4 });
        Directory.CreateDirectory(Path.Combine(tree, "dump", "skyline"));
        File.WriteAllText(Path.Combine(tree, "dump", "skyline", "plugins.txt"), "arcropolis\nsmashline\n");
        var probs = FileCheck.Check(tree);
        Check(!probs.Any(p => p.Area == "Plugins"), "FileCheck: accepts raw skyline/plugins/*.nro on Dragoon without .reloc.bin");
    }
}
