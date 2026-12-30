#!/usr/bin/env python3
"""Finds this PC's folders and user name in files that are for others.

Usage: this_pc.py <file or folder>...      (exit code 1 if there are any)

Compilers write the names of the source files into a program, for assert and the like, and so the home folder with the
user's name. Looking for the text as it is does not find all: Microsoft's assert has it in UTF-16, and the launcher (a
.NET program in one file) has packed files with packed debug data in them, where a path is a list of names. A .tar names
the owner of each file. So this looks into those, and into .zip, .gz and .zst files, too."""
import getpass
import gzip
import io
import os
import struct
import sys
import tarfile
import zipfile
import zlib

# In a .NET program in one file, after the place of its list of files (.NET's bundle_marker.cpp):
BUNDLE = bytes.fromhex("8b1202b96a612038727b930214d7a03213f5b9e6efae3318ee3b2dce24b36aae")
DEBUG_DATA = b"MPDB"   # (in a .NET library: its size and packed debug data follow)
METADATA = b"BSJB"   # (what that begins with, unpacked)


def names():
    """What must not be in a file: the home folder, and any folder with the user's name."""
    home, user = os.path.expanduser("~").rstrip("/\\"), getpass.getuser()
    found = {f"/{user}/", f"\\{user}\\"}
    if len(home) > 1:   # (not "/", a container's)
        found |= {home, home.replace("/", "\\")}
    return sorted(found)


def text(data):
    """Whether it is in these bytes, not unpacked."""
    return any(n.encode(kind) in data for n in names() for kind in ("utf-8", "utf-16le"))


def debug_data(data):
    """Whether it is in a .NET library's packed debug data."""
    user = getpass.getuser().encode()
    at = data.find(DEBUG_DATA)
    while at >= 0:
        try:
            inside = zlib.decompressobj(-15).decompress(data[at + 8:])
        except zlib.error:   # (just these four letters)
            inside = b""
        # (a path there is a list of names, each after its length)
        if inside.startswith(METADATA) and (text(inside) or len(user) < 128 and bytes([len(user)]) + user in inside):
            return True
        at = data.find(DEBUG_DATA, at + 1)
    return False


def bundled(data):
    """The files in a .NET program in one file: (name, bytes) each."""
    def word(at):
        size = shift = 0
        while True:
            size |= (data[at] & 127) << shift
            shift += 7
            at += 1
            if data[at - 1] < 128:
                return data[at:at + size].decode(), at + size

    mark = data.find(BUNDLE)
    at = struct.unpack_from("<q", data, mark - 8)[0] if mark >= 8 else 0
    if not at:   # (none, or .NET's own starter, without files)
        return
    major, _, count = struct.unpack_from("<IIi", data, at)
    if major < 6:
        raise ValueError(f"a .NET bundle of version {major}, which this does not know")
    at = word(at + 12)[1] + 40   # (the bundle's name; where two of the files are, and its flags)
    for _ in range(count):
        start, size, packed = struct.unpack_from("<qqq", data, at)
        name, at = word(at + 25)
        inside = data[start:start + (packed or size)]
        yield name, zlib.decompress(inside, -15) if packed else inside


def unpacked(data):
    """The bytes in a .gz or .zst file, or None."""
    if data.startswith(b"\x1f\x8b\x08"):
        try:
            return gzip.decompress(data)
        except (OSError, EOFError, zlib.error):   # (just these three bytes)
            return None
    if data.startswith(b"\x28\xb5\x2f\xfd"):
        try:
            from compression import zstd   # Python 3.14 and newer
        except ImportError:
            import zstandard   # requirements.txt, before 3.14
            return zstandard.ZstdDecompressor().stream_reader(data, read_across_frames=True).read()
        return zstd.decompress(data)
    return None


def places(data, name):
    """Where in a file's bytes it is: the file's name, and those of the files inside of it."""
    found = [name] if text(data) or debug_data(data) else []
    for inner, inside in bundled(data):
        found += places(inside, f"{name}: {inner}")
    if zipfile.is_zipfile(io.BytesIO(data)):
        with zipfile.ZipFile(io.BytesIO(data)) as z:
            for inner in z.namelist():
                found += places(z.read(inner), f"{name}: {inner}")
    inside = unpacked(data)
    if inside is not None:
        found += places(inside, f"{name}: unpacked")
    if data[257:262] == b"ustar":
        user = getpass.getuser()
        with tarfile.open(fileobj=io.BytesIO(data), mode="r:") as t:
            for m in t:
                if user != "root" and user in (m.uname, m.gname):
                    found.append(f"{name}: {m.name}: its owner")
                if m.isfile():
                    found += places(t.extractfile(m).read(), f"{name}: {m.name}")
    return found


def in_file(path, name=None):
    with open(path, "rb") as f:
        return places(f.read(), name or path)


def files_of(path):
    if not os.path.isdir(path):
        yield path
    for root, _, files in os.walk(path):
        yield from (os.path.join(root, n) for n in sorted(files) if not os.path.islink(os.path.join(root, n)))


def main():
    if len(sys.argv) < 2 or sys.argv[1].startswith("-"):
        sys.exit(__doc__)
    paths = [p for a in sys.argv[1:] for p in files_of(a)]
    found = [place for p in paths for place in in_file(p)]
    for place in found:
        print(f"{place}: has a folder of this PC in it")
    print(f"looked into {len(paths)} files: {len(found) or 'no'} places with a folder of this PC")
    sys.exit(1 if found else 0)


if __name__ == "__main__":
    main()
