#!/usr/bin/env python3
"""Dragoon runtime build helpers (docs/DRAGOON.md).

The program reads the game's own modules (main, subsdk0, sdk, game NROs, and Skyline plugins) directly
from the game's files at runtime (runtime/dragoon_modules.c). This module provides Cargo library builds,
runtime native-function table generation (`game_funcs.c`, `dragoon_runtime.c`), and metadata notes."""
import hashlib
import os
import re
import struct
import subprocess
import sys

TOOLS = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(TOOLS)

MAGIC = b"DRAGOON3"
BOOT = ("main", "subsdk0", "sdk")
NRO_BASE, NRO_LIMIT = 0x7110000000, 0x71F0000000
SLOT = 0x1000000   # (runtime/host.c SLOT_SHIFT)
RAN = "ran.bin"
REGIONS = "regions.bin"
NOTE = "dragoon.txt"
SHIPPED = "shipped.txt"
SOURCES = ("dragoon.cpp", "dragoon_modules.c")
FUNCS = "game_funcs.c"
RUNTIME = "dragoon_runtime.c"
WINDOWS = "x86_64-pc-windows-msvc"
SYSTEM_LIBS = ("ntdll.lib", "userenv.lib", "dbghelp.lib", "synchronization.lib")

CORE = (
    "rt_lookup",
    "rt_lookup_cached",
    "rt_eh_filter",
    "rt_trap",
    "rt_svc",
    "rt_ticks",
    "rt_unwind_jumpto",
    "rt_code_patches_on",
    "rt_plugin_patches_on",
    "rt_inline_hook",
)

CODE_PATCHES = {
    "21450C647B8C5940ED5B68218EA128FD3C5D597D": [   # main, 13.0.5
        (0x183526C, 0xF100227F, [0xF104027F], "cmp x19, #256 (Aegis)"),
        (0x18355BC, 0xF100227F, [0xF104027F], "cmp x19, #256 (Aegis)"),
        (0x18355D8, 0xF100211F, [0xF104011F], "cmp x8, #256 (Aegis)"),
        (0x18359A8, 0xF10022FF, [0xF10402FF], "cmp x23, #256 (Aegis)"),
        (0x1835E3C, 0xF100211F, [0xF104011F], "cmp x8, #256 (Aegis)"),
        (0x1836594, 0xF100227F, [0xF104027F], "cmp x19, #256 (Aegis)"),
        (0x18368B0, 0xF100213F, [0xF104013F], "cmp x9, #256 (Aegis)"),
        (0x1A1CDF0, 0xF100211F, [0xF104011F], "cmp x8, #256 (Aegis)"),
        (0x1A1CE34, 0xF100211F, [0xF104011F], "cmp x8, #256 (Aegis)"),
        (0x14DE31C, 0x7100213F, [0x7104013F], "cmp w9, #256 (Terry)"),
        (0x14E1624, 0x710022FF, [0x710402FF], "cmp w23, #256 (Terry)"),
        (0x14E17B0, 0x7100211F, [0x7104011F], "cmp w8, #256 (Terry)"),
        (0x1A56084, 0x94603F7B, [0x52800020], "mov w0, #1 (Tourney)"),
        (0x1A561B4, 0xF100211F, [0xF104011F], "cmp x8, #256 (Tourney)"),
        (0x1A55A74, 0x7100215F, [0x7104015F], "cmp w10, #256 (Tourney)"),
        (0x1A55B0C, 0x7100201F, [0x7104001F], "cmp w0, #256 (Tourney)"),
        (0x1A55B38, 0xF100201F, [0xF104001F], "cmp x0, #256 (Tourney)"),
        (0x1A55AA0, 0xF100201F, [0xF104001F], "cmp x0, #256 (Tourney)"),
        (0x1A55AD4, 0x7100217F, [0x7104017F], "cmp w11, #256 (Tourney)"),
        (0x1799ACC, 0x71001D1F, [0x7103FD1F], "cmp w8, #255 (the player check)"),
        (0x23DA5CC, 0xB9001AA9, [0x12000929, 0xB9001AA9], "and w9, w9, #7 before str w9, [x21, #0x18] (Classic)"),
        (0x35BC504, 0x7100229F, [0xD503201F], "nop: cmp w20, #8 (Inkling)"),
        (0x35BC508, 0x54003D62, [0xD503201F], "nop: b.hs (Inkling)"),
        (0x35BCF90, 0x7100231F, [0x12000B18, 0x7100231F], "and w24, w24, #7 before cmp w24, #8 (Inkling ink)"),
        (0xB0B614, 0xF9400008, [0x1400000E], "b +0x38 (Inkling c10+)"),
        (0xB0B618, 0xF9402908, [0xF9402908], "the game's own word after b +0x38 (Inkling c10+)"),
        (0x46D904, 0x93407E68, [0x93407E68, 0x9ACA090B, 0x9B0AA168], "sxtw x8, w19; udiv x11, x8, x10; msub x8, x11, x10, x8 (ink color)"),
        (0x46DA04, 0x93407E88, [0x93407E88, 0x9ACA090B, 0x9B0AA168], "sxtw x8, w20; udiv x11, x8, x10; msub x8, x11, x10, x8 (ink color)"),
        (0x69378C, 0x2A1303E8, [0x2A1303E8, 0x9ACA090B, 0x9B0AA168], "mov w8, w19; udiv x11, x8, x10; msub x8, x11, x10, x8 (ink color)"),
    ],
}


def folder():
    """Dragoon's own folder: SSBU_DRAGOON_DIR, or dragoon/ beside this one."""
    return os.path.abspath(os.environ.get("SSBU_DRAGOON_DIR") or os.path.join(os.path.dirname(ROOT), "dragoon"))


def commit(where):
    """Which Dragoon this is, for the build's note and the game's log."""
    r = subprocess.run(["git", "-C", where, "describe", "--always", "--dirty"], capture_output=True, text=True)
    return r.stdout.strip() or "unknown"


def include():
    """Where dragoon.h is."""
    return os.path.join(folder(), "crates", "dragoon-capi", "include")


def library(target, triple=None):
    """Dragoon's library, built by Cargo in the folder `target` if need be."""
    name = "CARGO_TARGET_" + (triple or "").upper().replace("-", "_") + "_RUSTFLAGS"
    flags = [os.environ["RUSTFLAGS"]] if os.environ.get("RUSTFLAGS") else []
    if os.environ.get("SSBU_LINUX_SYSROOT", "").strip() == "1" or triple == WINDOWS and os.name != "nt":
        crates = os.environ.get("CARGO_HOME") or os.path.join(os.path.expanduser("~"), ".cargo")
        flags += [f"--remap-path-prefix={where}={name_there}" for where, name_there in ((crates, "cargo"), (folder(), "dragoon"))]
    r = subprocess.run(["cargo", "build", "--quiet", "--release", "--package", "dragoon-capi", "--target-dir", target,
                        *(["--target", triple] if triple else [])], cwd=folder(),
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
    if os.path.exists(mark):
        os.remove(mark)


def beside_program(tree, name):
    built = "build" if sys.platform == "win32" else "build-linux" if sys.platform.startswith("linux") else None
    return built and os.path.join(tree, built, name)


def built_with_it(tree):
    note = beside_program(tree, NOTE)
    return note is not None and os.path.isfile(note)


def shipped(tree):
    return built_with_it(tree) and os.path.isfile(beside_program(tree, SHIPPED))


def write_shipped(out, runtime, commit=None, tag=None, repo=None):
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
    try:
        with open(os.path.join(modules, "modules.txt"), encoding="utf-8") as f:
            return [n for n in f.read().split() if n not in BOOT]
    except OSError:
        return []


def for_another_program(tree):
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
    modules, nro = os.path.join(tree, "dump", "modules"), os.path.join(tree, "dump", "nro", name + ".nro")
    try:
        return name in prepared(modules) and os.path.getmtime(os.path.join(modules, name + ".module.bin")) >= os.path.getmtime(nro)
    except OSError:
        return False


def commands(tree, jobs):
    program = [sys.executable, os.path.join(TOOLS, "linux", "build_linux.py"), "--port", tree,
               "--out", os.path.join(tree, "build-linux"), "--jobs", str(jobs)]
    return [] if shipped(tree) else [program]


def runtime_functions(runtime):
    """(HLE names, HLE_WRAP addresses, HLE_WRAP_EXPORT names), each sorted."""
    names, addresses, exported = set(), set(), set()
    for n in sorted(os.listdir(runtime)):
        if n.endswith(".c") and not n.startswith("._"):
            with open(os.path.join(runtime, n), encoding="utf-8") as f:
                text = f.read()
            names |= set(re.findall(r"^HLE\((\w+)\)", text, re.M))
            addresses |= {int(a, 16) for a in re.findall(r"^HLE_WRAP\(([0-9a-fA-F]+)\)", text, re.M)}
            exported |= set(re.findall(r"^HLE_WRAP_EXPORT\(([A-Za-z_]\w*)\)", text, re.M))
    return sorted(names), sorted(addresses), sorted(exported)


def funcs_text(runtime):
    """game_funcs.c: native functions and HLE_WRAP slots registered into Dragoon's module loader."""
    _names, addresses, exported = runtime_functions(runtime)
    out = ['/* Generated by tools/dragoon.py from runtime/*.c. */\n',
           '#include "host.h"\n#include "dragoon_run.h"\n\n',
           "GuestFn rt_unwind_jumpto, rt_wrap_missing;\nvoid rt_inline_hook(Cpu *c, u64 at);\n"]
    out += [f"GuestFn hle_wrap_{a:x};\n" for a in addresses]
    out += [f"void hle_wrap_{n}(Cpu *c, GuestFn *orig);\n" for n in exported]
    out += [f"static GuestFn *orig_{a:x} = rt_wrap_missing;\nvoid f_{a:x}_orig(Cpu *c) {{ orig_{a:x}(c); }}\n" for a in addresses]
    rows = [f'    {{"{name}", (RtGameFn *){name}, 0, 0}},\n' for name in CORE]
    rows += [f'    {{"hle_wrap_{a:x}", (RtGameFn *)hle_wrap_{a:x}, 0x{a:X}ull, &orig_{a:x}}},\n' for a in addresses]
    rows += [f'    {{"hle_wrap_{n}", (RtGameFn *)hle_wrap_{n}, 0, 0}},\n' for n in exported]
    out.append("\nconst RtGameFunc rt_game_funcs[] = {\n" + "".join(rows) + "    {0, 0, 0, 0}\n};\n"
               f"const u32 rt_game_func_count = {len(rows)};\n")
    return "".join(out)


def runtime_id(runtime):
    """A hash of the runtime's native function set."""
    names, addresses, exported = runtime_functions(runtime)
    text = "\n".join([MAGIC.decode(), *names, "", *map(str, addresses), "", *exported])
    return int.from_bytes(hashlib.sha256(text.encode()).digest()[:8], "little")


def runtime_text(runtime):
    """dragoon_runtime.c: runtime_id and built-in game code patches for runtime/dragoon_modules.c."""
    rows = [f'    {{"{build}", {was:#x}, {{{off:#x}, 1, {len(words)}, {{{", ".join(map(hex, words))}}}}}}},   /* {what} */\n'
            for build, found in CODE_PATCHES.items() for off, was, words, what in found]
    return ('#include "dragoon_run.h"\n\n' f"const u64 rt_dragoon_runtime = {runtime_id(runtime):#x}ull;\n"
            "const RtBuiltPatch rt_dragoon_patches[] = {\n" + "".join(rows) + "    {0}\n};\n"
            f"const u32 rt_dragoon_patch_count = {len(rows)};\n")
