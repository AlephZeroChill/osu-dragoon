#!/usr/bin/env python3
"""Where the runtime writes guest memory without a mark (runtime/rt_marks.h): a line for each place.

usage: guest_writes.py [--windows]

P and G2H give pointers that can only be read. An assignment through one doesn't compile, but to pass one on to something that
writes, such as memcpy, is only a warning, and the build has those off. Here it is an error, and nothing is built. A cast hides
it, so nothing in the runtime casts them. --windows: the sources of the Windows program, with its compiler."""
import concurrent.futures
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
RUNTIME = os.path.join(ROOT, "runtime")
CHECK = ["-fsyntax-only", "-Wno-everything", "-Werror=incompatible-pointer-types-discards-qualifiers", "-ferror-limit=0", "-fno-caret-diagnostics"]


def commands(windows):
    """each source, and what compiles it in a build with Dragoon"""
    sys.path[:0] = [os.path.join(ROOT, "tools"), os.path.join(ROOT, "tools", "linux")]
    import dragoon
    if windows:
        import cc
        flags = [*cc.CFLAGS, "/DSSBU_DRAGOON", "/I", dragoon.include()]
        names = [n for n in os.listdir(RUNTIME) if re.fullmatch(r"(host|kernel|gpu\w*|hle\w*|ipc\w*|debug\w*|net\w*)\.c", n)]
        return [(n, cc.compile_command(os.path.join(RUNTIME, n), "nul", "/Od", flags)) for n in [*sorted(names), *dragoon.SOURCES]]
    sys.argv[1:] = ["--dragoon"]   # (build_linux.py reads it when it is imported)
    import build_linux
    import toolchain
    flags = build_linux.RUNTIME_INCLUDES + build_linux.RUNTIME_DEFINES
    return [(s, toolchain.compile_command(s, os.devnull, "-O0", flags, [])) for s in build_linux.runtime_sources()]


def places(command):
    kept = [x for x in command if x not in ("-c", "/c", "-w") and not x.startswith("/Fo")]
    r = subprocess.run(kept + CHECK, capture_output=True, text=True, errors="replace")
    found = [line.strip().replace(ROOT + os.sep, "") for line in r.stderr.splitlines() if re.search(r"\berror: ", line)]
    return found or (["failed: " + r.stderr[-300:]] if r.returncode else [])


def main():
    jobs = [c for n, c in commands("--windows" in sys.argv[1:]) if str(n).endswith(".c")]
    with concurrent.futures.ThreadPoolExecutor(os.cpu_count()) as pool:
        found = sorted({p for some in pool.map(places, jobs) for p in some})
    print("\n".join([*found, f"{len(jobs)} sources, {len(found)} places"]))
    return bool(found)


if __name__ == "__main__":
    sys.exit(main())
