"""Steam / Steam Deck Linux launch hardening: DT_RPATH, LD_PRELOAD/LD_LIBRARY_PATH sanitization, and window init failure."""
import os
import pathlib
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parent.parent


def read(*parts):
    return (ROOT.joinpath(*parts)).read_text(encoding="utf-8")


class SteamLaunchHardening(unittest.TestCase):
    def test_rpath_uses_disable_new_dtags(self):
        build_linux = read("tools", "linux", "build_linux.py")
        self.assertIn('"-Wl,--disable-new-dtags", "-Wl,-rpath,$ORIGIN/lib"', build_linux)
        ready_made = read("tools", "linux", "ready_made.py")
        self.assertIn("-DCMAKE_SHARED_LINKER_FLAGS=-Wl,--disable-new-dtags", ready_made)

    def test_window_init_exits_when_not_headless(self):
        win = read("runtime", "linux", "window.c")
        self.assertIn("allow_headless(void)", win)
        self.assertIn("if (!allow_headless()) ExitProcess(3);", win)

    @unittest.skipUnless(sys.platform.startswith("linux"), "Linux only")
    def test_launcher_script_strips_steam_overlay_and_appimage_ld_path(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            # Copy opensmash-launcher.sh and put a fake OpenSmash-Launcher that prints its env and exits 0.
            script = root / "opensmash-launcher.sh"
            script.write_text(read("opensmash-launcher.sh"), encoding="utf-8")
            script.chmod(0o755)
            fake = root / "OpenSmash-Launcher"
            fake.write_text(
                "#!/usr/bin/env bash\n"
                "printf 'LD_PRELOAD=%s\\nOPENSMASH_STEAM_LD_PRELOAD=%s\\nLD_LIBRARY_PATH=%s\\nAPPIMAGE=%s\\n' "
                "\"${LD_PRELOAD-UNSET}\" \"${OPENSMASH_STEAM_LD_PRELOAD-UNSET}\" \"${LD_LIBRARY_PATH-UNSET}\" \"${APPIMAGE-UNSET}\" > \"$PWD/env.out\"\n"
                "exit 0\n",
                encoding="utf-8",
            )
            fake.chmod(0o755)

            env = {
                "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
                "HOME": tmp,
                "APPDIR": "/tmp/.mount_OSUxyz",
                "APPIMAGE": "/home/deck/OSUDragoon-x86_64.AppImage",
                "LD_PRELOAD": "/usr/lib/libfoo.so:/home/deck/.local/share/Steam/ubuntu12_32/gameoverlayrenderer.so:/home/deck/.local/share/Steam/ubuntu12_64/gameoverlayrenderer.so",
                "LD_LIBRARY_PATH": "/tmp/.mount_OSUxyz/usr/lib:/opt/keep/lib",
            }
            res = subprocess.run(["bash", str(script)], env=env, capture_output=True, text=True, check=True)
            self.assertEqual(res.returncode, 0)
            got = dict(line.split("=", 1) for line in (root / "env.out").read_text(encoding="utf-8").splitlines())
            self.assertEqual(got["LD_PRELOAD"], "/usr/lib/libfoo.so")
            self.assertEqual(got["OPENSMASH_STEAM_LD_PRELOAD"], env["LD_PRELOAD"])
            self.assertEqual(got["LD_LIBRARY_PATH"], "/opt/keep/lib")
            self.assertEqual(got["APPIMAGE"], env["APPIMAGE"])

    @unittest.skipUnless(sys.platform.startswith("linux"), "Linux only")
    def test_bundle_common_clean_steam_env(self):
        common = ROOT / "tools" / "linux" / "bundle" / "scripts" / "common.sh"
        cmd = (
            f'. "{common}" && clean_steam_env && '
            'printf "LD_LIBRARY_PATH=%s\\nLD_PRELOAD=%s\\nSDL_DYNAMIC_API=%s\\nAPPIMAGE=%s\\n" '
            '"${LD_LIBRARY_PATH-UNSET}" "${LD_PRELOAD-UNSET}" "${SDL_DYNAMIC_API-UNSET}" "${APPIMAGE-UNSET}"'
        )
        env = {
            "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
            "APPDIR": "/tmp/.mount_OSUxyz",
            "APPIMAGE": "/home/deck/OSUDragoon-x86_64.AppImage",
            "SDL_DYNAMIC_API": "/home/deck/.local/share/Steam/ubuntu12_32/steam-runtime/libSDL2-2.0.so.0",
            "LD_LIBRARY_PATH": "/home/deck/.local/share/Steam/ubuntu12_32/steam-runtime/lib:/tmp/.mount_OSUxyz/lib:/opt/user/lib",
            "OPENSMASH_STEAM_LD_PRELOAD": "/home/deck/.local/share/Steam/ubuntu12_64/gameoverlayrenderer.so",
        }
        res = subprocess.run(["bash", "-c", cmd], env=env, capture_output=True, text=True, check=True)
        got = dict(line.split("=", 1) for line in res.stdout.splitlines())
        self.assertEqual(got["LD_LIBRARY_PATH"], "/opt/user/lib")
        self.assertEqual(got["LD_PRELOAD"], env["OPENSMASH_STEAM_LD_PRELOAD"])
        self.assertEqual(got["SDL_DYNAMIC_API"], "UNSET")
        self.assertEqual(got["APPIMAGE"], "UNSET")


if __name__ == "__main__":
    unittest.main()
