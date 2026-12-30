#!/usr/bin/env python3
"""OpenSmash as one file for players: an AppImage with the finished program (Dragoon), the launcher and a
Python of its own. Nothing is compiled or installed on the player's PC, and no game data is in it.

Usage: ready_made.py [--commit <commit>] [--icons <zip>] [--out <dir>]      (default: HEAD, dist-linux)

It is made from commits, not from the files as they are here: OpenSmash's source and Dragoon's (its HEAD, in
third_party/dragoon) are taken out of git into <out>/ready-made/OpenSmash and built there, against Ubuntu
22.04's libraries, so that it runs on that and anything newer. That folder, source included, is what the
AppImage holds; tools/linux/appimage_start.py puts it on the player's disk.

Needs what docs/LINUX.md and docs/DRAGOON.md name for a build, the .NET 8 SDK, podman (or Docker) for SDL, and
mksquashfs (squashfs-tools; MKSQUASHFS names another one). The other parts are downloaded once into deps/linux-toolchain
and checked. A package with this PC's folders or user name anywhere in it is not finished.

--icons takes the fighters' pictures for the launcher, a zip that tools/release/fighter_icons.py has made. Without it the
launcher downloads them, and draws initials where it cannot."""
import argparse
import glob
import hashlib
import importlib.util
import json
import os
import shutil
import struct
import subprocess
import sys
import tarfile
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
os.environ["SSBU_LINUX_SYSROOT"] = "1"
sys.path[:0] = [HERE, os.path.join(REPO, "tools")]
import appimage_start  # noqa: E402
import dragoon  # noqa: E402
import install_linux as parts  # noqa: E402
import this_pc  # noqa: E402
import toolchain as T  # noqa: E402

UBUNTU = "http://archive.ubuntu.com/ubuntu/pool/"
SYSROOT = [   # (22.04 as released: these files stay where they are)
    ("main/g/glibc/libc6_2.35-0ubuntu3_amd64.deb", "ea9a27e0ebdd0cfc9c750d94f8074f3a35d1f97dcc77ae04c370fb498a6b6db2"),
    ("main/g/glibc/libc6-dev_2.35-0ubuntu3_amd64.deb", "cc37cab5c60bcfe4bbf289a8002f369949a41ed46e8b51a0503a001099370c56"),
    ("main/l/linux/linux-libc-dev_5.15.0-25.25_amd64.deb", "1b2a93020593c9e94a25f750ce442da5a6e8ff48a20f52cec92dfc3fa35336d8"),
    ("main/g/gcc-12/libgcc-s1_12-20220319-1ubuntu1_amd64.deb", "c9a93721431be07557c810d7e1b24c3b3c51f398334ded104362a68a415b9e61"),
    ("main/g/gcc-11/libgcc-11-dev_11.2.0-19ubuntu1_amd64.deb", "adae5a301c7899c1bce8ae26b5423716a47e516df25c09d6d536607bc34853bc"),
    ("main/g/gcc-12/libstdc++6_12-20220319-1ubuntu1_amd64.deb", "035cfe195ddf3a091abbc0c323285772ccbdbb2fb75279e44a0915748b4e5726"),
    ("main/g/gcc-11/libstdc++-11-dev_11.2.0-19ubuntu1_amd64.deb", "9bf057085dbce0f9b06157df34ca55819d8f5c0262cd7de1eac7515b5138a8a2"),
    ("main/libs/libsdl2/libsdl2-2.0-0_2.0.20+dfsg-2build1_amd64.deb", "22d82568b5f3d90b45a8dbc24b7638917e0dd2e1674c7cda64910aa0c794a14a"),
    ("universe/libs/libsdl2/libsdl2-dev_2.0.20+dfsg-2build1_amd64.deb", "aa75047c41e3e53638930dd13d73b4dc2315cdca576b0974a9fb36ff5391fb7d"),
    ("main/o/opus/libopus-dev_1.3.1-0.1build2_amd64.deb", "876ced5f44649a7261d92b470087640f8a3f453aec3af0a7539ca35ca6ff72b8"),
    ("main/libv/libvpx/libvpx-dev_1.11.0-2ubuntu2_amd64.deb", "3243face62ddcb724f9ac54c671dc26cac59fc4c5170e25e33e56c868ad39eab"),
]
PYTHON = ("https://github.com/astral-sh/python-build-standalone/releases/download/20261215/"
          "cpython-3.14.11%2B20261215-x86_64-unknown-linux-gnu-install_only_stripped.tar.gz",
          "af8720bd1e0d71d84f3da6cbf0d8ac93fc1bc381e868f173c880a3f134bd0b19")   # (its packages: ready_made.txt)
# SDL from its own source. The builds others give away leave out libusb, and without that SDL does not see Nintendo's
# GameCube adapter. sdl2-compat is SDL 2's interface to SDL 3, as newer distributions have it.
SDL = [("https://github.com/libsdl-org/SDL/releases/download/release-3.4.22/SDL3-3.4.22.tar.gz",
        "60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427"),
       ("https://github.com/libsdl-org/sdl2-compat/releases/download/release-2.32.76/sdl2-compat-2.32.76.tar.gz",
        "36494b2094f0db24abdc8881c00ac584dc2e2b610d32cb2ffcd6aeac61eea936")]
SDL_FILES = ("libSDL2-2.0.so.0", "libSDL3.so.0")
SDL_SYSTEM = "docker.io/library/ubuntu:22.04"   # (built in a container of it, with its headers: runs on it and on anything newer)
SDL_BUILD = r"""set -eu
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq --no-install-recommends gcc g++ cmake ninja-build pkg-config \
  libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxss-dev libxtst-dev libxfixes-dev libwayland-dev \
  libdecor-0-dev libxkbcommon-dev libgl-dev libegl-dev libgles-dev libgbm-dev libdrm-dev libasound2-dev libpulse-dev \
  libpipewire-0.3-dev libdbus-1-dev libudev-dev libusb-1.0-0-dev libibus-1.0-dev >/dev/null
mkdir /src && cd /src
for archive in /in/SDL3-*.tar.gz /in/sdl2-compat-*.tar.gz; do tar -xf "$archive"; done
cmake -S SDL3-* -B sdl3 -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/opt/sdl3 -DCMAKE_INSTALL_LIBDIR=lib \
  -DSDL_STATIC=OFF -DSDL_TESTS=OFF -DSDL_TEST_LIBRARY=OFF -DSDL_EXAMPLES=OFF -DSDL_HIDAPI_LIBUSB=ON -DSDL_HIDAPI_LIBUSB_SHARED=ON
cmake --build sdl3 && cmake --install sdl3 >/dev/null
cmake -S sdl2-compat-* -B sdl2 -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=/opt/sdl3 -DSDL2COMPAT_TESTS=OFF \
  -DCMAKE_BUILD_WITH_INSTALL_RPATH=ON '-DCMAKE_INSTALL_RPATH=$ORIGIN' -DCMAKE_SHARED_LINKER_FLAGS=-Wl,--disable-new-dtags
cmake --build sdl2
for name in libSDL2-2.0.so.0 libSDL3.so.0; do
  cp -L "$(find sdl2 /opt/sdl3/lib -name "$name" | head -n 1)" /out/ && strip --strip-unneeded "/out/$name"
done
"""
APPIMAGE = ("https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-x86_64",
            "2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d")
# Of Python, what no tool here uses
NOT_NEEDED = ["include", "share", "lib/pkgconfig", "lib/libpython3.so", "lib/libpython3.14.so*", "lib/tcl*", "lib/tk*", "lib/libtcl*",
              "lib/itcl*", "lib/thread*", "bin/idle*", "bin/pip*", "bin/py7zr", "bin/pydoc*", "bin/*-config",
              "lib/python3.14/**/__pycache__", *(f"lib/python3.14/{n}" for n in ("ensurepip", "idlelib", "pydoc_data", "test", "tkinter", "turtledemo", "config-*",
                                                "lib-dynload/_tkinter*", "site-packages/pip*"))]
# Build-only paths pruned from the unpacked runtime folder (complete source stays in source.tar.zst in the AppImage),
# with the installers, which build the game: here the launcher does the setup
BUILD_ONLY = [
    "ssbu-recomp", "tests", "OpenSmash.Avalonia", "OpenSmash.Launcher", "OpenSmash.Core", ".github",
    "third_party/dragoon", "third_party/opus", "third_party/libvpx", "third_party/enet", "third_party/vulkan-headers",
    "Build Launcher Linux.sh", "recomplauncher.json", "install-opensmash.sh", "install-windowsmash.sh",
    "tools/dev", "tools/mac", "tools/coverage", "tools/release", "tools/spirv_tools",
    "media/metal_first.txt", "media/metal_pipelines.more",   # (Mac)
]
OTHER_SYSTEMS = (".bat", ".cmd", ".command", ".ps1")
GLIBC = (2, 35)
DRAGOON = os.path.join("third_party", "dragoon")   # (its source, in the package)
DESKTOP = """[Desktop Entry]
Type=Application
Name=OpenSmash
GenericName=Super Smash Bros. Ultimate
Comment=Play Super Smash Bros. Ultimate from your own copy
Exec=AppRun
Icon=opensmash
Categories=Game;
"""
APPRUN = """#!/bin/sh
here="$(dirname "$(readlink -f "$0")")/opensmash"
exec "$here/deps/venv/bin/python" -B "$here/tools/linux/appimage_start.py" "$@"
"""


def fetch(url, sha256):
    path = os.path.join(T.TOOLCHAIN, "downloads", url.rsplit("/", 1)[1].replace("%2B", "+"))
    if not os.path.isfile(path) or digest(path) != sha256:
        parts.download(url, path, os.path.basename(path), sha256)
    return path


def digest(path):
    with open(path, "rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def run(command, cwd=None, **env):
    print("+ " + " ".join(os.path.relpath(c, REPO) if c.startswith(REPO + os.sep) else c for c in command), flush=True)
    if subprocess.run(command, cwd=cwd, env={**os.environ, **env}).returncode:
        raise SystemExit("The package was not made (see above).")


def make_sysroot():
    """Ubuntu 22.04's libraries and headers, in the toolchain's sysroot/."""
    note, wanted = os.path.join(T.SYSROOT, "packages.txt"), "".join(f"{sha} {path}\n" for path, sha in SYSROOT)
    if parts.read_text(note) == wanted:
        return
    shutil.rmtree(T.SYSROOT, ignore_errors=True)
    os.makedirs(T.SYSROOT)
    for path, sha in SYSROOT:   # (a .deb is an ar archive with the files in data.tar.zst)
        unpacked = subprocess.run([T.LLVM_AR, "p", fetch(UBUNTU + path, sha), "data.tar.zst"], check=True, stdout=subprocess.PIPE)
        subprocess.run(["tar", "--zstd", "-xf", "-", "-C", T.SYSROOT], check=True, input=unpacked.stdout)
    for path in files_of(T.SYSROOT):   # (a link to /lib/... means the sysroot's)
        link = os.path.join(T.SYSROOT, path)
        if os.path.islink(link) and os.readlink(link).startswith("/"):
            to = os.path.relpath(T.SYSROOT + os.readlink(link), os.path.dirname(link))
            os.remove(link)
            os.symlink(to, link)
    with open(note, "w") as f:
        f.write(wanted)


def make_sdl():
    """SDL's two libraries for the package (SDL_BUILD), in a folder of the toolchain."""
    out, wanted = os.path.join(T.TOOLCHAIN, "sdl"), hashlib.sha256(repr((SDL, SDL_SYSTEM, SDL_BUILD)).encode()).hexdigest()
    if parts.read_text(os.path.join(out, "made.txt")) == wanted:
        return out
    downloads = os.path.dirname([fetch(*one) for one in SDL][0])
    container = shutil.which("podman") or shutil.which("docker")
    if not container:
        raise SystemExit("SDL is built in a container: install podman.")
    shutil.rmtree(out, ignore_errors=True)
    os.makedirs(out)
    mounts = [f"--volume={folder}:{there}" for folder, there in ((downloads, "/in:ro"), (out, "/out"))]
    run([container, "run", "--rm", "--security-opt", "label=disable", *mounts, SDL_SYSTEM, "bash", "-c", SDL_BUILD])
    with open(os.path.join(out, SDL_FILES[1]), "rb") as f:
        if b"libusb-1.0.so" not in f.read():
            raise SystemExit("This SDL was built without libusb: no GameCube adapter would work with it.")
    with open(os.path.join(out, "made.txt"), "w") as f:
        f.write(wanted)
    return out


def git(folder, *arguments):
    return subprocess.run(["git", "-C", folder, *arguments], check=True, stdout=subprocess.PIPE, text=True).stdout.strip()


def take_out(folder, commit, to):
    """A commit's files, without its history."""
    os.makedirs(to)
    archive = subprocess.Popen(["git", "-C", folder, "archive", "--format=tar", commit], stdout=subprocess.PIPE)
    subprocess.run(["tar", "-xf", "-", "-C", to], check=True, stdin=archive.stdout)
    if archive.wait():
        raise SystemExit(f"{commit} could not be taken out of {folder}")


def build_program(tree, work, env, commit=None, tag=None, repo=None):
    """The program and the shader tool in the tree, by its own tools."""
    tool, out = os.path.join(tree, "tools"), os.path.join(tree, "build-linux")
    made = os.path.join(work, "made")   # (build_linux.py's own folder: objects and notes that nobody needs)
    run([sys.executable, os.path.join(tool, "linux", "build_vkd3d.py"), "linux"], **env)
    run([sys.executable, os.path.join(tool, "linux", "build_linux.py"), "--dragoon", "--port", tree, "--out", made], **env)
    os.makedirs(os.path.join(out, "lib"))
    for name in ("ssbu", "ssbu.syms", "isa.txt", "lib/libdxvk_d3d11.so.0", "lib/libdxvk_dxgi.so.0"):
        shutil.copy2(os.path.join(made, name), os.path.join(out, name))
    run([sys.executable, "-c", "import sys, shader_aot; shader_aot.build_tool(sys.argv[1])", os.path.join(out, "shaderaot")], cwd=tool, **env)
    with open(os.path.join(out, dragoon.NOTE), "w") as f:   # (its folder here has no git to ask)
        f.write(f"Dragoon {git(dragoon.folder(), 'rev-parse', '--short', 'HEAD')}\n")
    dragoon.write_shipped(out, os.path.join(tree, "runtime"), commit=commit, tag=tag, repo=repo)


def build_launcher(tree, work, env):
    out = os.path.join(work, "launcher")
    run([sys.executable, os.path.join(tree, "tools", "publish_avalonia.py"), "--rid", "linux-x64", "--output-root", out], **env)
    shutil.copy2(os.path.join(out, "linux-x64", "OpenSmash.Avalonia"), os.path.join(tree, "OpenSmash-Launcher"))
    for part in ("OpenSmash.Avalonia", "OpenSmash.Core"):
        for folder in ("bin", "obj"):
            shutil.rmtree(os.path.join(tree, part, folder), ignore_errors=True)


def build(tree, work, commit=None, tag=None, repo=None):
    env = {"SSBU_LINUX_TOOLCHAIN": T.TOOLCHAIN, "SSBU_DRAGOON_DIR": os.path.join(tree, DRAGOON), "SSBU_ISA": "avx2",
           "GIT_CEILING_DIRECTORIES": work, "PYTHONDONTWRITEBYTECODE": "1"}
    with ThreadPoolExecutor() as pool:
        jobs = [pool.submit(build_program, tree, work, env, commit, tag, repo),
                pool.submit(build_launcher, tree, work, env)]
        for one in jobs:
            one.result()


def add_parts(tree):
    """SDL beside the program, and Python with its packages where every script here looks for it."""
    built = make_sdl()
    for name in SDL_FILES:
        shutil.copy2(os.path.join(built, name), os.path.join(tree, "build-linux", "lib", name))
    for url, sha in SDL:
        with tarfile.open(fetch(url, sha)) as t:
            licences(tree, os.path.basename(url).rsplit("-", 1)[0], {"LICENSE.txt": t.extractfile(next(m for m in t if m.name.count("/") == 1 and m.name.endswith("/LICENSE.txt"))).read()})
    python = os.path.join(tree, "deps", "venv")
    parts.extract_part(fetch(*PYTHON), python, "python/")   # (its licence is lib/python3.14/LICENSE.txt, its packages' in their .dist-info)
    run([os.path.join(python, "bin", "python"), "-IB", "-m", "pip", "install", "--quiet", "--disable-pip-version-check", "--no-compile",
         "--only-binary", ":all:", "--require-hashes", "-r", os.path.join(HERE, "ready_made.txt")])
    for pattern in NOT_NEEDED:
        for path in glob.glob(os.path.join(python, pattern), recursive=True):
            shutil.rmtree(path) if os.path.isdir(path) and not os.path.islink(path) else os.remove(path)


def add_icons(tree, icons):
    """The fighters' pictures beside the launcher (OpenSmash.Core/Fighters.cs looks there first)."""
    spec = importlib.util.spec_from_file_location("fighter_icons", os.path.join(REPO, "tools", "release", "fighter_icons.py"))
    pack = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(pack)
    with open(icons, "rb") as f:
        data = pack.pack(pack.icons_of(f.read()))   # (checked and written anew, with who drew them)
    with open(os.path.join(tree, pack.NAME), "wb") as f:
        f.write(data)


def licences(tree, part, texts):
    if not texts:
        raise SystemExit(f"no licence found for {part}")
    folder = os.path.join(tree, "notices", "licences", part)
    os.makedirs(folder, exist_ok=True)
    for name, text in texts.items():
        with open(os.path.join(folder, name), "wb") as f:
            f.write(text)


def add_licences(tree):
    """The licences of what is linked into the program or lies beside it, and is not in the source."""
    for part, archive, wanted in (("DXVK", "dxvk-3.1.1-src.tar.gz", ("LICENSE",)),
                                  ("vkd3d", "vkd3d-2.1.tar.xz", ("COPYING", "LICENSE", "AUTHORS"))):
        with tarfile.open(os.path.join(T.TOOLCHAIN, "downloads", archive)) as t:
            licences(tree, part, {os.path.basename(m.name): t.extractfile(m).read() for m in t
                                  if m.isfile() and m.name.count("/") == 1 and os.path.basename(m.name) in wanted})
    for part, name in (("opus", "libopus-dev"), ("libvpx", "libvpx-dev"), ("libgcc", "libgcc-11-dev")):
        path = os.path.join(T.SYSROOT, "usr", "share", "doc", name, "copyright")
        if not os.path.exists(path):   # (a link to the package it belongs to)
            path = os.path.join(T.SYSROOT, "usr", "share", "doc", "gcc-12-base", "copyright")
        if os.path.exists(path):
            with open(path, "rb") as f:
                licences(tree, part, {"copyright": f.read()})
    data = json.loads(subprocess.run(["cargo", "metadata", "--format-version", "1", "--locked", "--filter-platform", "x86_64-unknown-linux-gnu"],
                                     cwd=os.path.join(tree, DRAGOON), check=True, stdout=subprocess.PIPE).stdout)
    packages, needs = {p["id"]: p for p in data["packages"]}, {n["id"]: n for n in data["resolve"]["nodes"]}
    todo, seen = [i for i, p in packages.items() if p["name"] == "dragoon-capi"], set()
    while todo:
        one = todo.pop()
        if one not in seen:
            seen.add(one)
            todo += [d["pkg"] for d in needs[one]["deps"] if any(k["kind"] is None for k in d["dep_kinds"])]
    for package in (packages[i] for i in seen if packages[i]["source"]):
        folder = os.path.dirname(package["manifest_path"])
        texts = {}
        for name in os.listdir(folder):
            if name.upper().startswith(("LICENSE", "LICENCE", "COPYING", "COPYRIGHT", "NOTICE")) and os.path.isfile(os.path.join(folder, name)):
                with open(os.path.join(folder, name), "rb") as f:
                    texts[name] = f.read()
        licences(tree, f"{package['name']}-{package['version']}", texts or {"LICENSE": package["license"].encode()})


def archive_source(tree, out):
    """Complete source of OpenSmash and Dragoon as one archive inside the AppImage (not unpacked on start)."""
    # (without the files' owner: this PC's user name)
    run(["tar", "--zstd", "--owner=0", "--group=0", "--numeric-owner", "-cf", out, "-C", os.path.dirname(tree), os.path.basename(tree)])
    if this_pc.in_file(out):
        raise SystemExit(f"{out} has this PC's user name or a folder of it in it")


def prune_runtime(tree):
    """Drop source/test/other-OS files that the finished Linux program never reads, so first start unpacks less."""
    for rel in BUILD_ONLY:
        path = os.path.join(tree, rel)
        if os.path.isdir(path) and not os.path.islink(path):
            shutil.rmtree(path)
        elif os.path.lexists(path):
            os.remove(path)
    for path in list(files_of(tree)):
        if path.endswith(OTHER_SYSTEMS) and not path.startswith("deps" + os.sep):
            os.remove(os.path.join(tree, path))
    docs = os.path.join(tree, "docs")
    if os.path.isdir(docs):
        for name in os.listdir(docs):
            if name == "assets":   # (docs/assets/opensmash.ico: the applications-menu icon)
                continue
            path = os.path.join(docs, name)
            shutil.rmtree(path) if os.path.isdir(path) and not os.path.islink(path) else os.remove(path)


def check(tree):
    """No folder or user name of this PC in any file, and no program that needs a newer system than Ubuntu 22.04."""
    found = []
    for path in files_of(tree):
        full = os.path.join(tree, path)
        if os.path.islink(full):
            continue
        with open(full, "rb") as f:
            data = f.read()
        found += [f"{place}: has a folder of this PC in it" for place in this_pc.places(data, path)]
        if REPO.encode() in data:   # (outside of the home folder, too)
            found.append(f"{path}: has this checkout's folder in it")
        if data.startswith(b"\x7fELF") and not path.startswith("deps/venv/"):
            versions = subprocess.run([os.path.join(T.LLVM, "llvm-readelf"), "--version-info", full], check=True, stdout=subprocess.PIPE, text=True).stdout
            needs = {tuple(map(int, w[6:].split("."))) for w in versions.split() if w.startswith("GLIBC_2.") and w[6:].replace(".", "").isdigit()}
            if needs and max(needs) > GLIBC:
                found.append(f"{path}: needs glibc {'.'.join(map(str, max(needs)))}")
    if found:
        raise SystemExit("The package was not made:\n  " + "\n  ".join(found))


def files_of(tree):
    for root, folders, names in os.walk(tree):
        links = [d for d in folders if os.path.islink(os.path.join(root, d))]
        for name in sorted(names + links):
            yield os.path.relpath(os.path.join(root, name), tree)


def write_list(tree):
    """What the player's folder is compared with (appimage_start.py)."""
    shutil.copy2(os.path.join(tree, appimage_start.LOBBY), os.path.join(tree, appimage_start.LOBBY_AS_IT_CAME))
    lines = []
    for path in sorted(files_of(tree)):
        full = os.path.join(tree, path)
        lines.append(f"link:{os.readlink(full)} - {path}\n" if os.path.islink(full)
                     else f"{digest(full)} {os.stat(full).st_mode & 0o777:o} {path}\n")
    with open(os.path.join(tree, appimage_start.FILES), "w", encoding="utf-8", newline="\n") as f:
        f.writelines(lines)


def picture(tree):
    """The biggest PNG picture of the icon."""
    with open(os.path.join(tree, "media", "opensmash.ico"), "rb") as f:
        data = f.read()
    entries = [struct.unpack_from("<BBBBHHII", data, 6 + 16 * i) for i in range(struct.unpack_from("<H", data, 4)[0])]
    return max((data[e[7]:e[7] + e[6]] for e in entries if data.startswith(b"\x89PNG", e[7])), key=len)


def write_appimage(folder, out):
    files = os.path.join(os.path.dirname(folder), "files.squashfs")
    if os.path.exists(files):
        os.remove(files)
    run([os.environ.get("MKSQUASHFS") or "mksquashfs", folder, files, "-root-owned", "-noappend", "-comp", "zstd",
         "-Xcompression-level", "19", "-b", "1M", "-quiet", "-no-progress"])
    with open(out + ".partial", "wb") as f:
        for part in (fetch(*APPIMAGE), files):
            with open(part, "rb") as p:
                shutil.copyfileobj(p, f)
    os.chmod(out + ".partial", 0o755)
    os.replace(out + ".partial", out)
    sha = digest(out)
    with open(out + ".sha256", "w", encoding="utf-8", newline="\n") as f:
        f.write(f"{sha}  {os.path.basename(out)}\n")
    print(f"{out}: {os.path.getsize(out) / 2**20:.0f} MB (sha256 {sha})")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--commit", default="HEAD")
    parser.add_argument("--tag", help="release tag recorded in shipped.txt for binary self-updates (default: exact git tag on --commit, if any)")
    parser.add_argument("--repo", default="AlephZeroChill/osu-dragoon", help="GitHub owner/repo checked for binary releases")
    parser.add_argument("--icons", help="the fighters' pictures (tools/release/fighter_icons.py)")
    parser.add_argument("--out", default=os.path.join(REPO, "dist-linux"))
    a = parser.parse_args()
    if not shutil.which(os.environ.get("MKSQUASHFS") or "mksquashfs"):
        raise SystemExit("mksquashfs is missing (squashfs-tools; MKSQUASHFS names another one)")
    commit_sha = git(REPO, "rev-parse", a.commit)
    tag = a.tag
    if not tag:
        r = subprocess.run(["git", "-C", REPO, "describe", "--tags", "--exact-match", a.commit], capture_output=True, text=True)
        tag = r.stdout.strip() or None
    work = os.path.join(os.path.abspath(a.out), "ready-made")
    app = os.path.join(work, "OpenSmash")
    tree = os.path.join(app, "opensmash")
    shutil.rmtree(work, ignore_errors=True)
    make_sysroot()
    parts.TOOLCHAIN = T.TOOLCHAIN
    parts.step_parts(argparse.Namespace(dry_run=False))
    take_out(REPO, a.commit, tree)
    take_out(dragoon.folder(), "HEAD", os.path.join(tree, DRAGOON))
    archive_source(tree, os.path.join(app, "source.tar.zst"))
    build(tree, work, commit=commit_sha, tag=tag, repo=a.repo)
    add_parts(tree)
    add_licences(tree)
    if a.icons:
        add_icons(tree, a.icons)
    prune_runtime(tree)
    os.makedirs(os.path.join(tree, "deps", "package"))
    check(tree)
    write_list(tree)
    for name, text in (("AppRun", APPRUN.encode()), ("opensmash.desktop", DESKTOP.encode()), ("opensmash.png", picture(tree))):
        with open(os.path.join(app, name), "wb") as f:
            f.write(text)
        os.chmod(os.path.join(app, name), 0o755)
    os.symlink("opensmash.png", os.path.join(app, ".DirIcon"))
    write_appimage(app, os.path.join(os.path.abspath(a.out), "OpenSmash-x86_64.AppImage"))


if __name__ == "__main__":
    try:
        main()
    except parts.Stop as e:
        raise SystemExit(str(e))
