"""No program for others has this PC's folders and user name in it: tools/this_pc.py finds them, also where they are
packed, and the builds for others leave them out."""
import glob
import gzip
import io
import os
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import unittest
import zipfile
import zlib
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import cc  # noqa: E402
import dragoon  # noqa: E402
import publish_avalonia  # noqa: E402
import this_pc  # noqa: E402

HERE = "/home/someone/src/game.c"


def packed(data):
    c = zlib.compressobj(9, zlib.DEFLATED, -15)
    return c.compress(data) + c.flush()


def debug_data(*names):
    """A .NET library with packed debug data, which has a path as its names, each after its length."""
    inside = b"BSJB\1\0\1\0" + b"".join(bytes([len(n)]) + n.encode() for n in names)
    return b"MZ library MPDB" + struct.pack("<I", len(inside)) + packed(inside) + b"the rest"


def bundle(files):
    """A .NET program in one file."""
    data = b"MZ starter" + b"\0" * 6
    mark = len(data)
    data += b"\0" * 8 + this_pc.BUNDLE
    listed = []
    for name, inside, pack in files:
        raw = packed(inside) if pack else inside
        listed.append((name, len(data), len(inside), len(raw) if pack else 0))
        data += raw
    at = len(data)
    data += struct.pack("<IIi", 6, 0, len(files)) + b"\4name" + b"\0" * 40
    for name, start, size, small in listed:
        data += struct.pack("<qqqB", start, size, small, 1) + bytes([len(name)]) + name.encode()
    return data[:mark] + struct.pack("<q", at) + data[mark + 8:]


def zipped(name, data):
    out = io.BytesIO()
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr(name, data)
    return out.getvalue()


class Finds(unittest.TestCase):
    def setUp(self):
        for patch in (mock.patch("getpass.getuser", return_value="someone"),
                      mock.patch("os.path.expanduser", return_value="/home/someone")):
            patch.start()
            self.addCleanup(patch.stop)

    def test_text(self):
        for data in (HERE.encode(), HERE.encode("utf-16le"), b"\1" + HERE.encode("utf-16le"), rb"Z:\home\someone\game.c",
                     b"/mnt/someone/x"):
            self.assertEqual(this_pc.places(b"abc" + data + b"\0", "a"), ["a"], data)

    def test_others(self):
        for data in (b"", b"/home/another/x", b"someone", b"cargo/registry/src", b"MPDB", b"MPDB1234 not packed",
                     this_pc.BUNDLE, b"\0" * 20 + this_pc.BUNDLE, debug_data("_", "OpenSmash.Core", "Program.cs")):
            self.assertEqual(this_pc.places(data, "a"), [], data)

    def test_packed(self):
        library = debug_data("home", "someone", "src", "Program.cs")
        self.assertNotIn(b"someone", library)
        self.assertEqual(this_pc.places(library, "a"), ["a"])
        clean = debug_data("_", "Program.cs")
        for pack in (False, True):
            program = bundle([("Clean.dll", clean, pack), ("Core.dll", library, pack), ("Text.dll", HERE.encode("utf-16le"), pack)])
            self.assertEqual(this_pc.places(program, "a"), ["a: Core.dll", "a: Text.dll"] if pack else ["a", "a: Core.dll", "a: Text.dll"])
            self.assertEqual(this_pc.places(bundle([("Clean.dll", clean, pack)]), "a"), [])
        self.assertEqual(this_pc.places(zipped("b.zip", zipped("c.dll", library)), "a"), ["a: b.zip: c.dll"])

    def test_archives(self):
        def tar(owner, group, inside):
            out = io.BytesIO()
            with tarfile.open(fileobj=out, mode="w") as t:
                m = tarfile.TarInfo("x/b.txt")
                m.uname, m.gname, m.size = owner, group, len(inside)
                t.addfile(m, io.BytesIO(inside))
            return out.getvalue()
        packs = [("", lambda x: x), (": unpacked", gzip.compress)]
        try:
            from compression import zstd
            packs.append((": unpacked", zstd.compress))
        except ImportError:   # (before Python 3.14)
            pass
        for where, pack in packs:
            for owner, group in (("someone", ""), ("", "someone")):
                self.assertEqual(this_pc.places(pack(tar(owner, group, b"")), "a"), [f"a{where}: x/b.txt: its owner"])
            self.assertIn(f"a{where}: x/b.txt: c", this_pc.places(pack(tar("", "", zipped("c", HERE.encode()))), "a"))
            self.assertEqual(this_pc.places(pack(tar("", "other", b"x")), "a"), [])
        self.assertEqual(this_pc.places(b"\x1f\x8b\x08 not packed", "a"), [])

    def test_mark_is_the_real_one(self):
        """In .NET's own starter, which an SDK has for each program it makes."""
        dotnet = shutil.which("dotnet")
        sdk = os.path.join(os.path.dirname(os.path.realpath(dotnet)), "sdk") if dotnet else ""
        starters = glob.glob(os.path.join(sdk, "*", "AppHostTemplate", "apphost*"))
        if not starters:
            self.skipTest("no .NET SDK")
        for path in starters:
            with open(path, "rb") as f:
                self.assertIn(this_pc.BUNDLE, f.read(), path)

    def test_unknown_bundle(self):
        program = bundle([]).replace(struct.pack("<IIi", 6, 0, 0), struct.pack("<IIi", 2, 0, 0))
        with self.assertRaises(ValueError):   # (not: nothing found)
            this_pc.places(program, "a")

    def test_command(self):
        with tempfile.TemporaryDirectory() as d:
            with open(os.path.join(d, "a"), "w") as f:
                f.write(HERE)
            for path, code in ((d, 1), (os.path.join(d, "a"), 1), (__file__, None)):
                with mock.patch("sys.argv", ["this_pc.py", path]), mock.patch("sys.stdout", io.StringIO()):
                    if code is not None:
                        with self.assertRaises(SystemExit) as e:
                            this_pc.main()
                        self.assertEqual(e.exception.code, code)


@unittest.skipIf(os.name == "nt", "a program built on Windows is for that PC")
class LeavesOut(unittest.TestCase):
    def test_c(self):
        clang = shutil.which(cc.CLANG)
        if not clang:
            self.skipTest("no clang-cl")
        source = ('#define WIDE(x) L##x\n#define TEXT(x) WIDE(x)\nconst char *a(void) { return __FILE__; }\n'
                  'const unsigned short *b(void) { return TEXT(__FILE__); }\n')
        with tempfile.TemporaryDirectory() as d:
            src, obj = os.path.join(d, "a.c"), os.path.join(d, "a.obj")
            with open(src, "w") as f:
                f.write(source)
            for root, there in ((ROOT, True), (d, False)):   # (the first: a file that isn't of this checkout)
                flags = [x.replace(ROOT + "=", root + "=") if "prefix-map" in x else x for x in cc.base_cflags("avx2")]
                subprocess.run([clang, "/c", *flags, src, "/Fo" + obj], check=True)
                with open(obj, "rb") as f:
                    data = f.read()
                for kind in ("utf-8", "utf-16le"):   # (with this option, "\\" for each "/")
                    self.assertEqual(d.replace("/", "\\").encode(kind) in data, there, (root, kind))
                    self.assertNotIn(d.encode(kind), data)

    def test_rust(self):
        for triple, others, hidden in ((dragoon.WINDOWS, "", True), (None, "", False), (None, "1", True)):
            with mock.patch.dict(os.environ, {"SSBU_LINUX_SYSROOT": others, "CARGO_HOME": "/home/someone/crates"}), \
                    mock.patch("subprocess.run", return_value=mock.Mock(returncode=0)) as run:
                os.environ.pop("RUSTFLAGS", None)
                dragoon.library("out", triple)
            flags = run.call_args.kwargs["env"].get("RUSTFLAGS", "")
            self.assertEqual("--remap-path-prefix=/home/someone/crates=cargo" in flags, hidden, (triple, others))
            self.assertEqual(f"--remap-path-prefix={dragoon.folder()}=dragoon" in flags, hidden, (triple, others))

    def test_program_is_not_kept(self):
        for inside, kept in ((os.path.expanduser("~") + "/x.c", False), ("./x.c", True)):
            with tempfile.TemporaryDirectory() as d, mock.patch.object(dragoon, "library", return_value="lib"):
                def link(_, exe, jit, inside=inside):
                    with open(exe, "wb") as f:
                        f.write(inside.encode("utf-16le"))
                    return True
                with mock.patch.object(dragoon.recomp, "link", link):
                    if kept:
                        self.assertTrue(dragoon.windows_program(d))
                    else:
                        with self.assertRaises(SystemExit):
                            dragoon.windows_program(d)
                self.assertEqual(os.path.exists(os.path.join(d, "ssbu.exe")), kept)

    @unittest.skipUnless(sys.platform.startswith("linux") and shutil.which("zstd"), "for Linux, with zstd")
    def test_source_archive(self):
        import getpass
        sys.path.insert(0, os.path.join(ROOT, "tools", "linux"))
        with mock.patch.dict(os.environ):   # (ready_made sets SSBU_LINUX_SYSROOT)
            try:
                import ready_made
            except SystemExit as e:
                self.skipTest(str(e))
        with tempfile.TemporaryDirectory() as d:
            os.mkdir(os.path.join(d, "opensmash"))
            with open(os.path.join(d, "opensmash", "a.txt"), "w") as f:
                f.write("source")
            out = os.path.join(d, "source.tar.zst")
            ready_made.archive_source(os.path.join(d, "opensmash"), out)
            with open(out, "rb") as f:
                inside = this_pc.unpacked(f.read())
            with tarfile.open(fileobj=io.BytesIO(inside)) as t:
                self.assertEqual({(m.uname, m.gname, m.uid) for m in t}, {("", "", 0)})
            self.assertNotIn(getpass.getuser().encode() + b"\0", inside)

    def test_launcher(self):
        self.assertEqual(publish_avalonia.path_map("/home/someone/os"), "/home/someone/os/=/_/")
        self.assertEqual(publish_avalonia.path_map("/a,b;c=d%"), "/a%2C%2Cb%3Bc==d%25/=/_/")


if __name__ == "__main__":
    unittest.main()
