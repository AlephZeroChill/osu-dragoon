#!/usr/bin/env python3
"""A made-up game of real ARM64 code, for the runtime with Dragoon (docs/DRAGOON.md) and for the recompiled one.

Usage: made_up_game.py [--out <dir>] [--libraries <dir>] [--dragoon <dir>] [--lua <dir>] [--recompile <dir>]
  --out        where it goes: <out>/exefs/{main,subsdk0,sdk}, <out>/nro/ and, for the runtime with Dragoon,
               <out>/modules/, <out>/patches/ and <out>/tables/ (default: build-linux-dragoon/game)
  --libraries  an ARM64 Linux system's files (default: deps/aarch64): LLVM's libunwind, libc++abi, libc++ and
               compiler-rt with their headers, and musl's static C library. docs/DRAGOON.md says where from.
  --dragoon    Dragoon's folder, for its small programs (default: ../dragoon)
  --lua        Lua 5.3's src folder (default: deps/lua-5.3.6/src)
  --recompile  a game tree to make of it for the recompiled runtime as well, to compare the two: after this,
               tools/linux/build_linux.py --port <dir> --out <dir>/build-linux --game-dll

Its modules are laid out as the console's are, at the addresses the game's have. The sdk has LLVM's unwinder and
C++ library in it, as the console's has. There is nothing of the real game or its SDK in it."""
import concurrent.futures
import glob
import multiprocessing
import os
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
GAME = os.path.join(HERE, "game")
# The runtime only starts a main with the build id of 13.0.5 (runtime/game_version.h): its hooks are for that one.
MAIN_ID = "21450C647B8C5940ED5B68218EA128FD3C5D597D"
FINALIZE_FIBER = 0x32F130   # (in the sdk: runtime/hle_fiber.c wraps the function at this address)
COMMON = ("--target=aarch64-linux-gnu -mcpu=cortex-a57 -O2 -fPIC -fno-stack-protector -mno-outline-atomics -fno-omit-frame-pointer "
          "-U_FORTIFY_SOURCE -funwind-tables -Wall -Wno-pointer-to-int-cast -Wno-unused-function -c").split()
LUA_LEFT_OUT = {"lua.c", "luac.c", "liolib.c", "loslib.c", "loadlib.c", "linit.c", "ldblib.c", "lutf8lib.c", "lbitlib.c"}


def arg(name, default):
    return os.path.abspath(sys.argv[sys.argv.index(name) + 1] if name in sys.argv else os.path.join(ROOT, default))


def run(*command):
    r = subprocess.run(command, capture_output=True, text=True)
    if r.returncode or r.stderr:
        print(r.stderr, file=sys.stderr)
    if r.returncode:
        raise SystemExit(f"{command[0]} failed: {command[-1]}")
    return r.stdout


def segments(elf):
    """The three parts of a linked module: [(address, contents, size in memory)]."""
    with open(elf, "rb") as f:
        raw = f.read()
    at, count = struct.unpack_from("<Q", raw, 0x20)[0], struct.unpack_from("<H", raw, 0x38)[0]
    parts = []
    for i in range(count):
        kind, _flags, off, addr, _p, size, mem, _align = struct.unpack_from("<IIQQQQQQ", raw, at + i * 56)
        if kind == 1:
            parts.append((addr, raw[off:off + size], mem))
    assert len(parts) == 3 and parts[0][0] == 0 and not any(p[0] & 0xFFF for p in parts), (elf, [(hex(p[0]), hex(p[2])) for p in parts])
    return parts


def lz4(data):
    """The data as an LZ4 block: each match is the last place where the same four bytes were."""
    out, last, at, start = bytearray(), {}, 0, 0

    def length(n):
        return b"" if n < 15 else b"\xff" * ((n - 15) // 255) + bytes([(n - 15) % 255])

    def add(literal, match=None, back=0):
        out.append(min(len(literal), 15) << 4 | (min(match, 15) if match is not None else 0))
        out.extend(length(len(literal)) + literal + (back.to_bytes(2, "little") + length(match) if match is not None else b""))
    while at + 12 < len(data):
        key = data[at:at + 4]
        before, last[key] = last.get(key), at
        if before is None or at - before > 0xFFFF:
            at += 1
            continue
        end = at + 4
        while end < len(data) - 5 and data[end] == data[before + end - at]:
            end += 1
        add(data[start:at], end - at - 4, at - before)
        at = start = end
    add(data[start:])
    return bytes(out)


def nso(elf, out, build_id, packed=False):
    parts = segments(elf)
    head = bytearray(0x100)
    struct.pack_into("<4sIII", head, 0, b"NSO0", 0, 0, 7 if packed else 0)
    at, stored = len(head), [lz4(bytes(data)) if packed else data for _addr, data, _mem in parts]
    for i, (addr, data, _mem) in enumerate(parts):
        struct.pack_into("<III", head, 0x10 + i * 0x10, at, addr, len(data))
        struct.pack_into("<I", head, 0x60 + i * 4, len(stored[i]))
        at += len(stored[i])
    struct.pack_into("<I", head, 0x3C, parts[2][2] - len(parts[2][1]))
    head[0x40:0x60] = bytes.fromhex(build_id).ljust(32, b"\0")
    with open(out, "wb") as f:
        f.write(bytes(head) + b"".join(stored))


def nro(elf, out, build_id):
    parts = segments(elf)
    image = bytearray()
    for addr, data, _mem in parts:
        image = image.ljust(addr, b"\0") + data
    image = image.ljust((len(image) + 0xFFF) & ~0xFFF, b"\0")
    struct.pack_into("<4sIII", image, 0x10, b"NRO0", 0, len(image), 0)
    ends = [parts[1][0], parts[2][0], len(image)]
    for i, (addr, _data, _mem) in enumerate(parts):
        struct.pack_into("<II", image, 0x20 + i * 8, addr, ends[i] - addr)
    struct.pack_into("<I", image, 0x38, max(0, parts[2][0] + parts[2][2] - len(image)))
    image[0x40:0x60] = bytes.fromhex(build_id).ljust(32, b"\0")
    with open(out, "wb") as f:
        f.write(image)


def fit_the_tools():
    """The tools know 13.0.5's functions by where they are and how they begin. Here only the fiber one is at its place."""
    sys.path.insert(0, os.path.join(ROOT, "tools"))
    import recomp
    wraps = recomp.runtime_wraps

    def unwind_jumpto(mod, found):   # (a newer one than the console's: a branch-target mark first, x30 loaded near the end)
        text = bytes(mod.image[:mod.text.end])
        begins, last = struct.pack("<II", 0xD50324DF, 0xA9410C02), struct.pack("<I", 0xF940801E)
        return {a: "rt_unwind_jumpto" for a in found if text[a:a + 8] == begins and last in text[a:a + 0x90]}

    def runtime_wraps():
        by_address, by_name = wraps()
        return {a: None for a in by_address if a == recomp.MODULES["sdk"] + FINALIZE_FIBER}, dict.fromkeys(by_name)

    recomp.unwind_jumpto, recomp.runtime_wraps = unwind_jumpto, runtime_wraps
    return recomp


def recompile(recomp, out, tree):
    """The game's C, as tools/recomp.py writes it, in a tree of its own."""
    os.makedirs(os.path.join(tree, "dump", "modules"), exist_ok=True)
    for name in ("runtime", "tools"):
        if not os.path.exists(os.path.join(tree, name)):
            os.symlink(os.path.relpath(os.path.join(ROOT, name), tree), os.path.join(tree, name))
    multiprocessing.set_start_method("fork", force=True)   # (its processes read settings that it changes on the way)
    recomp.ROOT = recomp.TREE = tree
    recomp.hook_list = lambda path=None: {}   # (tools/hooks.txt is about the real game's functions)
    discover = recomp.discover

    def with_symbols(mod):
        """musl has no unwind tables: a function of it that is only reached through a pointer would not be found."""
        found, sizes = discover(mod)
        elf = os.path.join(out, "work", recomp.module_key(mod.path) + ".elf")
        lines = run("llvm-nm", "--defined-only", elf).splitlines() if os.path.exists(elf) else []
        for a in {int(at, 16) for at, kind, _name in map(str.split, lines) if kind in "tTwW"}:
            if mod.text.mem <= a < mod.text.end:
                found.setdefault(a, {"b"})
        return found, sizes
    recomp.discover = with_symbols
    # musl is GCC's code, whose jump tables have offsets of 8 or 16 bits: such a jump may go anywhere in its function.
    from lift import Lifter
    analyze = Lifter.analyze_tables

    def analyze_tables(self):
        analyze(self)
        for i in range(2, (self.fend - self.fstart) // 4):
            pc = self.fstart + i * 4
            adr, add, br = struct.unpack_from("<III", self.img, pc - 8)
            if br & 0xFFFFFC1F == 0xD61F0000 and adr & 0x9F000000 == 0x10000000 and add & 0xFFE00000 == 0x8B200000 and i not in self.table_at:
                self.table_at[i] = set(range(self.fstart, self.fend, 4))
                if pc in self.unresolved:
                    self.unresolved.remove(pc)
    Lifter.analyze_tables = analyze_tables
    recomp.parallel_gen = lambda: False   # (its processes would not have the changes above)
    recomp.NRO_DIR = os.path.join(out, "nro")
    for name in [n for n in recomp.MODULES if n not in ("main", "subsdk0", "sdk")]:
        del recomp.MODULES[name]   # (tools/dragoon.py placed them elsewhere)
    import modcache
    for name in ("main", "subsdk0", "sdk", *(os.path.join("nro", n) for n in recomp.nro_modules())):
        if os.path.isdir(os.path.join(tree, "build", name)):   # (its build id is always the same, so it would be taken for up to date)
            modcache.clear_stamp(os.path.join(tree, "build", name))
    if not recomp.build_all(os.path.join(out, "exefs"), os.path.join(tree, "build"), os.cpu_count() or 4, compile_c=False):
        raise SystemExit("the recompiler failed")


def main():
    if "--help" in sys.argv:
        sys.exit(__doc__)
    out, libs = arg("--out", "build-linux-dragoon/game"), arg("--libraries", "deps/aarch64")
    kernels = os.path.join(arg("--dragoon", "../dragoon"), "crates", "dragoon-testing", "kernels", "kernels.c")
    lua = arg("--lua", "deps/lua-5.3.6/src")
    work = os.path.join(out, "work")
    for d in (work, os.path.join(out, "exefs"), os.path.join(out, "nro")):
        os.makedirs(d, exist_ok=True)
    builtin = os.path.join(run("clang", "-print-resource-dir").strip(), "include")
    musl = os.path.join(libs, "usr", "aarch64-linux-musl")
    c = ["clang", *COMMON, "-std=gnu11", "-nostdinc", "-isystem", builtin, "-isystem", os.path.join(musl, "include"), "-I", GAME]
    cxx = ["clang++", *COMMON, "-std=c++20", "-nostdinc", "-nostdinc++", "-isystem", os.path.join(libs, "usr", "include", "c++", "v1"),
           "-isystem", builtin, "-isystem", os.path.join(musl, "include"), "-I", GAME]
    lib64 = os.path.join(libs, "usr", "lib64")
    archives = [os.path.join(lib64, n) for n in ("libc++.a", "libunwind.a")]   # (Fedora's libc++ has libc++abi in it)
    archives += [os.path.join(musl, "lib64", "libc.a"),
                 *glob.glob(os.path.join(libs, "usr", "lib", "clang", "*", "lib", "aarch64-*", "libclang_rt.builtins.a"))]

    def compile_one(job):
        module, source, extra = job
        obj = os.path.join(work, module + "-" + os.path.basename(source) + ".o")
        run(*(cxx if source.endswith(".cpp") else c), *extra, source, "-o", obj)
        return module, obj

    def link(module, objects, *extra):
        elf = os.path.join(work, module + ".elf")
        run("ld.lld", "-m", "aarch64linux", "-shared", "--no-dependent-libraries", "-Bsymbolic", "--hash-style=sysv", "-z", "now", "-z", "norelro", "-z", "max-page-size=4096",
            "--unresolved-symbols=ignore-all", "--eh-frame-hdr", "-init=module_init", "-T", os.path.join(GAME, "module.ld"),
            *objects, *extra, "-o", elf)
        return elf

    # The NRO first: main has its file in it.
    _m, obj = compile_one(("nro", os.path.join(GAME, "nro.cpp"), []))
    nro_file = os.path.join(out, "nro", "extra.nro")
    nro(link("nro", [obj]), nro_file, "4E" * 20)

    own = lambda module, name, *extra: (module, os.path.join(GAME, name), list(extra))
    jobs = [own("sdk", "sdk.cpp"), own("sdk", "sdk.S"), own("subsdk0", "subsdk0.cpp"), own("main", "main.cpp"),
            own("main", "patched.S"), own("main", "nro.S", f'-DNRO="{nro_file}"'), own("main", "kernels.c", f'-DKERNELS="{kernels}"', "-Wno-everything"),
            own("main", "lua.c", "-I", lua)]
    jump = ["-Wno-string-plus-int", "-DLUAI_THROW(L,c)=guest_longjmp((c)->b, 1)", "-DLUAI_TRY(L,c,a)=if (guest_setjmp((c)->b) == 0) { a }",
            "-Dluai_jmpbuf=u64_buffer", "-include", os.path.join(GAME, "game.h"), "-Du64_buffer=JumpBuffer", "-include", os.path.join(GAME, "lua_jump.h")]
    jobs += [("main", f, jump) for f in sorted(glob.glob(os.path.join(lua, "*.c"))) if os.path.basename(f) not in LUA_LEFT_OUT]
    objects = {}
    with concurrent.futures.ThreadPoolExecutor() as pool:
        for module, obj in pool.map(compile_one, jobs):
            objects.setdefault(module, []).append(obj)
    if len(objects["main"]) < 20:
        raise SystemExit(f"no Lua in {lua}")

    # The sdk has whatever the others need of the C and C++ libraries.
    def names(which, module):
        return {n for o in objects[module] for n in run("llvm-nm", which, "--format=just-symbols", o).split()}
    needed = sorted((names("-u", "main") | names("-u", "subsdk0")) - names("--defined-only", "sdk"))
    ends = {"main": MAIN_ID, "subsdk0": "50" * 20, "sdk": "5D" * 20}
    for module in ("sdk", "subsdk0", "main"):
        extra = [f"--defsym=fixed_at={FINALIZE_FIBER:#x}", *(f"--undefined={n}" for n in needed), "--start-group", *archives, "--end-group"]
        elf = link(module, objects[module], *(extra if module == "sdk" else []))
        nso(elf, os.path.join(out, "exefs", module), ends[module], packed=module != "main")   # (main: a test changes its code)
    recomp = fit_the_tools()
    at = {name: int(a, 16) for a, _kind, name in map(str.split, run("llvm-nm", "--defined-only", os.path.join(work, "main.elf")).splitlines())}
    recomp.CODE_PATCHES = {MAIN_ID: [(at["patched_one"], 0x52800020, [0x52800040], "mov w0, #2"),
                                     (at["patched_more"], 0x7100201F, [0x12000800, 0x7100201F], "and w0, w0, #7 before cmp w0, #8")]}
    os.makedirs(os.path.join(out, "patches"), exist_ok=True)
    with open(os.path.join(out, "patches", "main.txt"), "w", newline="\n") as f:   # (the program has the real game's built in)
        f.writelines(f"{off:x} {was:x} {' '.join(f'{w:x}' for w in words)} switched\n" for off, was, words, _what in recomp.CODE_PATCHES[MAIN_ID])
    import dragoon
    # (one at a time: in this process, which has the made-up game's own hooks)
    dragoon.prepare(os.path.join(out, "exefs"), os.path.join(out, "modules"), os.path.join(out, "nro"), jobs=1)
    # What the tools find in the game's program, to compare what the runtime finds with it (tests/dragoon/tables.c).
    os.makedirs(os.path.join(out, "tables"), exist_ok=True)
    for module in dragoon.BOOT:
        dragoon.write_module(os.path.join(out, "exefs", module), module, os.path.join(out, "tables"), 0, {module: recomp.MODULES[module]}, os.path.join(out, "nro"))
    print(f"wrote {os.path.relpath(out)}")
    if "--recompile" in sys.argv:
        recompile(recomp, out, arg("--recompile", ""))


if __name__ == "__main__":
    main()
