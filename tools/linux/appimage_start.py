#!/usr/bin/env python3
"""What an OpenSmash AppImage does when it is started (tools/linux/ready_made.py makes one).

An AppImage cannot be written to, and OpenSmash keeps its save, mods and settings beside the program. So
OpenSmash goes into a folder of its own, ~/.local/share/OpenSmash (OPENSMASH_HOME names another), and runs
from there. Another version of the AppImage replaces that folder's OpenSmash files when it is started, and
removes those it no longer has; your save, mods, settings and the game's data are not among them."""
import fcntl
import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
PACKAGE = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
from install_linux import merge_online_server, read_text, removed_paths, write_atomic  # noqa: E402

FILES = "deps/package/files.txt"   # ("<sha256 or link target> <mode> <path>", a line for each file of the package)
# What the launcher of any OpenSmash keeps in ~/.local/share/OpenSmash
OF_ANY_LAUNCHER = {"fighter-icons", "licenses", "menu-sounds", "beta", "project_folder.txt", "setup_reports_sent.txt"}
LOBBY = "online_server.txt"
LOBBY_AS_IT_CAME = "deps/package/online_server.txt"


def home(env=os.environ):
    data = env.get("XDG_DATA_HOME") or os.path.join(env.get("HOME") or os.path.expanduser("~"), ".local", "share")
    return os.path.abspath(env.get("OPENSMASH_HOME") or os.path.join(data, "OpenSmash"))


def listed(folder):
    """The package's files that a folder says it has: {path: (contents, mode)}."""
    lines = (line.split(" ", 2) for line in read_text(os.path.join(folder, FILES)).splitlines())
    return {path: (contents, mode) for contents, mode, path in lines}


def put(package, folder, path):
    source, to = os.path.join(package, path), os.path.join(folder, path)
    if os.path.islink(source):
        os.makedirs(os.path.dirname(to), exist_ok=True)
        if os.path.lexists(to):
            os.remove(to)
        os.symlink(os.readlink(source), to)
        return
    with open(source, "rb") as f:
        data = f.read()
    if path == LOBBY and os.path.isfile(to):   # (your lobby's address or code stays)
        data = merge_online_server(read_text(to), read_text(os.path.join(folder, LOBBY_AS_IT_CAME)),
                                   data.decode("utf-8")).encode("utf-8")
    write_atomic(to, data)
    shutil.copymode(source, to)


def _shipped_tag(folder):
    path = os.path.join(folder, "build-linux", "shipped.txt")
    try:
        for line in read_text(path).splitlines():
            parts = line.strip().split(None, 1)
            if len(parts) == 2 and parts[0].lower() == "tag":
                return parts[1].strip()
    except OSError:
        pass
    return ""


def _tag_key(tag):
    """Comparable tuple for tags like v0.6.4-dragoon.3 or v0.6.4 (None if unparseable)."""
    m = re.match(r"^v?(\d+)\.(\d+)\.(\d+)(?:-(.+))?$", tag.strip(), re.I)
    if not m:
        return None
    base = (int(m.group(1)), int(m.group(2)), int(m.group(3)))
    pre = m.group(4)
    if not pre:
        return (base, 1, ())
    parts = tuple((0, int(tok)) if tok.isdigit() else (1, tok.lower()) for tok in pre.split("."))
    return (base, 0, parts)


def is_older_than_installed(package, folder, env=os.environ):
    """True when `folder` already holds a newer Dragoon release tag than `package` (e.g. after an in-app update)."""
    if env.get("OPENSMASH_ALLOW_DOWNGRADE", "").strip() == "1":
        return False
    pkg_key = _tag_key(_shipped_tag(package))
    cur_key = _tag_key(_shipped_tag(folder))
    return pkg_key is not None and cur_key is not None and pkg_key < cur_key


def install(package, folder):
    """The package's files in the folder; how many were written or removed."""
    note = os.path.join(folder, FILES)
    if not os.path.isfile(note):
        if os.path.isdir(folder) and set(os.listdir(folder)) - OF_ANY_LAUNCHER:
            raise SystemExit(f"{folder} is there already and did not come from an AppImage. Move it away, or name another "
                             "folder in OPENSMASH_HOME.")
        write_atomic(note, b"")
    with open(note + ".lock", "w") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)   # (a second start waits for the first one)
        if is_older_than_installed(package, folder):
            return 0
        new, old = listed(package), listed(folder)
        changed = [p for p in new if new[p] != old.get(p)]
        for path in sorted(changed, key=lambda p: p == LOBBY_AS_IT_CAME):   # (after LOBBY, which compares with the old one)
            put(package, folder, path)
        gone = [p for p in removed_paths(old, new) if os.path.lexists(os.path.join(folder, p))]
        for path in gone:
            os.remove(os.path.join(folder, path))
        if new != old:   # (last: one that was stopped is done again)
            with open(os.path.join(package, FILES), "rb") as f:
                write_atomic(note, f.read())
        return len(changed) + len(gone)


def show(message):
    print(message, file=sys.stderr)
    for command in (["zenity", "--error", "--title=OpenSmash", "--no-markup", "--text=" + message],
                    ["kdialog", "--title", "OpenSmash", "--error", message]):
        if shutil.which(command[0]):
            subprocess.run(command, stderr=subprocess.DEVNULL)
            return


def refresh_plugins(folder):
    """The modding plugins, prepared again where that was for the program of another version (tools/dragoon.py)."""
    if not os.path.isfile(os.path.join(folder, "dump", "modules", "modules.txt")):   # (none, as in most folders)
        return
    tools = os.path.join(folder, "tools")
    if subprocess.run([sys.executable, "-B", "-c", "import sys, dragoon; sys.exit(dragoon.for_another_program(sys.argv[1]))", folder],
                      cwd=tools).returncode:
        subprocess.run([sys.executable, "-B", os.path.join(tools, "dragoon.py"), os.path.join(folder, "dump", "exefs"),
                        "--out", os.path.join(folder, "dump", "modules"), "--nro", os.path.join(folder, "dump", "nro")],
                       cwd=folder, check=True)


def main(argv=None):
    args = list(sys.argv[1:] if argv is None else argv)
    update_only = "--update-only" in args
    folder = home()
    try:
        changed = install(PACKAGE, folder)
        refresh_plugins(folder)
    except (OSError, SystemExit, subprocess.CalledProcessError) as e:
        msg = e.strerror if isinstance(e, OSError) and e.strerror else str(e)
        text = f"OpenSmash could not be put into {folder}: {msg}"
        if update_only:
            print(text, file=sys.stderr, flush=True)
        else:
            show(text)
        return 1
    if update_only:
        print(f"updated {changed} file(s) in {folder}", flush=True)
        return 0
    os.chdir(folder)
    os.execvp("bash", ["bash", os.path.join(folder, "opensmash-launcher.sh"), *args])


if __name__ == "__main__":
    sys.exit(main())
