"""The runtime with Dragoon in place of the recompiled game (docs/DRAGOON.md), with the made-up game of tests/dragoon:
a start without anything known, one with what the last start compiled, no compiling ahead, little memory for code, all
code thrown away again and again, the code patches' switch, a crash, and files that don't belong to the program.

Needs the program (tools/linux/build_linux.py --dragoon --out build-linux-dragoon; for Windows, tools/dragoon.py --windows,
which Linux runs in Wine) and the ARM64 libraries and Lua that docs/DRAGOON.md names; skipped without them.
SSBU_DRAGOON_TEST_ROUNDS=<n>: the starts that lose their code n times (default 3).

tests/dragoon/expected.txt is what the game prints, less its times. The recompiled runtime prints the same."""
import concurrent.futures
import functools
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import types
import unittest
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path[:0] = [os.path.join(ROOT, "tools"), os.path.join(ROOT, "tools", "dev")]
import cc  # noqa: E402
import dragoon  # noqa: E402
import dragoon_ran  # noqa: E402
import dragoon_weights  # noqa: E402

LINUX, WINDOWS = sys.platform.startswith("linux"), sys.platform == "win32"
OUT, WINDOWS_OUT = os.path.join(ROOT, "build-linux-dragoon"), os.path.join(ROOT, "build")
PROGRAM, WINDOWS_PROGRAM = os.path.join(OUT, "ssbu"), os.path.join(WINDOWS_OUT, "ssbu.exe")
WINE = None if WINDOWS else shutil.which("wine")
GAME = [os.path.join(ROOT, "deps", "aarch64", "usr", "lib64", "libunwind.a"), os.path.join(ROOT, "deps", "lua-5.3.6", "src")]
ROUNDS = int(os.environ.get("SSBU_DRAGOON_TEST_ROUNDS", "3"))


def missing(*files):
    absent = [os.path.relpath(p, ROOT) for p in files if not os.path.exists(p)]
    return f"needs {', '.join(absent)}" if absent else ""


def not_for_windows(*files):
    """Why a program for Windows can't be tested here, or ''."""
    return "needs Windows, or Wine" if not (WINDOWS or WINE) else missing(*files)


def within(known, more):
    """Whether a list of what ran (dragoon_ran.read) has all that another one has."""
    return all(more.get(name, {}).get(i, 0) & bits & dragoon_ran.RAN == bits & dragoon_ran.RAN
               for name, marks in known.items() for i, bits in marks.items())


@functools.lru_cache(None)
def made_up_game():
    """The folder with the made-up game."""
    folder = tempfile.mkdtemp(prefix="opensmash-dragoon-")
    unittest.addModuleCleanup(shutil.rmtree, folder, True)
    r = subprocess.run([sys.executable, "-B", os.path.join(ROOT, "tests", "dragoon", "made_up_game.py"), "--out", folder],
                       cwd=ROOT, capture_output=True, text=True)
    if r.returncode:
        raise AssertionError("the made-up game did not build:\n" + r.stdout[-3000:] + r.stderr[-3000:])
    return folder


def run(command, folder, **settings):
    """(exit status, all it said). Not through a pipe: Wine's services would keep that open for seconds."""
    env = {k: v for k, v in os.environ.items() if not k.startswith("SSBU_")}
    with tempfile.TemporaryFile() as f:
        status = subprocess.run(command, cwd=folder, env={**env, **settings}, stdout=f, stderr=subprocess.STDOUT, timeout=120).returncode
        f.seek(0)
        return status, f.read().decode("utf-8", "replace")


@functools.lru_cache(None)
def wine():
    """What Wine needs in the environment: a folder of its own, not the user's."""
    folder = tempfile.mkdtemp(prefix="opensmash-wine-")
    env = {"WINEPREFIX": folder, "WINEDEBUG": "-all", "WINEDLLOVERRIDES": "mscoree,mshtml=", "DISPLAY": "", "WAYLAND_DISPLAY": ""}
    unittest.addModuleCleanup(shutil.rmtree, folder, True)
    unittest.addModuleCleanup(subprocess.run, ["wineserver", "-k", "-w"], env={**os.environ, **env}, capture_output=True)
    run([WINE, "wineboot", "-i"], folder, **env)
    return env


class Starts:
    """The tests, for a program that `program` is. Its class says when they can run."""
    program = PROGRAM
    in_wine = False

    @classmethod
    def setUpClass(cls):
        cls.game = made_up_game()
        cls.folder = tempfile.mkdtemp(prefix="opensmash-dragoon-")
        cls.addClassCleanup(shutil.rmtree, cls.folder, True)
        with open(os.path.join(ROOT, "tests", "dragoon", "expected.txt"), encoding="utf-8") as f:
            cls.expected = f.read().splitlines()

    def modules(self, name):
        """A copy of the game's files for one test: the program writes into their folder."""
        there = os.path.join(self.folder, name)
        for part in ("modules", "exefs", "patches"):
            shutil.copytree(os.path.join(self.game, part), os.path.join(there, part))
        return os.path.join(there, "modules")

    def start(self, modules, **settings):
        """(exit status, all it said, the game's own lines less its times, the numbers of its report)"""
        settings = dict(SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy", SSBU_DRAGOON_STATUS="1", **settings, **(wine() if self.in_wine else {}))
        status, said = run([*([WINE] if self.in_wine else []), self.program, "modules"], os.path.dirname(modules), **settings)
        lines = [line[8:] for line in said.splitlines() if line.startswith("[guest] ")]
        report = re.search(r"^\[dragoon\] (\d+) regions .* (\d+) flushes, .* at most (\d+) deep", said, re.M)
        return status, said, [line for line in lines if not line.startswith("time ")], report and [int(x) for x in report.groups()]

    def same(self, result, expected=None):
        status, said, lines, report = result
        self.assertEqual(lines, expected or self.expected, said[-3000:])
        self.assertEqual(status, 0, said[-3000:])
        self.assertIn("guest process exited", said)
        self.assertLess(report[2], 20, "jumps past native functions leave their runs behind")

    def test_two_starts(self):
        modules = self.modules("two")
        self.same(self.start(modules))
        known = os.path.join(modules, dragoon.RAN)
        first = dragoon_ran.read(known)
        self.assertGreater(sum(bits & dragoon_ran.RAN != 0 for marks in first.values() for bits in marks.values()), 1000)
        self.same(self.start(modules))
        self.assertTrue(within(first, dragoon_ran.read(known)), "the next run knows less")
        # The list that comes with the program does as well.
        shipped = os.path.join(os.path.dirname(modules), "media", "dragoon.ran")
        os.mkdir(os.path.dirname(shipped))
        dragoon_ran.write(shipped, dragoon_ran.merge([known]))
        os.remove(known)
        self.same(self.start(modules))
        self.assertTrue(within(first, dragoon_ran.read(known)), "the shipped list was not read")
        os.remove(shipped)
        with open(known, "r+b") as f:   # (cut off, and with nonsense in it: a start must do without)
            f.truncate(os.path.getsize(known) // 2 + 3)
            f.seek(200)
            f.write(b"\xff" * 64)
        self.same(self.start(modules))

    def test_weights(self):
        """A run counts what it runs; weights made from that come with the program, or are named, and change nothing the game does."""
        modules = self.modules("weights")
        folder = os.path.dirname(modules)
        loaded = lambda said: int(re.search(r", weights for (\d+) places$", said, re.M)[1])
        result = self.start(modules, SSBU_DRAGOON_PROFILE="counts")
        self.same(result)
        self.assertEqual(loaded(result[1]), 0)
        total = {}
        dragoon_weights.add(total, os.path.join(folder, "counts"))
        made = dragoon_weights.make(total)
        n = sum(map(len, made.values()))
        self.assertGreater(n, 1000)
        self.assertGreater(sum(b > 15 for places in made.values() for b in places.values()), 100, "no branches")
        shipped = os.path.join(folder, "media", "dragoon.weights")
        os.mkdir(os.path.dirname(shipped))
        dragoon_weights.write(shipped, made)
        self.assertEqual(dragoon_weights.read(shipped), made)
        for settings, expected in (({}, n), ({"SSBU_DRAGOON_WEIGHTS": "0"}, 0), ({"SSBU_DRAGOON_WEIGHTS": "other"}, n)):
            with self.subTest(settings):
                if expected and settings:
                    os.replace(shipped, os.path.join(folder, "other"))
                result = self.start(modules, **settings)
                self.same(result)
                self.assertEqual(loaded(result[1]), expected)
        with open(os.path.join(folder, "other"), "r+b") as f:   # (cut off, and with nonsense in it: a start must do without)
            f.truncate(os.path.getsize(f.name) // 2 + 3)
            f.seek(200)
            f.write(b"\xff" * 64)
        self.same(self.start(modules, SSBU_DRAGOON_WEIGHTS="other"))

    def test_nothing_ahead(self):
        modules = self.modules("nothing")
        result = self.start(modules, SSBU_DRAGOON_AHEAD="0")
        self.same(result)
        self.assertFalse(os.path.exists(os.path.join(modules, dragoon.RAN)))

    def test_dynamic_nro(self):
        """An NRO absent from modules.txt is parsed, relocated and run directly from guest memory on nn::ro::LoadModule."""
        modules = self.modules("dynamic-nro")
        self.assertEqual(sorted(os.listdir(modules)), ["modules.txt", "test.module.bin", "test.reloc.bin"])
        shutil.rmtree(modules)
        os.mkdir(modules)
        self.same(self.start(modules))

    def test_code_thrown_away(self):
        modules = self.modules("thrown")
        every = lambda i: self.start(modules, SSBU_DRAGOON_AHEAD=str(i % 3), SSBU_DRAGOON_MB="4", SSBU_DRAGOON_FLUSH_MS=str(40 + 20 * (i % 3)))
        with concurrent.futures.ThreadPoolExecutor(3) as pool:
            results = list(pool.map(every, range(ROUNDS)))
        for result in results:
            self.same(result)
            self.assertGreater(result[3][1], 5, "too little was thrown away to show anything")

    def test_little_memory(self):
        modules = self.modules("little")   # (the second: less than three threads need)
        self.same(self.start(modules, SSBU_DRAGOON_AHEAD="0", SSBU_DRAGOON_MB="4"))
        self.same(self.start(modules, SSBU_DRAGOON_AHEAD="3", SSBU_DRAGOON_MB="1"))

    def test_code_patches(self):
        patched = ["patches: 2 259" if line.startswith("patches: ") else line for line in self.expected]
        self.assertNotEqual(patched, self.expected)
        self.same(self.start(self.modules("patches"), SSBU_CODE_PATCHES="1"), patched)

    def test_a_crash(self):
        """The game reads address 11: the report has to find who did it, on the game's own stack."""
        modules = self.modules("crash")
        name = os.path.join(os.path.dirname(modules), "exefs", "main")
        with open(name, "rb") as f:
            whole = f.read()
        code, size = struct.unpack_from("<I", whole, 0x10)[0], struct.unpack_from("<I", whole, 0x18)[0]
        image = whole[code:code + size]
        function = struct.pack("<4I", 0x7100201F, 0x1A9F27E1, 0x0B012000, 0xD65F03C0)   # patched_more, whose argument is 11
        self.assertEqual(image.count(function), 1)
        with open(name, "wb") as f:
            f.write(whole.replace(function, struct.pack("<I", 0xB9400000) + function[4:]))   # ldr w0, [x0]
        status, said, lines, _report = self.start(modules)
        self.assertNotEqual(status, 0)
        self.assertTrue(self.expected[0] == lines[0] and not any(line.startswith("patches: ") for line in lines), said[-3000:])
        self.assertRegex(said, r"\*\*\* host exception .* during nnMain: reading address (0x)?b\b")
        report = said[said.index("*** host exception"):]
        frames = [int(x, 16) for x in re.findall(r"^  main\+0x([0-9a-f]+)", report.split("guest backtrace (innermost first):", 1)[1], re.M)]
        self.assertGreater(len(frames), 1, report[:3000])
        # First the start of the code that was compiled together: the function, or the one that calls it.
        at = image.index(function)
        back = [i + 4 for i in range(0, at, 4) if image[i:i + 4] == struct.pack("<I", 0x94000000 | (at - i) >> 2)]
        self.assertEqual(len(back), 1)
        self.assertTrue(frames[0] == at and back[0] in frames or back[0] - 0x400 < frames[0] < back[0], (hex(at), hex(back[0]), report[:3000]))

    def test_files_of_another_program(self):
        modules = self.modules("other")
        name = os.path.join(modules, "test.module.bin")
        with open(name, "r+b") as f:   # (the number that stands for the runtime's native functions)
            f.seek(8)
            f.write(b"\0" * 8)
        status, said, lines, _report = self.start(modules)
        self.assertNotEqual(status, 0)
        self.assertEqual(lines, [])
        self.assertIn("tools/dragoon.py", said)

    def test_a_broken_program(self):
        """The game's own files cut off, not there, or not the game's: said so, and nothing runs."""
        for name, change in (("cut", lambda data: data[:len(data) // 2]), ("other", lambda data: b"MZ" + data[2:]), ("gone", None)):
            with self.subTest(name):
                modules = self.modules("broken-" + name)
                sdk = os.path.join(os.path.dirname(modules), "exefs", "sdk")
                with open(sdk, "rb") as f:
                    data = f.read()
                os.remove(sdk)
                if change:
                    with open(sdk, "wb") as f:
                        f.write(change(data))
                status, said, lines, _report = self.start(modules)
                self.assertNotEqual(status, 0)
                self.assertEqual(lines, [])
                self.assertIn("Set the game up again", said)


@unittest.skipIf(not LINUX or missing(PROGRAM, *GAME), missing(PROGRAM, *GAME) or "Linux only")
class MadeUpGame(Starts, unittest.TestCase):
    pass


@unittest.skipIf(not_for_windows(WINDOWS_PROGRAM, *GAME), not_for_windows(WINDOWS_PROGRAM, *GAME))
@unittest.skipUnless(os.path.exists(os.path.join(WINDOWS_OUT, dragoon.NOTE)), "build/ssbu.exe is not one with Dragoon")
class MadeUpGameOnWindows(Starts, unittest.TestCase):
    program = WINDOWS_PROGRAM
    in_wine = WINE is not None


class Weights(unittest.TestCase):
    def test_the_byte(self):
        """What dragoon_weights in Dragoon's dragoon.h says of it: how often in the low four bits, the taken share in the high ones."""
        for counts, byte in (((0, 0, 0), 0), ((1, 0, 0), 1), ((3, 0, 0), 1), ((4, 0, 0), 2), ((1 << 40, 0, 0), 15), ((9, 1, 0), 0xf1), ((0, 0, 1), 0x11),
                             ((0, 950, 50), 0xf5), ((0, 8, 8), 0x83)):
            self.assertEqual(dragoon_weights.weight(*counts), byte, counts)

    def test_the_shipped_ones(self):
        modules = dragoon_weights.read(os.path.join(ROOT, "media", "dragoon.weights"))
        self.assertGreater(max(map(len, modules.values())), 10000)
        self.assertTrue(all(re.fullmatch("[0-9A-F]{36,64}", name) for name in modules), sorted(modules))
        self.assertTrue(all(b & 15 for places in modules.values() for b in places.values()))


@unittest.skipIf(missing(*GAME), missing(*GAME))
class BackToTheRecompiledGame(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.mkdtemp(prefix="opensmash-dragoon-")
        self.addCleanup(shutil.rmtree, self.folder, True)

    def test_the_modules(self):
        tree = os.path.join(self.folder, "back")
        game, dump = made_up_game(), os.path.join(tree, "dump")
        for part in ("exefs", "nro", "modules"):
            shutil.copytree(os.path.join(game, part), os.path.join(dump, part))
        with open(os.path.join(dump, "nro", "bases.txt"), encoding="utf-8") as f:
            name, base = f.readline().split()[:2]

        def pointers(at):
            """How many of the NRO's words are addresses in the 16 MB from there on."""
            with open(os.path.join(dump, "modules", name + ".reloc.bin"), "rb") as f:
                words = memoryview(f.read()).cast("B")
            words = words[:len(words) & ~7].cast("Q")
            return sum(at <= w < at + dragoon.SLOT for w in words)
        base = int(base, 16)
        self.assertGreater(pointers(dragoon.NRO_BASE), 0)
        self.assertEqual(pointers(base), 0)
        dragoon.make_way(tree)
        self.assertEqual(pointers(dragoon.NRO_BASE), 0)
        self.assertGreater(pointers(base), 0)
        left = os.listdir(os.path.join(dump, "modules"))
        self.assertEqual([n for n in left if not n.endswith(".reloc.bin")], [])
        dragoon.make_way(tree)   # (nothing of Dragoon's is left: nothing to do)


def module_file(path):
    """A <name>.module.bin of tools/dragoon.py as the lines that tests/dragoon/tables.c prints, and as what is native where."""
    with open(path, "rb") as f:
        data = f.read()
    _magic, _runtime, base, size, text, init, *counts = struct.unpack_from("<8sQQQQQ10I", data)
    name, build_id, entries, exports, imports, relocs, natives, patches, strings, _zero = counts
    at = struct.calcsize("<8sQQQQQ10I")

    def rows(form, count):
        nonlocal at
        found = list(struct.iter_unpack(form, data[at:at + struct.calcsize(form) * count]))
        at += struct.calcsize(form) * count
        return found
    parts = [rows(form, count) for form, count in (("<I", entries), ("<QII", exports), ("<II", imports), ("<QqII", relocs),
                                                   ("<IIII", natives), ("<6I", patches))]
    pool = data[at:at + strings]
    string = lambda i: pool[i:pool.index(b"\0", i)].decode()
    lines = [f"module {string(name)} {base:x} {size:x} {text:x} {init:x} {string(build_id)}"]
    lines += [f"entry {a:x}" for a, in parts[0]] + [f"export {a:x} {string(n)}" for a, n, _zero in parts[1]]
    lines += [f"import {weak} {string(n)}" for n, weak in parts[2]] + [f"reloc {off:x} {addend} {i}" for off, addend, i, _zero in parts[3]]
    lines += [f"patch {off:x} {switched}" + "".join(f" {w:x}" for w in words[:n]) for off, switched, n, *words in parts[5]]
    there = {}
    for off, function, how, _zero in parts[4]:
        function = re.sub(r"^hle_wrap_(_ZN2nn2os13GetSystemTickEv|nnosGetSystemTick)$", "tick", string(function))
        there[base + off] = [*there.get(base + off, []), function] if how == dragoon.BY_NAME else [function]
    return lines, there


@unittest.skipIf(not LINUX or not shutil.which("clang") or missing(*GAME), missing(*GAME) or "needs Linux and clang")
class Tables(unittest.TestCase):
    """The runtime reads the game's program itself (runtime/dragoon_modules.c): it must find what tools/recomp.py finds."""
    def test_against_the_tools(self):
        import game_dll
        import nso
        game = made_up_game()
        runtime = os.path.join(ROOT, "runtime")
        names, addresses, exported = game_dll.runtime_functions(runtime)
        # every native function there is, each doing nothing
        text = ['#include "dragoon_run.h"\n#include "game_dll.h"\n#include "host.h"\n']
        text += [f"void hle_{n}(Cpu *c) {{ (void)c; }}\n" for n in names]
        text += [f"void hle_wrap_{a:x}(Cpu *c) {{ (void)c; }}\n" for a in addresses]
        text += [f"void hle_wrap_{n}(Cpu *c, GuestFn *o) {{ (void)c; (void)o; }}\n" for n in exported]
        text += ["const HleEntry hle_table[] = {\n", *(f'{{"{n}", hle_{n}}},\n' for n in names), "{0, 0}};\n",
                 f"const u32 hle_count = {len(names)};\nvoid rt_unwind_jumpto(Cpu *c) {{ (void)c; }}\n"]
        with tempfile.TemporaryDirectory(prefix="opensmash-dragoon-") as folder:
            for name, what in (("natives.c", "".join(text)), ("funcs.c", game_dll.funcs_text(runtime)), ("generated.c", dragoon.runtime_text(runtime))):
                with open(os.path.join(folder, name), "w", encoding="utf-8") as f:
                    f.write(what)
            # (for a runtime.h that shows Direct3D's types: only their names count here)
            headers = [os.path.join(ROOT, "deps", "linux-toolchain", "dxvk-headers", "include", "native", "windows")]
            program = os.path.join(folder, "tables")
            r = subprocess.run(["clang", "-O1", "-w", "-mavx2", "-DSSBU_DRAGOON", "-I", "runtime", "-I", "runtime/linux/include",
                                *(x for h in headers for x in ("-I", h)), "tests/dragoon/tables.c", "runtime/dragoon_modules.c",
                                *(os.path.join(folder, n) for n in ("natives.c", "funcs.c", "generated.c")),
                                "-Wl,--unresolved-symbols=ignore-all", "-o", program], cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-3000:])
            r = subprocess.run([program, os.path.join(game, "exefs"), folder], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout[-1000:] + r.stderr[-1000:])
            said = {}
            for line in r.stdout.splitlines():
                if line.startswith("module "):
                    said[line.split()[1]] = now = []
                now.append(line)
            for module in dragoon.BOOT:
                with self.subTest(module):
                    lines, natives = module_file(os.path.join(game, "tables", module + ".module.bin"))
                    self.assertEqual([x for x in said[module] if not x.startswith("native ")], lines)
                    self.assertGreater(len(lines), 10)
                    found = {int(x.split()[1], 16): x.split()[2:] for x in said[module] if x.startswith("native ")}
                    self.assertEqual(found, natives)
                    with open(os.path.join(folder, module + ".image"), "rb") as f:
                        self.assertTrue(f.read() == bytes(nso.Module(os.path.join(game, "exefs", module)).image))


LIBRARY = os.path.join(OUT, "dragoon", "release", "libdragoon_capi.a")
WINDOWS_LIBRARY = os.path.join(WINDOWS_OUT, "dragoon", dragoon.WINDOWS, "release", "dragoon_capi.lib")


class Runs:
    """tests/dragoon/runner.cpp: native functions that go on with the game's own code, and those that compiled code calls."""
    @classmethod
    def setUpClass(cls):
        cls.folder = tempfile.mkdtemp(prefix="opensmash-dragoon-")
        cls.addClassCleanup(shutil.rmtree, cls.folder, True)
        for command in cls.commands():
            r = subprocess.run(command, cwd=ROOT, capture_output=True, text=True)
            if r.returncode:
                raise AssertionError("runner.cpp did not build:\n" + r.stdout[-3000:] + r.stderr[-3000:])

    def run_it(self, *arguments):
        """(exit status, all it said)"""
        return run([*self.program(), self.folder, *arguments], self.folder, SSBU_DRAGOON_AHEAD="0", **(wine() if self.in_wine else {}))

    def test_native_functions(self):
        status, said = self.run_it()
        self.assertEqual((status, said.splitlines()), (0, ["0 failed"]))

    def test_marks(self):
        status, said = self.run_it("marked")
        self.assertEqual((status, said.splitlines()), (0, ["0 failed"]))

    def test_a_leaf_that_runs_the_guest_is_refused(self):
        status, said = self.run_it("refused")
        self.assertEqual(status, 7, said)
        self.assertIn("the native function at 0x7100000100 is a leaf (dragoon_leaf), but it runs the guest's code at 0x7100000100", said)


@unittest.skipUnless(LINUX and shutil.which("clang++") and os.path.exists(LIBRARY), "needs Linux, clang and the program")
class Runner(Runs, unittest.TestCase):
    in_wine = False

    @classmethod
    def commands(cls):
        flags = ["-O1", "-w", "-D_GNU_SOURCE", "-DSSBU_DRAGOON", "-I", "runtime", "-I", "runtime/linux/include", "-I", "runtime/macos/include",
                 "-I", dragoon.include()]
        shim = os.path.join(cls.folder, "win32.o")
        return [["clang", *flags, "-c", "runtime/linux/win32.c", "-o", shim],
                ["clang++", "-std=c++20", *flags, "tests/dragoon/runner.cpp", shim, LIBRARY, "-lpthread", "-lm", "-ldl",
                 "-o", os.path.join(cls.folder, "runner")]]

    def program(self):
        return [os.path.join(self.folder, "runner")]


@unittest.skipIf(not_for_windows(WINDOWS_LIBRARY), not_for_windows(WINDOWS_LIBRARY))
class RunnerOnWindows(Runs, unittest.TestCase):
    in_wine = WINE is not None

    @classmethod
    def commands(cls):
        there = os.path.join(cls.folder, "runner")
        libs = [WINDOWS_LIBRARY, *cc.SYSTEM_LIBS, *dragoon.SYSTEM_LIBS]
        return [[cc.CLANG, *cc.BASE_CFLAGS, "/MT", "/O1", "/std:c++20", "/EHsc", "-DSSBU_DRAGOON", "/I", "runtime", "/I", dragoon.include(),
                 "tests/dragoon/runner.cpp", "/Fo" + there + ".obj", "/Fe" + there + ".exe", *cc.LINK_FLAGS, "/link", *cc.LINK_OPTIONS, *libs]]

    def program(self):
        return [*([WINE] if self.in_wine else []), os.path.join(self.folder, "runner.exe")]


class GuestWrites(unittest.TestCase):
    """Rollback misses a write to guest memory that sets no mark (runtime/rt_marks.h)."""
    def none(self, *arguments):
        r = subprocess.run([sys.executable, "-B", os.path.join(ROOT, "tests", "dragoon", "guest_writes.py"), *arguments], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout[-3000:] + r.stderr[-3000:])

    @unittest.skipUnless(LINUX, "needs Linux")
    @unittest.skipIf(missing(PROGRAM), missing(PROGRAM))
    def test_the_runtime(self):
        self.none()

    @unittest.skipIf(missing(WINDOWS_PROGRAM), missing(WINDOWS_PROGRAM))
    def test_the_runtime_for_windows(self):
        self.none("--windows")


class RollbackWrappers(unittest.TestCase):
    """Without rollback most of runtime/hle_rb_wraps.c does nothing, so runtime/dragoon_modules.c leaves those out."""
    def setUp(self):
        with open(os.path.join(ROOT, "runtime", "hle_rb_wraps.c"), encoding="utf-8") as f:
            self.wraps = f.read()

    def test_the_list(self):
        with open(os.path.join(ROOT, "runtime", "dragoon_modules.c"), encoding="utf-8") as f:
            text = f.read()
        left_out = re.findall(r"0x(\w+)", re.search(r"static int only_for_rollback.*?\};", text, re.S).group())
        there = re.findall(r"^HLE_WRAP\((\w+)\)", self.wraps, re.M)
        # (a new one: does it do anything without rollback? If not, it belongs into only_for_rollback. The collector's step does)
        self.assertEqual(sorted(left_out + ["71038fec40"]), sorted(there))

    @unittest.skipUnless(shutil.which("clang"), "needs clang")
    def test_the_collectors_share(self):
        """The main loop's limit for the Lua collector: 1 ms at 60 frames a second, and less when frames are shorter."""
        function = re.search(r"^HLE_WRAP\(71038fec40\) \{.*?^\}", self.wraps, re.M | re.S).group()
        with tempfile.TemporaryDirectory(prefix="opensmash-dragoon-") as folder:
            source, program = os.path.join(folder, "share.c"), os.path.join(folder, "share")
            with open(source, "w", encoding="utf-8") as f:
                f.write("""#include <stdio.h>
typedef unsigned long long u64;
typedef struct Cpu { u64 x[31]; } Cpu;
typedef void GuestFn(Cpu *);
int rb_on;
static int steps, for_rollback;
static void f_71038fec40_orig(Cpu *c) { steps++; }
static void rb_gc_step(Cpu *c, GuestFn *orig) { for_rollback++; }
#define HLE_WRAP(addr) static void step(Cpu *c)
#define WRAPPED_LAST(c, addr) f_##addr##_orig(c)
""" + function + """
int main(void) {
    Cpu c = {0};
    u64 now = 5000000000ull, frames[] = {0, 16666667, 16666667, 2500000, 2500000, 50000000, 16666667};
    for (int i = 0; i < 7; i++) {
        now += frames[i];
        c.x[30] = 0x71037480c0ull;
        c.x[23] = -now;
        c.x[20] = 1000000;   /* the loop keeps it for all steps of a frame */
        for (int k = 0; k < 3; k++) step(&c);
        if (i) printf("%llu ", c.x[20]);
    }
    c.x[30] = 0x7103000000ull;   /* another caller: its register is its own */
    c.x[20] = 77777777;
    step(&c);
    printf("%llu %d %d ", c.x[20], steps, for_rollback);
    rb_on = 1;
    step(&c);
    printf("%d %d\\n", steps, for_rollback);
}
""")
            subprocess.run(["clang", "-w", source, "-o", program], check=True)
            r = subprocess.run([program], capture_output=True, text=True)
        self.assertEqual(r.stdout, "1000000 1000000 156250 156250 1000000 1000000 77777777 22 0 22 1\n")


@unittest.skipUnless(LINUX and shutil.which("clang"), "needs Linux and clang")
class WindowClosed(unittest.TestCase):
    """Closing the window ends the program with ExitProcess, which runs no exit handlers. The made-up game has no window, so
    this takes the function from runtime/linux/win32.c: only a good end may write the list for the next start."""
    def test_the_list_is_written(self):
        with open(os.path.join(ROOT, "runtime", "linux", "win32.c"), encoding="utf-8") as f:
            function = re.search(r"^void ExitProcess\(UINT code\) \{.*?^\}", f.read(), re.M | re.S).group()
        with tempfile.TemporaryDirectory(prefix="opensmash-dragoon-") as folder:
            source, program = os.path.join(folder, "end.c"), os.path.join(folder, "end")
            with open(source, "w", encoding="utf-8") as f:
                f.write("#include <stdio.h>\n#include <stdlib.h>\n#include <unistd.h>\ntypedef unsigned UINT;\n"
                        'void dragoon_end(void) { printf("written\\n"); }\n' + function +
                        "\nint main(int n, char **code) { ExitProcess((UINT)atoi(code[1])); }\n")
            subprocess.run(["clang", "-DSSBU_DRAGOON", source, "-o", program], check=True)
            for code, said in (0, "written\n"), (5, ""):
                r = subprocess.run([program, str(code)], capture_output=True, text=True)
                self.assertEqual((r.returncode, r.stdout), (code, said))


class Tools(unittest.TestCase):
    """tools/dragoon.py's answers about a tree, which the build and the mod tools go by."""
    def setUp(self):
        self.tree = tempfile.mkdtemp(prefix="opensmash-dragoon-")
        self.addCleanup(shutil.rmtree, self.tree, True)
        for d in ("build-linux", "dump/modules", "dump/nro"):
            os.makedirs(os.path.join(self.tree, d))

    def put(self, rel, text="", when=1000):
        path = os.path.join(self.tree, rel)
        with open(path, "w") as f:
            f.write(text)
        os.utime(path, (when, when))

    def test_a_module_is_ready(self):
        self.put("dump/nro/a.nro")
        self.assertFalse(dragoon.ready(self.tree, "a"))
        self.put("dump/modules/modules.txt", "main\nsubsdk0\nsdk\na\n")
        self.assertFalse(dragoon.ready(self.tree, "a"))
        self.put("dump/modules/a.module.bin", when=2000)
        self.assertTrue(dragoon.ready(self.tree, "a"))
        self.assertFalse(dragoon.ready(self.tree, "b"))
        self.put("dump/nro/a.nro", when=3000)   # (another version of the plugin)
        self.assertFalse(dragoon.ready(self.tree, "a"))

    def test_the_programs(self):
        """Which command makes a tree's program, and where it notes that it is one with Dragoon."""
        for system, tool, out in ("linux", "build_linux.py", "build-linux"), ("win32", "dragoon.py", "build"):
            with self.subTest(system), mock.patch.object(sys, "platform", system):
                modules, program = dragoon.commands(self.tree, 4)
                self.assertEqual([os.path.basename(modules[1]), os.path.basename(program[1])], ["dragoon.py", tool])
                self.assertEqual(program[program.index("--out") + 1], os.path.join(self.tree, out))
                self.assertFalse(dragoon.built_with_it(self.tree))
                os.makedirs(os.path.join(self.tree, out), exist_ok=True)
                self.put(f"{out}/{dragoon.NOTE}")
                self.assertTrue(dragoon.built_with_it(self.tree))
        with mock.patch.object(sys, "platform", "darwin"):
            self.assertFalse(dragoon.built_with_it(self.tree))

    def test_what_the_build_makes(self):
        """tools/build_game.py: as asked, else as last time; the recompiled game on macOS."""
        import build_game
        for macos, last, asked, expected in ((False, False, None, False), (False, True, None, True), (False, False, True, True),
                                             (False, True, False, False), (True, True, True, False)):
            with self.subTest(macos=macos, last=last, asked=asked), mock.patch.object(build_game, "MACOS", macos), \
                    mock.patch.object(dragoon, "built_with_it", lambda tree, last=last: last):
                self.assertEqual(build_game.with_dragoon(types.SimpleNamespace(dragoon=asked)), expected)

    @unittest.skipUnless(LINUX, "Linux only")
    def test_plugins_go_by_the_kind_of_program(self):
        import skyline
        self.assertFalse(dragoon.built_with_it(self.tree))
        self.assertIn("recomp.py", skyline.link_commands(self.tree, 4)[0][1])
        self.put(f"build-linux/{dragoon.NOTE}")
        self.assertTrue(dragoon.built_with_it(self.tree))
        first, second = skyline.link_commands(self.tree, 4)
        self.assertTrue(first[1].endswith("dragoon.py"))
        self.assertIn("--dragoon", second)
        self.assertEqual(skyline.stale_hooks(self.tree), [])
        self.assertFalse(skyline.built_in(self.tree, "a"))
        self.put("dump/nro/a.nro")
        self.put("dump/modules/modules.txt", "a\n")
        self.put("dump/modules/a.module.bin", when=2000)
        self.assertTrue(skyline.built_in(self.tree, "a"))

    @unittest.skipUnless(LINUX, "Linux only")
    def test_needs_build_checks_this_platforms_program_and_skips_patches_for_dragoon(self):
        import skyline
        import std_plugins
        for d in ("build", "runtime", "tools", "dump/skyline"):
            os.makedirs(os.path.join(self.tree, d), exist_ok=True)
        self.put("build-linux/ssbu", when=2000)
        self.put(f"build-linux/{dragoon.NOTE}", "Dragoon test\n", when=2000)
        self.put("build/ssbu.exe", "MZ old windows binary", when=500)
        self.put("runtime/host.c", "int host;\n", when=1000)
        self.put("tools/source_version.txt", "a" * 40 + " 2026-12-23\n", when=1000)
        self.put("dump/skyline/patches.txt", "main 0x10 0x1 0x2\n", when=3000)
        with mock.patch.object(std_plugins, "PLUGINS", {}), mock.patch.object(skyline, "plugin_refresh_reason", lambda t: None):
            self.assertIsNone(skyline.game_link_reason(self.tree))
            self.assertIsNone(skyline.needs_build(self.tree))
            os.remove(os.path.join(self.tree, "build-linux", dragoon.NOTE))
            self.assertIn("patches.txt", skyline.game_link_reason(self.tree))
            self.assertIn("patches.txt", skyline.needs_build(self.tree))

    @unittest.skipUnless(LINUX, "Linux only")
    def test_a_finished_program_is_never_built(self):
        """One that came in a package: its files' dates and commit say nothing, only its modules may have to be made."""
        import build_commit
        import shader_aot
        import skyline
        import std_plugins
        os.makedirs(os.path.join(self.tree, "runtime"))
        self.put("build-linux/ssbu", when=2000)
        self.put(f"build-linux/{dragoon.NOTE}", when=2000)
        self.put("runtime/host.c", when=3000)   # (unpacked after the program)
        with mock.patch.object(std_plugins, "PLUGINS", {}), mock.patch.object(skyline, "plugin_refresh_reason", lambda t: None), \
                mock.patch.object(build_commit, "reason", lambda *_a, **_k: "another commit"), \
                mock.patch.object(dragoon, "runtime_id", lambda runtime: 0x1234):
            self.assertFalse(dragoon.shipped(self.tree))
            self.assertIn("host.c", skyline.game_link_reason(self.tree))
            self.assertEqual(skyline.needs_build(self.tree), "another commit")
            dragoon.write_shipped(os.path.join(self.tree, "build-linux"), "runtime",
                                  commit="a" * 40, tag="v0.1.0", repo="AlephZeroChill/osu-dragoon")
            self.assertTrue(dragoon.shipped(self.tree))
            self.assertEqual([c[1] for c in dragoon.commands(self.tree, 4)], [os.path.join(dragoon.TOOLS, "dragoon.py")])
            # its plugins: none, one that isn't there, one for the program before it, its own
            for runtime, wrong in (None, False), (0, True), (0x1233, True), (0x1234, False):
                if runtime is not None:
                    self.put("dump/modules/modules.txt", "main\nhdr\n")
                if runtime:
                    with open(os.path.join(self.tree, "dump", "modules", "hdr.module.bin"), "wb") as f:
                        f.write(struct.pack("<8sQ", dragoon.MAGIC, runtime) + b"more")
                for reason in skyline.game_link_reason, skyline.needs_build:
                    with self.subTest(runtime=runtime, asked=reason.__name__):
                        self.assertEqual(reason(self.tree), "the game's code has to be read again for this version" if wrong else None)
            # a newer program with the plugins of before starts no test, one with another plugin does
            for refresh, reason, tests in ((None, skyline.NEW_VERSION, 0), ("hdr", skyline.NEW_VERSION, 1), (None, None, 1)):
                reasons = iter([reason, reason, None])
                with self.subTest(refresh=refresh, reason=reason), mock.patch.object(skyline, "sync"), \
                        mock.patch.object(skyline, "cache_mod_plugins"), mock.patch.object(skyline, "stale_hooks", lambda t: []), \
                        mock.patch.object(skyline, "plugin_refresh_reason", lambda t, r=refresh: r), \
                        mock.patch.object(skyline, "game_link_reason", lambda t: next(reasons, None)), \
                        mock.patch.object(skyline, "run_logged", return_value=0) as ran, \
                        mock.patch.object(skyline, "probe_and_apply") as probe:
                    self.assertEqual(skyline.build(self.tree, 1, log=lambda text: None), 0)
                    self.assertEqual((ran.call_count, probe.call_count), (1 if reason else 0, tests))
            # and the tool that prepares the shaders came with it
            tool = os.path.join(self.tree, "build-linux", "shaderaot")
            self.put("build-linux/shaderaot", when=1)
            with mock.patch.object(shader_aot, "ROOT", self.tree), mock.patch.object(shader_aot, "build_tool_linux") as built:
                shader_aot.build_tool(tool)
                built.assert_not_called()
        dragoon.write_note(os.path.join(self.tree, "build-linux", dragoon.NOTE))   # (a program built here in its place)
        self.assertFalse(dragoon.shipped(self.tree))

    @unittest.skipUnless(LINUX, "Linux only")
    def test_shipped_needs_no_standard_plugins_until_mods_are_used(self):
        import json
        import skyline
        os.makedirs(os.path.join(self.tree, "runtime"))
        self.put("build-linux/ssbu", when=2000)
        self.put(f"build-linux/{dragoon.NOTE}", when=2000)
        with mock.patch.object(dragoon, "runtime_id", lambda runtime: 0x1234):
            dragoon.write_shipped(os.path.join(self.tree, "build-linux"), "runtime")
            self.assertFalse(skyline.need_standard_plugins(self.tree))
            self.assertIsNone(skyline.game_link_reason(self.tree))
            self.assertIsNone(skyline.needs_build(self.tree))
            # turning on a mod makes standard plugins required (and Play Vanilla still skips them)
            os.makedirs(os.path.join(self.tree, "mods", "cool_skin"), exist_ok=True)
            with open(os.path.join(self.tree, "mods", "mods.json"), "w", encoding="utf-8") as f:
                json.dump({"order": ["cool_skin"], "mods": {"cool_skin": {"enabled": True}}}, f)
            self.assertTrue(skyline.need_standard_plugins(self.tree, mods=True))
            self.assertFalse(skyline.need_standard_plugins(self.tree, mods=False))
            self.assertIn("isn't fetched", skyline.game_link_reason(self.tree, mods=True))
            self.assertIsNone(skyline.game_link_reason(self.tree, mods=False))

    def test_windows_dragoon_plugins_use_dragoon_not_dlls(self):
        import skyline
        import std_plugins
        for d in ("build", "dump/skyline", "mods/hdr"):
            os.makedirs(os.path.join(self.tree, d), exist_ok=True)
        self.put("build/ssbu.exe", when=2000)
        self.put(f"build/{dragoon.NOTE}", "Dragoon test\n", when=2000)
        with mock.patch.object(sys, "platform", "win32"), mock.patch.object(os, "name", "nt"), \
                mock.patch.object(dragoon, "runtime_id", lambda runtime: 0x1234), \
                mock.patch.object(std_plugins, "PLUGINS", {}):
            dragoon.write_shipped(os.path.join(self.tree, "build"), "runtime")
            # Shipped Windows Dragoon runs dragoon.py only (never recomp.py or DLL compiler)
            cmds = skyline.link_commands(self.tree, 4)
            self.assertEqual([os.path.basename(c[1]) for c in cmds], ["dragoon.py"])
            self.assertEqual(skyline.cache_mod_plugins(self.tree, 4), [])
            # Dragoon loads raw .nro plugins directly at runtime (synthesizing unwind tables): no .module.bin or DLL build needed
            plugin_src = os.path.join(self.tree, "mods", "hdr", "plugin.nro")
            self.assertEqual(skyline.plugin_state(self.tree, "hdr", ["plugin.nro"])[0]["built"], False)
            self.put("mods/hdr/plugin.nro", "nro", when=1000)
            self.put("dump/skyline/plugins.json", '{"deadbeef": {"module": "hdr", "mod": "hdr", "file": "mods/hdr/plugin.nro"}}\n')
            with mock.patch.object(skyline, "turned_on", lambda t: [("hdr", plugin_src)]), \
                    mock.patch.object(skyline, "nro_build_id", lambda p: "deadbeef"):
                self.assertEqual(skyline.plugin_state(self.tree, "hdr", ["plugin.nro"])[0]["built"], True)
                self.assertIsNone(skyline.game_link_reason(self.tree, mods=True))

    def test_prepare_skips_lua2cpp_and_reuses_unchanged_plugins(self):
        exefs = os.path.join(self.tree, "dump", "exefs")
        nro_dir = os.path.join(self.tree, "dump", "nro")
        out_dir = os.path.join(self.tree, "dump", "modules")
        os.makedirs(exefs, exist_ok=True)
        for n in ("main", "subsdk0", "sdk"):
            self.put(f"dump/exefs/{n}", "NSO0")

        def make_nro(name, bid_byte):
            p = os.path.join(nro_dir, name + ".nro")
            raw = bytearray(0x80)
            raw[0x10:0x14] = b"NRO0"
            raw[0x40] = bid_byte
            with open(p, "wb") as f:
                f.write(raw)
            os.utime(p, (1000, 1000))
            return p

        p_alpha = make_nro("alpha", 0xAA)
        make_nro("lua2cpp_mario", 0xBB)
        self.put("dump/nro/bases.txt", "alpha 40000000 40001000 AA\nlua2cpp_mario 40001000 40002000 BB\n")
        written = []

        def fake_write(path, name, out, runtime, bases, nro):
            written.append((name, bases[name]))
            with open(path, "rb") as f:
                bid = f.read(0x60)[0x40:0x60].hex().rstrip("0").upper() or "0"
            text = name.encode() + b"\0" + bid.encode() + b"\0"
            head = struct.pack("<8sQQQQQ10I", dragoon.MAGIC, runtime, bases[name], 0x1000, 0x1000, 0,
                               0, len(name) + 1, 0, 0, 0, 0, 0, 0, len(text), 0)
            for ext, data in ((".module.bin", head + text), (".reloc.bin", b"\0" * 0x1000)):
                dest = os.path.join(out, name + ext)
                with open(dest, "wb") as f:
                    f.write(data)
                os.utime(dest, (2000, 2000))
            return ""

        with mock.patch.dict(dragoon.recomp.MODULES, {"main": 0x7100000000, "subsdk0": 0x7108000000, "sdk": 0x7109000000}, clear=True), \
                mock.patch.object(dragoon.recomp, "NRO_DIR", nro_dir), \
                mock.patch.object(dragoon, "runtime_id", return_value=0x1234), \
                mock.patch.object(dragoon, "size_in_memory", return_value=0x1000), \
                mock.patch.object(dragoon, "write_module", side_effect=fake_write):
            dragoon.prepare(exefs, out_dir, nro=nro_dir, jobs=1)
            self.assertEqual([n for n, _ in written], ["alpha"])
            with open(os.path.join(out_dir, "modules.txt"), encoding="utf-8") as f:
                self.assertEqual(f.read().splitlines(), ["alpha"])

            # Second run with nothing changed: zero plugins rebuilt
            written.clear()
            dragoon.prepare(exefs, out_dir, nro=nro_dir, jobs=1)
            self.assertEqual(written, [])

            # Replacing alpha.nro with a different build_id (even with an older mtime) invalidates cache
            make_nro("alpha", 0xCC)
            os.utime(p_alpha, (500, 500))
            dragoon.prepare(exefs, out_dir, nro=nro_dir, jobs=1)
            self.assertEqual([n for n, _ in written], ["alpha"])


if __name__ == "__main__":
    unittest.main()
