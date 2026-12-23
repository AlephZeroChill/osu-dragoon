"""The runtime with Dragoon in place of the recompiled game (docs/DRAGOON.md), with the made-up game of tests/dragoon:
a start without anything known, one with what the last start compiled, no compiling ahead, little memory for code, all
code thrown away again and again, the code patches' switch, and files that don't belong to the program.

Needs the program (tools/linux/build_linux.py --dragoon --out build-linux-dragoon) and the ARM64 libraries and Lua that
docs/DRAGOON.md names; skipped without them. SSBU_DRAGOON_TEST_ROUNDS=<n>: the starts that lose their code n times (default 3).

tests/dragoon/expected.txt is what the game prints, less its times. The recompiled runtime prints the same."""
import concurrent.futures
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import dragoon  # noqa: E402

OUT = os.path.join(ROOT, "build-linux-dragoon")
PROGRAM = os.path.join(OUT, "ssbu")
NEEDED = [PROGRAM, os.path.join(ROOT, "deps", "aarch64", "usr", "lib64", "libunwind.a"), os.path.join(ROOT, "deps", "lua-5.3.6", "src")]
ROUNDS = int(os.environ.get("SSBU_DRAGOON_TEST_ROUNDS", "3"))


def missing():
    if not sys.platform.startswith("linux"):
        return "Linux only"
    absent = [os.path.relpath(p, ROOT) for p in NEEDED if not os.path.exists(p)]
    return f"needs {', '.join(absent)}" if absent else ""


@unittest.skipIf(missing(), missing())
class MadeUpGame(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.folder = tempfile.mkdtemp(prefix="opensmash-dragoon-")
        cls.addClassCleanup(shutil.rmtree, cls.folder, True)
        r = subprocess.run([sys.executable, "-B", os.path.join(ROOT, "tests", "dragoon", "made_up_game.py"),
                            "--out", os.path.join(cls.folder, "game")], cwd=ROOT, capture_output=True, text=True)
        if r.returncode:
            raise AssertionError("the made-up game did not build:\n" + r.stdout[-3000:] + r.stderr[-3000:])
        with open(os.path.join(ROOT, "tests", "dragoon", "expected.txt"), encoding="utf-8") as f:
            cls.expected = f.read().splitlines()

    def modules(self, name):
        """A copy of the game's files for one test: the program writes into their folder."""
        there = os.path.join(self.folder, name)
        shutil.copytree(os.path.join(self.folder, "game", "modules"), there)
        return there

    def start(self, modules, **settings):
        """(exit status, all it said, the game's own lines less its times, the numbers of its report)"""
        env = {k: v for k, v in os.environ.items() if not k.startswith("SSBU_")}
        env.update(SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy", SSBU_DRAGOON_STATUS="1", **settings)
        r = subprocess.run([PROGRAM, modules], cwd=os.path.dirname(modules), env=env, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, timeout=120)
        said = r.stdout.decode("utf-8", "replace")
        lines = [line[8:] for line in said.splitlines() if line.startswith("[guest] ")]
        report = re.search(r"^\[dragoon\] (\d+) regions .* (\d+) flushes, .* at most (\d+) deep", said, re.M)
        return r.returncode, said, [line for line in lines if not line.startswith("time ")], report and [int(x) for x in report.groups()]

    def same(self, result, expected=None):
        status, said, lines, report = result
        self.assertEqual(lines, expected or self.expected, said[-3000:])
        self.assertEqual(status, 0, said[-3000:])
        self.assertIn("guest process exited", said)
        self.assertLess(report[2], 20, "jumps past native functions leave their runs behind")

    def test_two_starts(self):
        modules = self.modules("two")
        self.same(self.start(modules))
        known = os.path.join(modules, dragoon.REGIONS)
        self.assertGreater(os.path.getsize(known), 1000)
        self.same(self.start(modules))
        with open(known, "r+b") as f:   # (cut off, and with nonsense in it: a start must do without)
            f.truncate(os.path.getsize(known) // 2 + 3)
            f.seek(200)
            f.write(b"\xff" * 64)
        self.same(self.start(modules))

    def test_nothing_ahead(self):
        modules = self.modules("nothing")
        result = self.start(modules, SSBU_DRAGOON_AHEAD="0")
        self.same(result)
        self.assertFalse(os.path.exists(os.path.join(modules, dragoon.REGIONS)))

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

    def test_back_to_the_recompiled_game(self):
        tree = os.path.join(self.folder, "back")
        game, dump = os.path.join(self.folder, "game"), os.path.join(tree, "dump")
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

    def test_files_of_another_program(self):
        modules = self.modules("other")
        name = os.path.join(modules, "main.module.bin")
        with open(name, "r+b") as f:   # (the number that stands for the runtime's native functions)
            f.seek(8)
            f.write(b"\0" * 8)
        status, said, lines, _report = self.start(modules)
        self.assertNotEqual(status, 0)
        self.assertEqual(lines, [])
        self.assertIn("tools/dragoon.py", said)


LIBRARY = os.path.join(OUT, "dragoon", "release", "libdragoon_capi.a")


@unittest.skipUnless(sys.platform.startswith("linux") and shutil.which("clang++") and os.path.exists(LIBRARY), "needs Linux, clang and the program")
class Runner(unittest.TestCase):
    """tests/dragoon/runner.cpp: native functions that go on with the game's own code, and those that compiled code calls."""
    @classmethod
    def setUpClass(cls):
        folder = tempfile.mkdtemp(prefix="opensmash-dragoon-")
        cls.addClassCleanup(shutil.rmtree, folder, True)
        cls.program = os.path.join(folder, "runner")
        header = os.path.join(dragoon.folder(), "crates", "dragoon-capi", "include")
        r = subprocess.run(["clang++", "-std=c++20", "-O1", "-w", "-D_GNU_SOURCE", "-DSSBU_DRAGOON", "-I", "runtime", "-I", "runtime/linux/include", "-I", "runtime/macos/include",
                            "-I", header, "tests/dragoon/runner.cpp", LIBRARY, "-lpthread", "-lm", "-ldl", "-o", cls.program], cwd=ROOT, capture_output=True, text=True)
        if r.returncode:
            raise AssertionError("runner.cpp did not build:\n" + r.stderr[-3000:])

    def test_native_functions(self):
        r = subprocess.run([self.program], capture_output=True, text=True, timeout=60)
        self.assertEqual((r.returncode, r.stdout), (0, "0 failed\n"), r.stderr)

    def test_a_leaf_that_runs_the_guest_is_refused(self):
        r = subprocess.run([self.program, "refused"], capture_output=True, text=True, timeout=60)
        self.assertEqual(r.returncode, 7, r.stdout + r.stderr)
        self.assertIn("the native function at 0x7100000100 is a leaf (dragoon_leaf), but it runs the guest's code at 0x7100000100", r.stdout)


class RollbackWrappers(unittest.TestCase):
    """Without rollback most of runtime/hle_rb_wraps.c does nothing, so runtime/linux/dragoon_modules.c leaves those out."""
    def setUp(self):
        with open(os.path.join(ROOT, "runtime", "hle_rb_wraps.c"), encoding="utf-8") as f:
            self.wraps = f.read()

    def test_the_list(self):
        with open(os.path.join(ROOT, "runtime", "linux", "dragoon_modules.c"), encoding="utf-8") as f:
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


@unittest.skipUnless(sys.platform.startswith("linux") and shutil.which("clang"), "needs Linux and clang")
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

    @unittest.skipUnless(sys.platform.startswith("linux"), "Linux only")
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


if __name__ == "__main__":
    unittest.main()
