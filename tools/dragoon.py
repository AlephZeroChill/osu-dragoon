#!/usr/bin/env python3
"""Modding plugins for a program with Dragoon in place of the recompiled game, and that program (docs/DRAGOON.md).

Usage: dragoon.py <exefs dir> [--out <dir>] [--nro <dir>] [--jobs N]
       dragoon.py --windows [--out <dir>]

The program reads the game's own modules (main, subsdk0, sdk and its NROs) from the game's files. A modding plugin mostly has
no unwind tables and its patches come from tools/skyline.py, so for each this writes into <out> (default: dump/modules):
  <name>.reloc.bin    the image with its base relocations applied, as tools/recomp.py writes it
  <name>.module.bin   its tables: where functions start, its exports, what it imports, and which of
                      its functions the runtime replaces (runtime/dragoon_modules.c reads it)
  modules.txt         the plugins' names, in the order they are loaded
No C is written and nothing is compiled. The files hold the game's code and are the player's own.

The plugins (default: dump/nro) are those that <nro>/bases.txt lists, but not at the addresses it has for
the recompiled build: all code has to lie within 4 GiB here, so they come right after the sdk.

--windows makes the program for Windows, <out>/ssbu.exe (default: build): the runtime with Dragoon's library, which
Cargo builds. It works on Linux as well, with clang-cl, lld-link and llvm-lib on the PATH, `rustup target add
x86_64-pc-windows-msvc`, and Microsoft's C runtime and Windows SDK in deps/msvc (tools/msvc_deps.py). The program for
Linux is tools/linux/build_linux.py --dragoon."""
import concurrent.futures
import contextlib
import hashlib
import io
import os
import struct
import subprocess
import sys

TOOLS = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOLS)
import game_dll  # noqa: E402
import recomp  # noqa: E402
import this_pc  # noqa: E402

MAGIC = b"DRAGOON3"
BOOT = ("main", "subsdk0", "sdk")
# Between the sdk and the addresses of native functions (runtime/host.h NATIVE_BASE).
NRO_BASE, NRO_LIMIT = 0x7110000000, 0x71F0000000
SLOT = 0x1000000   # (runtime/host.c SLOT_SHIFT)
SETJMP = "rt_guest_setjmp"
RAN = "ran.bin"   # (what the game's code ran, for the next start: runtime/dragoon.cpp writes it. It goes by build ids, so changed modules do no harm)
REGIONS = "regions.bin"   # (the same of older versions)
NOTE = "dragoon.txt"   # (beside a program with Dragoon: its build writes it, another kind of build removes it)
SHIPPED = "shipped.txt"   # (beside a program that came finished in a package: tools/linux/ready_made.py writes it)
SOURCES = ("dragoon.cpp", "dragoon_modules.c")   # (of runtime/: only in a program with Dragoon)
RUNTIME = "dragoon_runtime.c"   # (generated: runtime_text)
WINDOWS = "x86_64-pc-windows-msvc"
SYSTEM_LIBS = ("ntdll.lib", "userenv.lib", "dbghelp.lib", "synchronization.lib")   # (what Rust's standard library needs besides cc.SYSTEM_LIBS)
NONE, BY_ADDRESS, BY_NAME = range(3)


def folder():
    """Dragoon's own folder: SSBU_DRAGOON_DIR, or dragoon/ beside this one."""
    return os.path.abspath(os.environ.get("SSBU_DRAGOON_DIR") or os.path.join(os.path.dirname(recomp.ROOT), "dragoon"))


def commit(where):
    """Which Dragoon this is, for the build's note and the game's log."""
    r = subprocess.run(["git", "-C", where, "describe", "--always", "--dirty"], capture_output=True, text=True)
    return r.stdout.strip() or "unknown"


def include():
    """Where dragoon.h is."""
    return os.path.join(folder(), "crates", "dragoon-capi", "include")


def library(target, triple=None):
    """Dragoon's library, built by Cargo in the folder `target` if need be (its tests and other parts are not)."""
    name = "CARGO_TARGET_" + (triple or "").upper().replace("-", "_") + "_RUSTFLAGS"
    flags = [os.environ["RUSTFLAGS"]] if os.environ.get("RUSTFLAGS") else []
    # A program for others (every one for Windows that isn't built there): no folder of this PC in it.
    if os.environ.get("SSBU_LINUX_SYSROOT", "").strip() == "1" or triple == WINDOWS and os.name != "nt":
        crates = os.environ.get("CARGO_HOME") or os.path.join(os.path.expanduser("~"), ".cargo")
        flags += [f"--remap-path-prefix={where}={name_there}" for where, name_there in ((crates, "cargo"), (folder(), "dragoon"))]
    r = subprocess.run(["cargo", "build", "--quiet", "--release", "--package", "dragoon-capi", "--target-dir", target,
                        *(["--target", triple] if triple else [])], cwd=folder(),
                       # (Windows: with the C runtime inside of the program, as tools/cc.py has it)
                       env={**os.environ, **({name: "-Ctarget-feature=+crt-static"} if triple == WINDOWS else {}),
                            **({"RUSTFLAGS": " ".join(flags)} if flags else {})})
    if r.returncode:
        raise SystemExit(f"Dragoon did not build in {folder()} (SSBU_DRAGOON_DIR names another place)"
                         + (f". It needs Rust's libraries for Windows: rustup target add {triple}" if triple else ""))
    return os.path.join(target, triple or "", "release", "dragoon_capi.lib" if triple == WINDOWS else "libdragoon_capi.a")


def write_note(path):
    with open(path, "w", newline="\n") as f:
        f.write(f"Dragoon {commit(folder())}\n")
    mark = os.path.join(os.path.dirname(path), SHIPPED)
    if os.path.exists(mark):   # (built here now)
        os.remove(mark)


def windows_program(out):
    """<out>/ssbu.exe with Dragoon. Built on another system, it is for others: not finished with this PC's folders in it."""
    os.makedirs(out, exist_ok=True)
    exe = os.path.join(out, "ssbu.exe")
    done = recomp.link([], exe, jit=library(os.path.join(out, "dragoon"), WINDOWS))
    if done and os.name != "nt" and this_pc.in_file(exe):
        os.remove(exe)
        raise SystemExit(f"{exe} had a folder of this PC in it, so it was removed (tools/this_pc.py)")
    return done


def beside_program(tree, name):
    """A file beside a tree's program, or None on a system that Dragoon isn't for."""
    built = "build" if sys.platform == "win32" else "build-linux" if sys.platform.startswith("linux") else None
    return built and os.path.join(tree, built, name)


def built_with_it(tree):
    """Whether a tree's program is one with Dragoon."""
    note = beside_program(tree, NOTE)
    return note is not None and os.path.isfile(note)


def shipped(tree):
    """Whether a tree's program came finished: nothing is compiled there, whatever its files' dates are."""
    return built_with_it(tree) and os.path.isfile(beside_program(tree, SHIPPED))


def write_shipped(out, runtime, commit=None, tag=None, repo=None):
    """SHIPPED in the folder of a program: the number that its modules' files must have (runtime_id),
    plus optional release metadata (commit, tag, repo) used by binary self-updates."""
    lines = [f"runtime {runtime_id(runtime):#x}\n"]
    if commit:
        lines.append(f"commit {commit}\n")
    if tag:
        lines.append(f"tag {tag}\n")
    if repo:
        lines.append(f"repo {repo}\n")
    with open(os.path.join(out, SHIPPED), "w", newline="\n") as f:
        f.writelines(lines)


def prepared(modules):
    """The plugins that were prepared in this folder."""
    try:
        with open(os.path.join(modules, "modules.txt"), encoding="utf-8") as f:
            return [n for n in f.read().split() if n not in BOOT]   # (BOOT: an older version's)
    except OSError:
        return []


def for_another_program(tree):
    """Whether a tree's plugins were prepared for a finished program that was here before this one."""
    modules = os.path.join(tree, "dump", "modules")
    try:
        for name in prepared(modules):
            with open(beside_program(tree, SHIPPED), encoding="utf-8") as f:
                wanted = int(f.read().split()[1], 16)
            with open(os.path.join(modules, name + ".module.bin"), "rb") as f:
                if f.read(16) != struct.pack("<8sQ", MAGIC, wanted):
                    return True
    except (OSError, ValueError, IndexError):
        return True
    return False


def ready(tree, name):
    """Whether a plugin is among those the program loads: its files are there, and newer than the plugin."""
    modules, nro = os.path.join(tree, "dump", "modules"), os.path.join(tree, "dump", "nro", name + ".nro")
    try:
        return name in prepared(modules) and os.path.getmtime(os.path.join(modules, name + ".module.bin")) >= os.path.getmtime(nro)
    except OSError:
        return False


def commands(tree, jobs):
    """The commands that prepare a tree's plugins and make its program, in order. Without the second where that is SHIPPED."""
    this = [sys.executable, os.path.join(TOOLS, "dragoon.py")]
    program = ([*this, "--windows", "--out", os.path.join(tree, "build")] if sys.platform == "win32" else
               [sys.executable, os.path.join(TOOLS, "linux", "build_linux.py"), "--dragoon", "--port", tree,
                "--out", os.path.join(tree, "build-linux"), "--jobs", str(jobs)])
    modules = [*this, os.path.join(tree, "dump", "exefs"), "--out", os.path.join(tree, "dump", "modules"),
               "--nro", os.path.join(tree, "dump", "nro")]
    return [modules] if shipped(tree) else [modules, program]


def runtime_id(runtime):
    """A number for the set of native functions that the runtime has. A module's file and the program must agree on it."""
    names, addresses, exported = game_dll.runtime_functions(runtime)
    text = "\n".join([MAGIC.decode(), *names, "", *map(str, addresses), "", *exported])
    return int.from_bytes(hashlib.sha256(text.encode()).digest()[:8], "little")


def runtime_text(runtime):
    """RUNTIME: that number, and the code patches of the game's program, for runtime/dragoon_modules.c."""
    rows = [f'    {{"{build}", {was:#x}, {{{off:#x}, 1, {len(words)}, {{{", ".join(map(hex, words))}}}}}}},   /* {what} */\n'
            for build, found in recomp.CODE_PATCHES.items() for off, was, words, what in found]
    return ('#include "dragoon_run.h"\n\n' f"const u64 rt_dragoon_runtime = {runtime_id(runtime):#x}ull;\n"
            "const RtBuiltPatch rt_dragoon_patches[] = {\n" + "".join(rows) + "    {0}\n};\n"
            f"const u32 rt_dragoon_patch_count = {len(rows)};\n")


def replaced(mod, base, found, funcs, name):
    """[(offset, native function, how it gets to the original)] in order."""
    rows = []
    if name in recomp.standard_plugins():   # (it keeps its own exports, as in tools/recomp.py _build)
        forwards = {**recomp.unwind_jumpto(mod, found), **recomp.resolve_wraps(mod, base, dict(funcs), name)}
    else:
        forwards = recomp.forwards(mod, base, found, funcs, name)
    jumps = {v for n, v, _s, info, _x in mod.exports if n in recomp.SETJMP_NAMES}
    for off, what in sorted({**forwards, **{v: SETJMP for v in jumps}}.items()):
        if isinstance(what, str):
            rows.append((off, what, NONE))
        elif len(what) == 2:
            rows.append((off, what[1], BY_ADDRESS))
        else:
            rows += [(off, n, BY_NAME) for n in reversed([what[1], *what[3:]])]
    return rows


def patches(mod, name):
    """[(offset, whether only with the code patches' switch on, words)]: this PC's own, and the built-in ones."""
    rows = [(off, 0, was, [now]) for off, was, now in recomp.local_patches(name)]
    rows += [(off, 1, was, words) for off, was, words, _what in recomp.CODE_PATCHES.get(mod.build_id, [])]
    good = []
    for off, switched, was, words in rows:
        if off + 4 <= len(mod.image) and mod.u32(off) == was and len(words) <= 3:
            good.append((off, switched, words))
        else:
            print(f"{name}: code patch at {off:#x} left out: not {was:08x} there")
    return good


class Strings:
    def __init__(self):
        self.data, self.at = bytearray(), {}

    def __call__(self, text):
        if text not in self.at:
            self.at[text] = len(self.data)
            self.data += text.encode() + b"\0"
        return self.at[text]


def tables(path, name, base, runtime, loaded=None, eh=recomp._UNSET):
    """(contents of <name>.module.bin, the image's size)"""
    mod, found, funcs = loaded or recomp.load(path)
    text = Strings()
    imports, relocs = {}, []
    for off, typ, sym, addend in mod.relocs:
        if typ == 1027:   # (applied in the image)
            continue
        sname, _value, _size, info, _shndx = mod.symbols[sym]
        relocs.append((off, addend, imports.setdefault(sname, (len(imports), info >> 4 == 2))[0]))
    if eh is recomp._UNSET:
        eh = recomp.unwind_tables(path, loaded=(mod, found, funcs)) if path.endswith(".nro") else None
    size = eh[0] + len(eh[1]) if eh else mod.mem_end
    entries = [a for a, _size in funcs]
    natives = replaced(mod, base, found, funcs, name)
    body = [struct.pack(f"<{len(entries)}I", *entries)]
    body += [struct.pack("<QII", base + v, text(n), 0) for n, v, _s, _i, _x in mod.exports]
    body += [struct.pack("<II", text(n), weak) for n, (_i, weak) in imports.items()]
    body += [struct.pack("<QqII", off, addend, i, 0) for off, addend, i in relocs]
    body += [struct.pack("<IIII", off, text(fn), how, 0) for off, fn, how in natives]
    changed = patches(mod, name)
    body += [struct.pack("<6I", off, switched, len(words), *words, *[0] * (3 - len(words))) for off, switched, words in changed]
    head = struct.pack("<8sQQQQQ10I", MAGIC, runtime, base, size, mod.text.end, base + mod.dyn.get(12, 0), text(name), text(mod.build_id),
                       len(entries), len(mod.exports), len(imports), len(relocs), len(natives), len(changed), len(text.data), 0)
    print(f"{name}: {len(entries):,} functions, {len(mod.exports):,} exports, {len(imports):,} imports, "
          f"{len(natives):,} functions replaced natively, {len(changed)} code patches")
    return head + b"".join(body) + bytes(text.data), size


def size_in_memory(path):
    """How much room a module's image takes, with the unwind tables made for it."""
    mod = recomp.Module(path)
    if path.endswith(".nro"):
        sizes = recomp.sizes_of(mod)
        if sum(sizes.values()) * 4 < mod.text.end - mod.text.mem:
            found, funcs = recomp.functions(mod)
            eh = recomp.unwind_tables(path, loaded=(mod, found, funcs))
            if eh:
                return eh[0] + len(eh[1])
    return mod.mem_end


def write_module(path, name, out, runtime, bases, nro):
    """A module's two files. Returns what there is to say about it (it runs in a process of its own)."""
    recomp.NRO_DIR = nro
    recomp.MODULES.update(bases)
    said = io.StringIO()
    with contextlib.redirect_stdout(said):
        loaded = recomp.load(path)
        eh = recomp.unwind_tables(path, loaded=loaded) if path.endswith(".nro") else None
        data, _size = tables(path, name, bases[name], runtime, loaded=loaded, eh=eh)
        recomp.image(path, os.path.join(out, name + ".reloc.bin"), mod=loaded[0], eh=eh)
    with open(os.path.join(out, name + ".module.bin"), "wb") as f:
        f.write(data)
    return said.getvalue()


class Here:
    """In place of a pool of processes, for one module at a time: in this process, with what was changed in it."""
    def __enter__(self):
        return self

    def __exit__(self, *_):
        pass

    def map(self, fn, *args, chunksize=1):
        return map(fn, *args)

    def submit(self, fn, *args):
        job = concurrent.futures.Future()
        job.set_result(fn(*args))
        return job


def workers(jobs=None):
    """Processes for the plugins, several at a time."""
    n = max(1, min(jobs or os.cpu_count() or 1, 16))
    return concurrent.futures.ProcessPoolExecutor(n) if n > 1 else Here()


def _cached_module(nro_path, name, out, runtime):
    """If <out>/<name>.module.bin and .reloc.bin are already up to date for this NRO and runtime_id,
    return (base, image_size); else None."""
    mod_p = os.path.join(out, name + ".module.bin")
    rel_p = os.path.join(out, name + ".reloc.bin")
    try:
        nro_mt = os.path.getmtime(nro_path)
        mod_mt = os.path.getmtime(mod_p)
        if mod_mt < nro_mt or os.path.getmtime(rel_p) < nro_mt:
            return None
        patch_p = os.path.join(os.path.dirname(os.path.abspath(out)), "patches", name + ".txt")
        if os.path.isfile(patch_p) and mod_mt < os.path.getmtime(patch_p):
            return None
        with open(nro_path, "rb") as f:
            nro_head = f.read(0x60)
        if len(nro_head) < 0x60 or nro_head[0x10:0x14] != b"NRO0":
            return None
        nro_bid = nro_head[0x40:0x60].hex().rstrip("0").upper() or "0"
        with open(mod_p, "rb") as f:
            blob = f.read()
        if len(blob) < 88:
            return None
        magic, rt, base, size, _te, _init, name_off, bid_off, *_counts, text_len, _pad = struct.unpack_from("<8sQQQQQ10I", blob, 0)
        if magic != MAGIC or rt != runtime or size == 0 or text_len == 0 or text_len > len(blob) - 88:
            return None
        strings = blob[len(blob) - text_len:]
        mod_name = strings[name_off:strings.index(b"\0", name_off)].decode("utf-8", "replace")
        mod_bid = strings[bid_off:strings.index(b"\0", bid_off)].decode("utf-8", "replace")
        if mod_name == name and mod_bid == nro_bid:
            return base, size
    except (OSError, ValueError):
        pass
    return None


def prepare(exefs, out, nro=None, jobs=None):
    """Every plugin's two files, and modules.txt (skipping game lua2cpp_* NROs and unchanged plugins)."""
    recomp.NRO_DIR = nro or recomp.NRO_DIR
    os.makedirs(out, exist_ok=True)
    runtime = runtime_id(os.path.join(recomp.ROOT, "runtime"))
    paths = recomp.module_paths(exefs)
    # (what a run compiled of the modules before these; and the game's program, which older versions had here too: 150 MB)
    for old in (REGIONS, *(n + kind for n in BOOT for kind in (".module.bin", ".reloc.bin"))):
        if os.path.exists(os.path.join(out, old)):
            os.remove(os.path.join(out, old))
    # Game fighter NROs (lua2cpp_*) are loaded directly from data.arc at runtime by dragoon_nro_from_memory().
    nros = [n for n in paths if n not in BOOT and not n.startswith("lua2cpp_")]
    cached = {n: _cached_module(paths[n], n, out, runtime) for n in nros}
    uncached = [n for n in nros if cached[n] is None]
    with workers(jobs) as pool:
        sizes = {n: cached[n][1] for n in nros if cached[n] is not None}
        if uncached:
            for name, size in zip(uncached, pool.map(size_in_memory, [paths[n] for n in uncached], chunksize=4)):
                sizes[name] = size
        after, bases = NRO_BASE, {}
        for name in nros:
            bases[name] = after
            after += (sizes[name] + SLOT - 1) // SLOT * SLOT
            if after > NRO_LIMIT:
                raise SystemExit(f"no room left for {name} among the game's modules")
        todo = [n for n in nros if cached[n] is None or cached[n][0] != bases[n]]
        jobs = [pool.submit(write_module, paths[n], n, out, runtime, bases, recomp.NRO_DIR) for n in todo]
        for n, job in enumerate(jobs, 1):
            print(job.result(), end="")
            print(f"  {n} of {len(jobs)} plugins", flush=True)
    with open(os.path.join(out, "modules.txt"), "w", newline="\n") as f:
        f.writelines(n + "\n" for n in nros)


def make_way(tree):
    """For a build of the recompiled game: its images in the place of ours, and our other files gone.

    Both kinds have their images in dump/modules under the same names, but the NROs at different addresses.
    tools/recomp.py keeps an image that is newer than its module, so it would keep ours."""
    modules = os.path.join(tree, "dump", "modules")
    ours = [n for n in os.listdir(modules) if n.endswith(".module.bin")] if os.path.isdir(modules) else []
    if not ours:
        return
    recomp.NRO_DIR = os.path.join(tree, "dump", "nro")
    paths = recomp.module_paths(os.path.join(tree, "dump", "exefs"))
    with contextlib.redirect_stdout(io.StringIO()):   # (a line for each)
        for name, path in paths.items():
            recomp.image(path, os.path.join(modules, name + ".reloc.bin"))
    # Only now: until all images are right, a build that was stopped has to do this again.
    for n in ("modules.txt", REGIONS, *ours):
        if os.path.exists(os.path.join(modules, n)):
            os.remove(os.path.join(modules, n))
    print(f"{len(paths)} modules' images were Dragoon's: written again for the recompiled game")


def main():
    if "--windows" in sys.argv:
        sys.exit(0 if windows_program(os.path.abspath(recomp.arg("--out", os.path.join(recomp.ROOT, "build")))) else 1)
    if len(sys.argv) < 2 or sys.argv[1].startswith("-"):
        sys.exit(__doc__)
    prepare(sys.argv[1], recomp.arg("--out", os.path.join(recomp.ROOT, "dump", "modules")), recomp.arg("--nro"),
            int(recomp.arg("--jobs") or 0) or None)


if __name__ == "__main__":
    main()
