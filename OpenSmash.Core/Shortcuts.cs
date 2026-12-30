// SPDX-License-Identifier: GPL-3.0-or-later
// The launcher where programs are looked for: on Windows' desktop, or in Linux' applications menu (from where Steam's
// "Add a Non-Steam Game" lists it). Made when the player asks for it.
using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Runtime.InteropServices.ComTypes;
using System.Text;
using System.Text.RegularExpressions;

namespace OpenSmash.Core
{
    public static class Shortcuts
    {
        public static bool Available => OperatingSystem.IsWindows() || OperatingSystem.IsLinux();
        public static string Label => OperatingSystem.IsLinux() ? "Add to menu" : "Add to desktop";
        public static string Help => OperatingSystem.IsLinux() ? "Adds OpenSmash to your applications menu." : "Adds a shortcut to your desktop.";

        /// <summary>makes it; what was done, for the player</summary>
        public static string Add(string root)
        {
            root = Path.GetFullPath(root);
            if (OperatingSystem.IsWindows())
            {
                string link = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory), "OpenSmash-Launcher.lnk");
                Link(link, Path.Combine(root, "OpenSmash.Avalonia.exe"), root);
                return "OpenSmash is on your desktop.";
            }
            string data = Environment.GetEnvironmentVariable("XDG_DATA_HOME") is { Length: > 0 } d ? d
                : Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), ".local", "share");
            string entry = Path.Combine(data, "applications", "opensmash-launcher.desktop");
            Directory.CreateDirectory(Path.GetDirectoryName(entry));
            File.WriteAllText(entry, Entry(root), new UTF8Encoding(false));
            return "OpenSmash Launcher is in your applications menu. Steam can add it from there.";
        }

        /// <summary>the applications menu's entry (tools/linux/install_linux.py launcher_desktop_entry writes the same)</summary>
        public static string Entry(string root) =>
            "[Desktop Entry]\nType=Application\nName=OpenSmash Launcher\nGenericName=Super Smash Bros. Ultimate\n" +
            "Comment=Set up, update, play and mod OpenSmash (Super Smash Bros. Ultimate from your own copy)\n" +
            $"Exec=bash {Quote(root + "/opensmash-launcher.sh")}\nPath={root}\nIcon={root}/docs/assets/opensmash.ico\n" +
            "Terminal=false\nCategories=Game;\n";

        /// <summary>one argument of an Exec line, in the quoting of the Desktop Entry specification</summary>
        static string Quote(string arg) =>
            !Regex.IsMatch(arg, @"[\s""'\\><~|&;$*?#()`]") ? arg : "\"" + Regex.Replace(arg, @"([""`$\\])", @"\$1") + "\"";

        // ---- Windows' .lnk files ----------------------------------------------------------------------------------
        static void Link(string path, string program, string folder)
        {
            var link = (IShellLinkW)new ShellLink();
            try
            {
                link.SetPath(program);
                link.SetWorkingDirectory(folder);
                link.SetIconLocation(program, 0);
                link.SetDescription("OpenSmash: play, settings and mods");
                ((IPersistFile)link).Save(path, true);
            }
            finally { if (OperatingSystem.IsWindows()) Marshal.FinalReleaseComObject(link); }
        }

        [ComImport, Guid("00021401-0000-0000-C000-000000000046")]
        class ShellLink { }

        [ComImport, InterfaceType(ComInterfaceType.InterfaceIsIUnknown), Guid("000214F9-0000-0000-C000-000000000046")]
        interface IShellLinkW   // (in the order of shobjidl_core.h; those not used here have no parameters)
        {
            void GetPath();
            void GetIDList();
            void SetIDList();
            void GetDescription();
            void SetDescription([MarshalAs(UnmanagedType.LPWStr)] string text);
            void GetWorkingDirectory();
            void SetWorkingDirectory([MarshalAs(UnmanagedType.LPWStr)] string folder);
            void GetArguments();
            void SetArguments([MarshalAs(UnmanagedType.LPWStr)] string arguments);
            void GetHotkey();
            void SetHotkey();
            void GetShowCmd();
            void SetShowCmd();
            void GetIconLocation();
            void SetIconLocation([MarshalAs(UnmanagedType.LPWStr)] string file, int index);
            void SetRelativePath();
            void Resolve();
            void SetPath([MarshalAs(UnmanagedType.LPWStr)] string file);
        }
    }
}
