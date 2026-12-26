"""What the game's code runs: joins the lists that games with Dragoon keep (dump/modules/ran.bin) into the one that comes
with the program, media/dragoon.ran. Dragoon puts all code that is in neither out of the way of the rest
(runtime/dragoon.cpp, "what earlier runs ran"), so the better the list, the faster the first start.

  python tools/dev/dragoon_ran.py merge <ran.bin>... [--into media/dragoon.ran]
  python tools/dev/dragoon_ran.py count <ran.bin>...

A game adds what it ran to its folder's list when it ends. So play every fighter on every stage and the menus with one folder,
one game after the other (tools/dev/pipeline_sweep.py run --jobs 1), then merge its list. Only places in the code go into it: no
game code or data. A list for another version of the game does no harm: modules go by their build id."""
import argparse
import os
import struct

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
HEAD = struct.Struct("<64sI")
RAN, BEGINS, RETURNS = 7, 8, 16   # (runtime/dragoon.cpp)


def read(path):
    """{build id: {instruction: bits}}"""
    data, modules, at = open(path, "rb").read(), {}, 0
    while at < len(data):
        name, size = HEAD.unpack_from(data, at)
        at += HEAD.size
        end, i, here = at + size, 0, modules.setdefault(name.rstrip(b"\0").decode("ascii"), {})
        if end > len(data):
            raise ValueError(f"{path} ends too early")
        while at < end:
            byte = data[at]
            at += 1
            zeros, shift = byte >> 5, 0
            if zeros == 7:
                while True:
                    more = data[at]
                    at += 1
                    zeros += (more & 127) << shift
                    shift += 7
                    if more < 128:
                        break
            i += zeros
            here[i] = here.get(i, 0) | byte & 31
            i += 1
    return modules


def write(path, modules):
    out = bytearray()
    for name, marks in sorted(modules.items()):
        part, last = bytearray(), 0
        for i in sorted(marks):
            zeros, last = i - last, i + 1
            part.append(min(zeros, 7) << 5 | marks[i])
            zeros -= 7
            while zeros >= 0:
                part.append(zeros & 127 | (zeros > 127) << 7)
                zeros = zeros >> 7 if zeros > 127 else -1
        out += HEAD.pack(name.encode("ascii"), len(part)) + part
    with open(path, "wb") as f:
        f.write(out)


def merge(paths):
    all_of = {}
    for path in paths:
        for name, marks in read(path).items():
            to = all_of.setdefault(name, {})
            for i, bits in marks.items():
                to[i] = to.get(i, 0) | bits
    return all_of


def show(path):
    modules = read(path)
    marks = [b for m in modules.values() for b in m.values()]
    print(f"{path}: {os.path.getsize(path)} bytes, {len(modules)} modules, {sum(b & RAN != 0 for b in marks)} places that ran, "
          f"{sum(b & BEGINS != 0 for b in marks)} beginnings of regions, {sum(b & RETURNS != 0 for b in marks)} returns from native functions")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="what", required=True)
    m = sub.add_parser("merge", help="join lists into the shipped one, which keeps what it has")
    m.add_argument("lists", nargs="+")
    m.add_argument("--into", default=os.path.join(REPO, "media", "dragoon.ran"))
    sub.add_parser("count", help="what is in lists").add_argument("lists", nargs="+")
    a = p.parse_args()
    if a.what == "merge":
        write(a.into, merge([*a.lists, *([a.into] if os.path.exists(a.into) else [])]))
        show(a.into)
    else:
        for path in a.lists:
            show(path)


if __name__ == "__main__":
    main()
