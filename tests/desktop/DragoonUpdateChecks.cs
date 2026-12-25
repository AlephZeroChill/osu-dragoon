using System.IO.Compression;
using OpenSmash;
using OpenSmash.Core;
using OpenSmash.Visuals;

static class DragoonUpdateChecks
{
    static void Check(bool condition, string message)
    {
        if (!condition) throw new Exception("DragoonUpdateChecks: " + message);
        Console.WriteLine("PASS " + message);
    }

    static void MakeZip(string zipPath, Dictionary<string, string> entries)
    {
        if (File.Exists(zipPath)) File.Delete(zipPath);
        using var z = ZipFile.Open(zipPath, ZipArchiveMode.Create);
        foreach (var (name, body) in entries)
        {
            var e = z.CreateEntry(name);
            using var w = new StreamWriter(e.Open());
            w.Write(body);
        }
    }

    public static void Run(string tempBase)
    {
        Check(ClassicSurface.ShortCommit("v0.6.4-dragoon.4") == "v0.6.4-dragoon.4",
            "ShortCommit keeps full Dragoon release tags");
        Check(ClassicSurface.ShortCommit("cd4548f69a7d5bb5e86bcf808a35e5be60558cab") == "cd4548f6",
            "ShortCommit shortens 40-char hex git commits to 8 chars");

        Check(MainWindow.SameReleaseCommit("cd4548f69a7d5bb5e86bcf808a35e5be60558cab", "cd4548f6"),
            "SameReleaseCommit matches hex commit prefixes");
        Check(!MainWindow.SameReleaseCommit("cd4548f69a7d5bb5e86bcf808a35e5be60558cab", "release-main"),
            "SameReleaseCommit rejects non-hex branch names");
        Check(!MainWindow.SameReleaseCommit("cd4548f69a7d5bb5e86bcf808a35e5be60558cab", "main"),
            "SameReleaseCommit rejects short branch names");

        string dir = Path.Combine(tempBase, "dragoon_update_check");
        string install = Path.Combine(dir, "install");
        Directory.CreateDirectory(Path.Combine(install, "runtime"));
        Directory.CreateDirectory(Path.Combine(install, "tools"));
        File.WriteAllText(Path.Combine(install, "tools", "os_mods.py"), "");
        Directory.CreateDirectory(Path.Combine(install, "save"));
        Directory.CreateDirectory(Path.Combine(install, "mods", "my_skin"));
        File.WriteAllText(Path.Combine(install, "save", "system_data.bin"), "user-save");
        File.WriteAllText(Path.Combine(install, "mods", "my_skin", "info.txt"), "user-mod");
        File.WriteAllText(Path.Combine(install, "online_server.txt"), "custom.lobby 1234\n");

        string zip1 = Path.Combine(dir, "v1.zip");
        MakeZip(zip1, new()
        {
            ["OSUDragoon/build/shipped.txt"] = "runtime 0x1\ntag v0.6.4-dragoon.4\n",
            ["OSUDragoon/build/old_only.dll"] = "old-dll",
            ["OSUDragoon/tools/app.py"] = "v1",
            ["OSUDragoon/online_server.txt"] = "default.lobby\n",
            ["OSUDragoon/save/system_data.bin"] = "must-not-overwrite",
        });
        MainWindow.ApplyDragoonZip(zip1, install);
        Check(File.ReadAllText(Path.Combine(install, "tools", "app.py")) == "v1", "ApplyDragoonZip extracts files stripping top prefix");
        Check(File.Exists(Path.Combine(install, "build", "old_only.dll")), "ApplyDragoonZip writes release files");
        Check(File.ReadAllText(Path.Combine(install, "save", "system_data.bin")) == "user-save", "ApplyDragoonZip preserves save/");
        Check(File.ReadAllText(Path.Combine(install, "online_server.txt")) == "custom.lobby 1234\n", "ApplyDragoonZip preserves existing config files");

        string zip2 = Path.Combine(dir, "v2.zip");
        MakeZip(zip2, new()
        {
            ["OSUDragoon/build/shipped.txt"] = "runtime 0x1\ntag v0.6.4-dragoon.5\n",
            ["OSUDragoon/tools/app.py"] = "v2",
        });
        MainWindow.ApplyDragoonZip(zip2, install);
        Check(File.ReadAllText(Path.Combine(install, "tools", "app.py")) == "v2", "ApplyDragoonZip updates modified files");
        Check(!File.Exists(Path.Combine(install, "build", "old_only.dll")), "ApplyDragoonZip deletes files removed in the newer release");
        Check(File.ReadAllText(Path.Combine(install, "save", "system_data.bin")) == "user-save", "ApplyDragoonZip keeps save/ across updates");
        Check(File.ReadAllText(Path.Combine(install, "mods", "my_skin", "info.txt")) == "user-mod", "ApplyDragoonZip keeps mods/ across updates");
        Check(File.ReadAllText(Path.Combine(install, "online_server.txt")) == "custom.lobby 1234\n", "ApplyDragoonZip keeps user configs even when omitted from newer zip");

        // CleanupOldUpdateFiles cleans top-level and recursive build/ & deps/ .old/.upd, never user dirs.
        Directory.CreateDirectory(Path.Combine(install, "build", "lib"));
        Directory.CreateDirectory(Path.Combine(install, "deps", "python", "DLLs"));
        File.WriteAllText(Path.Combine(install, "OpenSmash.Avalonia.exe.123.old"), "old");
        File.WriteAllText(Path.Combine(install, "build", "lib", "dxvk.dll.old"), "old");
        File.WriteAllText(Path.Combine(install, "deps", "python", "DLLs", "mod.pyd.upd"), "upd");
        File.WriteAllText(Path.Combine(install, "save", "backup.old"), "keep-user-file");
        var proj = new Project(install, Project.CurrentPlatform);
        MainWindow.CleanupOldUpdateFiles(proj);
        Check(!File.Exists(Path.Combine(install, "OpenSmash.Avalonia.exe.123.old")), "CleanupOldUpdateFiles removes root *.old");
        Check(!File.Exists(Path.Combine(install, "build", "lib", "dxvk.dll.old")), "CleanupOldUpdateFiles removes nested build/ *.old");
        Check(!File.Exists(Path.Combine(install, "deps", "python", "DLLs", "mod.pyd.upd")), "CleanupOldUpdateFiles removes nested deps/ *.upd");
        Check(File.Exists(Path.Combine(install, "save", "backup.old")), "CleanupOldUpdateFiles never deletes files in save/");
    }
}
