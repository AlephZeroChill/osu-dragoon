#!/usr/bin/env python3
"""Build OpenSmash-Dragoon for x86-64 Linux (tools/linux/toolchain.py, docs/DRAGOON.md).

Usage: build_linux.py [--port <dir>] [--out <dir>] [--jobs N] [--runtime-only] [--link-only] [--dragoon]
"""
import os
import re
import shutil
import subprocess
import sys
import threading
import time
from collections import Counter

from toolchain import (CFLAGS, CLANG, DXVK_INCLUDE, DXVK_LIBS, FOR_OTHERS, HOST_LINUX, ISA, ISA_TOLD, ISA_WHY, LLVM, LLVM_NM, REPO,
                       RUNTIME, SYSROOT, TARGET, TOOLCHAIN, VKD3D_BUILD, VKD3D_SRC, compile_command, default_port, run, wrapped)

sys.path.insert(0, os.path.join(REPO, "tools"))
import dragoon  # noqa: E402
import isa  # noqa: E402
import ladder  # noqa: E402
import objcache  # noqa: E402
import progress  # noqa: E402


def arg(name, default=None):
    return sys.argv[sys.argv.index(name) + 1] if name in sys.argv else default


PORT = os.path.abspath(arg("--port") or default_port())
OUT = os.path.abspath(arg("--out", os.path.join(REPO, "build-linux")))
JOBS = int(arg("--jobs", str(max(4, (os.cpu_count() or 8) - 2))))
GEN = os.path.join(OUT, "gen")

RUNTIME_INCLUDES = ["-I", os.path.join(RUNTIME, "linux", "include"), "-I", os.path.join(DXVK_INCLUDE, "windows"),
                    "-I", os.path.join(DXVK_INCLUDE, "directx"), "-I", os.path.join(SYSROOT, "usr", "include", "SDL2"),
                    "-I", os.path.join(VKD3D_SRC, "include"), "-I", os.path.join(REPO, "third_party", "vulkan-headers", "include"),
                    "-I", GEN, "-I", dragoon.include()]
RUNTIME_LENIENT = ["-Wno-error=incompatible-pointer-types", "-Wno-error=int-conversion",
                   "-Wno-error=implicit-function-declaration", "-Wno-error=incompatible-function-pointer-types",
                   "-Wno-error=implicit-int", "-Wno-unknown-warning-option"]
RUNTIME_DEFINES = ["-D_GNU_SOURCE", "-D_REENTRANT", "-DSSBU_HAVE_OPUS", "-DSSBU_HAVE_VPX", "-DSSBU_HAVE_SDL2",
                   "-DSSBU_HAVE_VULKAN", "-DSSBU_HAVE_VKD3D", "-DSSBU_DRAGOON"] + RUNTIME_LENIENT
DRAGOON_DIR = dragoon.folder()
DRAGOON_NOTE = os.path.join(OUT, dragoon.NOTE)

ESTIMATES = {}
RUNTIME_PER_BYTE = 1e-5
LINK = 10.0
INFOS = {}
STEPS = None
KEYS = {}


def needs(obj, *srcs):
    return not os.path.exists(obj) or os.path.getmtime(obj) < max(os.path.getmtime(s) for s in srcs)


def stale(record, job, inputs, headers, why):
    src, obj, opt = job[:3]
    flags = job[3] if len(job) > 3 else []

    def key(level, header):
        command = compile_command(src, obj, level, flags, header=ladder.header_name(obj) if header else None)
        return record.entry(inputs, ladder.key_command(command, header), objcache.compiler_id(CLANG), headers)

    def key_for(step):
        return ladder.ladder_entry(key(step.level, step.header), step, 0)
    entry = key(opt, None)
    reason = record.check(obj, entry)
    if reason:
        KEYS[obj] = (record, entry, key_for)
        why[reason] += 1
    return reason is not None


def hle_names():
    names = set()
    for n in os.listdir(RUNTIME):
        if n.endswith(".c"):
            with open(os.path.join(RUNTIME, n), encoding="utf-8") as f:
                names |= set(re.findall(r"^HLE\((\w+)\)", f.read(), re.M))
    return sorted(names)


def write_if_changed(path, text):
    if os.path.exists(path) and open(path, encoding="utf-8").read() == text:
        return False
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    return True


def overlay_font():
    os.makedirs(GEN, exist_ok=True)
    header = os.path.join(GEN, "overlay_font.h")
    tool_src = os.path.join(REPO, "tools", "linux", "make_overlay_font.py" if HOST_LINUX else "make_overlay_font.c")
    if not needs(header, tool_src, os.path.join(REPO, "runtime", "ui_catalog.generated.h")):
        return True
    if HOST_LINUX:
        r = subprocess.run([sys.executable, tool_src, header], capture_output=True, text=True)
        print((r.stdout + r.stderr).strip())
        if r.returncode:
            print("could not draw the overlay font: the overlay (F1, F2) shows no text")
            with open(header, "w", newline="\n") as f:
                from localization import font_layout
                fw, fh, cols, rows, _ = font_layout()
                f.write("static const unsigned char overlay_font[%d] = {0};\n" % (fw * fh * cols * rows))
        return True
    exe = os.path.join(GEN, "make_overlay_font.exe")
    code, out = run([os.path.join(LLVM, "clang-cl.exe"), "/nologo", "/O1", "-w", "-fuse-ld=lld", tool_src, "/Fe" + exe, "/link", "gdi32.lib", "user32.lib"])
    if code or subprocess.run([exe, header]).returncode:
        print("could not make the overlay font:\n" + out)
        return False
    return True


def runtime_sources():
    sources = [os.path.join(RUNTIME, n) for n in sorted(os.listdir(RUNTIME))
               if re.fullmatch(r"(host|kernel|gpu\w*|hle\w*|ipc\w*|net\w*|one_cache|debug_watchdog|debug_perf_session)\.c", n)]
    sources += [os.path.join(RUNTIME, "linux", n) for n in sorted(os.listdir(os.path.join(RUNTIME, "linux")))
                if n.endswith((".c", ".cpp"))]
    sources += [os.path.join(RUNTIME, n) for n in dragoon.SOURCES]
    decode = os.path.join(os.path.dirname(RUNTIME), "ssbu-recomp", "runtime", "tex_decode.c")
    if os.path.isfile(decode):
        sources.append(decode)
    return sources


def runtime_jobs():
    os.makedirs(GEN, exist_ok=True)
    rt_out = os.path.join(OUT, "rt")
    font = os.path.join(GEN, "overlay_font.h")
    headers = objcache.digest_files([os.path.join(RUNTIME, n) for n in os.listdir(RUNTIME) if n.endswith(".h")]
                                    + [os.path.join(RUNTIME, "linux", "include", "windows.h")]
                                    + ([font] if os.path.exists(font) else []))
    record, why = objcache.Record(rt_out), Counter()
    sources = runtime_sources()
    jobs = []

    def want(job):
        if stale(record, job, [job[0]], headers, why):
            jobs.append(job)

    for src in sources:
        want((src, os.path.join(rt_out, os.path.basename(src).rsplit(".", 1)[0] + ".o"), "-O2", RUNTIME_INCLUDES + RUNTIME_DEFINES))
    want((os.path.join(RUNTIME, "cpu_check.c"), os.path.join(rt_out, "cpu_check.o"), "-O2", ["baseline"]))
    names = hle_names()
    table = os.path.join(GEN, "hle_table.c")
    write_if_changed(table, '#include "host.h"\n\n' + "".join(f"GuestFn hle_{n};\n" for n in names)
                     + "const HleEntry hle_table[] = {\n" + "".join(f'    {{"{n}", hle_{n}}},\n' for n in names)
                     + f"    {{0, 0}}\n}};\nconst u32 hle_count = {len(names)};\n")
    want((table, os.path.join(rt_out, "hle_table.o"), "-O1", RUNTIME_INCLUDES + RUNTIME_DEFINES))
    for name in ("wrap_missing.o", "nro_table.o"):
        if os.path.exists(os.path.join(rt_out, name)):
            os.remove(os.path.join(rt_out, name))
    for name, text in ((dragoon.FUNCS, dragoon.funcs_text(RUNTIME)), (dragoon.RUNTIME, dragoon.runtime_text(RUNTIME))):
        src = os.path.join(GEN, name)
        write_if_changed(src, text)
        want((src, os.path.join(rt_out, name[:-2] + ".o"), "-O1", RUNTIME_INCLUDES + RUNTIME_DEFINES))
    record.save()
    if objcache.summary(why):
        print(f"runtime: {objcache.summary(why)}")
    return jobs


def in_order(jobs):
    return sorted(jobs, key=lambda job: os.path.getsize(job[0]), reverse=True)


def forget(jobs):
    records = {}
    for job in jobs:
        records.setdefault(KEYS[job[1]][0], []).append(job[1])
    for record, objs in records.items():
        record.forget(objs)
    for job in jobs:
        if os.path.exists(job[1]):
            os.remove(job[1])


def new_ladder():
    return ladder.Ladder(progress.clang_cost, "clang", popen=wrapped([])[1], memory=ladder.memory_setting())


def compile_all(jobs, what, shown=None):
    if not jobs:
        print(f"{what}: up to date")
        return True
    t0 = time.time()
    jobs = in_order(jobs)
    forget(jobs)
    for job in jobs:
        os.makedirs(os.path.dirname(job[1]), exist_ok=True)
    if shown:
        shown.begin("compile", what, [(job[0], estimate(job)) for job in jobs])
    done, lock = [0], threading.Lock()

    def finished(job, seconds):
        if shown:
            shown.finished(job, seconds)
        with lock:
            done[0] += 1
            if done[0] % 64 == 0 or done[0] == len(jobs):
                print(f"{what}: {done[0]}/{len(jobs)} compiled, {time.time() - t0:,.0f}s", flush=True)

    def compiled(job, _level, step=None):
        record, key, key_for = KEYS[job[1]]
        record.compiled(job[1], key if step is None else key_for(step))

    def argv(job, level, header):
        return wrapped(compile_command(job[0], job[1], level, job[3] if len(job) > 3 else [], header=header))[0]

    steps = STEPS or new_ladder()
    failures = steps.compile(jobs, JOBS, argv, INFOS, shown, None, finished, compiled, None)
    if shown:
        shown.end("compile", what)
    for src, err in failures[:8]:
        print(f"FAILED {src}:\n{err[:3000]}")
    if STEPS is None:
        steps.end(OUT)
    return not failures


def estimate(job):
    if job[0] not in ESTIMATES:
        ESTIMATES[job[0]] = RUNTIME_PER_BYTE * os.path.getsize(job[0])
    return ESTIMATES[job[0]]


def codec_lib(name):
    if FOR_OTHERS:
        return os.path.join(SYSROOT, "usr", "lib", "x86_64-linux-gnu", f"lib{name}.a")
    r = subprocess.run([CLANG, f"-print-file-name=lib{name}.a"], capture_output=True, text=True)
    path = r.stdout.strip()
    return path if os.path.isabs(path) and os.path.isfile(path) else f"-l{name}"


def dxvk_libs():
    for so in ("libdxvk_d3d11.so", "libdxvk_dxgi.so"):
        target = os.path.join(DXVK_LIBS, so + ".0")
        if not os.path.exists(target):
            real = [n for n in os.listdir(DXVK_LIBS) if n.startswith(so + ".0.")]
            if not real:
                raise SystemExit(f"{so}: not in {DXVK_LIBS}")
            with open(os.path.join(DXVK_LIBS, real[0]), "rb") as a, open(target, "wb") as b:
                b.write(a.read())


def link():
    rt_out = os.path.join(OUT, "rt")
    objs = sorted(os.path.join(rt_out, n) for n in os.listdir(rt_out) if n.endswith(".o"))
    exe = os.path.join(OUT, "ssbu")
    rsp = exe + ".rsp"
    extra = [dragoon.library(os.path.join(OUT, "dragoon"))]
    with open(rsp, "w") as f:
        f.write("\n".join('"%s"' % o.replace("\\", "/") for o in objs))
    t0 = time.time()
    code, out = run([CLANG, *TARGET, "-fuse-ld=lld", "-no-pie", "@" + rsp, *extra, "-o", exe,
                     os.path.join(VKD3D_BUILD, "linux", "libvkd3d-shader.a"), codec_lib("opus"), codec_lib("vpx"),
                     "-L" + DXVK_LIBS, "-l:libdxvk_d3d11.so.0", "-l:libdxvk_dxgi.so.0", "-l:libSDL2-2.0.so.0",
                     "-lstdc++", "-lm", "-lpthread", "-ldl", "-lrt",
                     "-Wl,--disable-new-dtags", "-Wl,-rpath,$ORIGIN/lib", "-Wl,--allow-shlib-undefined", "-Wl,-z,noexecstack", "-Wl,--build-id",
                     "-Wl,-Map=" + exe + ".map"])
    if code:
        errors = [l for l in out.splitlines() if "error" in l.lower()] or out.splitlines()
        print("link failed\n" + "\n".join(errors)[:6000])
        return False
    isa.record(OUT, ISA, ISA_TOLD)
    syms = subprocess.run([LLVM_NM, "-n", "--defined-only", exe], capture_output=True, text=True)
    with open(os.path.join(OUT, "ssbu.syms"), "w", newline="\n") as f:
        f.write(syms.stdout)
    if HOST_LINUX:
        for so in ("libdxvk_d3d11.so.0", "libdxvk_dxgi.so.0"):
            src, dst = os.path.join(DXVK_LIBS, so), os.path.join(OUT, "lib", so)
            if not os.path.exists(dst) or os.path.getsize(dst) != os.path.getsize(src):
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                shutil.copy2(src, dst)
        import build_commit
        build_commit.record(exe)
        import glslang_lib
        glslang_lib.ensure(os.path.join(OUT, glslang_lib.SO_NAME))
    dragoon.write_note(DRAGOON_NOTE)
    print(f"linked {len(objs)} objects into {exe} ({os.path.getsize(exe) / 1048576:,.0f} MB) in {time.time() - t0:,.0f}s")
    return True


def link_only():
    stale_jobs = runtime_jobs()
    if stale_jobs:
        built = isa.built_for(OUT)
        print(f"--link-only: {len(stale_jobs)} object{'s' if len(stale_jobs) != 1 else ''} not compiled for this build"
              + (f" (the folder is built for {built}, this build is for {ISA})" if built != ISA else "")
              + ": build without --link-only")
        return False
    return link()


def main():
    global STEPS
    ladder.settings()
    os.makedirs(OUT, exist_ok=True)
    if not os.path.exists(os.path.join(VKD3D_BUILD, "linux", "libvkd3d-shader.a")):
        raise SystemExit("vkd3d-shader is not built: run tools/linux/build_vkd3d.py linux")
    vkd3d = isa.recorded(os.path.join(VKD3D_BUILD, "linux"))
    if not vkd3d or vkd3d[0] != ISA:
        raise SystemExit(f"vkd3d-shader is built for {vkd3d[0] if vkd3d else 'an older version'}, the game for {ISA}: "
                         "run tools/linux/build_vkd3d.py linux")
    print(f"instruction set: {ISA} ({ISA_WHY})")
    dxvk_libs()
    if not os.path.isdir(DRAGOON_DIR):
        raise SystemExit(f"no Dragoon in {DRAGOON_DIR} (SSBU_DRAGOON_DIR names another place)")
    print(f"game tree: {PORT}")
    if "--link-only" in sys.argv:
        return link_only()
    if not overlay_font():
        return False
    runtime_only = "--runtime-only" in sys.argv
    rt = in_order(runtime_jobs())
    shown = progress.Build(JOBS, link=None if runtime_only else LINK)
    shown.module("runtime", 0, [(job[0], estimate(job)) for job in rt])
    STEPS = new_ladder()
    with progress.Line(shown.status, title="building ssbu"):
        try:
            if not compile_all(rt, "runtime", shown):
                return False
            if runtime_only:
                return True
        finally:
            STEPS.end(OUT)
        shown.begin("link")
        ok = link()
        shown.end("link")
        return ok


if __name__ == "__main__":
    sys.exit(0 if main() else 1)
