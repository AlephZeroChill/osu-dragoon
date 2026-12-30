"""How often the game's code runs: makes media/dragoon.weights, with which Dragoon puts code that runs in turn next to each other
(runtime/dragoon.cpp, "how often code runs"), from fights that were counted.

  python tools/dev/dragoon_weights.py make <counts>... [--into media/dragoon.weights]
  python tools/dev/dragoon_weights.py count <weights>...

A run with SSBU_DRAGOON_PROFILE=<counts> writes them as it ends: from the fight's start, with SSBU_DEBUG_MATCH and SSBU_DEBUG_END
(docs/TESTING-RUNS.md). Five different fights are nearly as good as all fighters on all stages. Only places in the code and how
often they ran go into it: no game code or data. Weights for another version of the game do no harm: modules go by their build id."""
import argparse
import os
import struct

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
HEAD, COUNTS = struct.Struct("<64sI"), struct.Struct("<4I")
LEAST = 1e-7   # (of all that ran. The rest is mostly what a fighter's code does once as it loads: two million places)


def parts(path, size=1):
    """The file's modules: (build id, what follows)"""
    with open(path, "rb") as f:
        data = f.read()
    at = 0
    while at < len(data):
        name, n = HEAD.unpack_from(data, at)
        at += HEAD.size + n * size
        if at > len(data):
            raise ValueError(f"{path} ends too early")
        yield name.rstrip(b"\0").decode("ascii"), memoryview(data)[at - n * size:at]


def add(total, path):
    """Adds a run's counts to {build id: {instruction: [ran, taken, not taken]}}."""
    for name, lines in parts(path, COUNTS.size):
        to = total.setdefault(name, {})
        for i, *counts in COUNTS.iter_unpack(lines):
            have = to.get(i)
            to[i] = [a + b for a, b in zip(have, counts)] if have else counts


def weight(ran, taken, not_taken):
    """dragoon_weights' byte: how often in steps of four times, and the share of a branch that is taken in sixteenths."""
    ways = taken + not_taken
    often = min(1 + ((ways or ran).bit_length() - 1) // 2, 15) if ways or ran else 0
    return often | (min(max((taken * 16 + ways // 2) // ways, 1), 15) << 4 if ways else 0)


def make(total):
    """{build id: {instruction: byte}}"""
    least = LEAST * sum(max(ran, a + b) for places in total.values() for ran, a, b in places.values())
    modules = {name: {i: weight(*c) for i, c in places.items() if max(c[0], c[1] + c[2]) > least} for name, places in total.items()}
    return {name: places for name, places in modules.items() if places}


def write(path, modules):
    out = bytearray()
    for name, places in sorted(modules.items()):
        part, last = bytearray(), 0
        for i in sorted(places):
            zeros, last = i - last, i + 1
            while zeros > 127:
                part.append(zeros & 127 | 128)
                zeros >>= 7
            part += bytes((zeros, places[i]))
        if part:
            out += HEAD.pack(name.encode("ascii"), len(part)) + part
    with open(path, "wb") as f:
        f.write(out)


def read(path):
    """{build id: {instruction: byte}}"""
    modules = {}
    for name, part in parts(path):
        at, i, here = 0, 0, modules.setdefault(name, {})
        while at < len(part):
            shift = 0
            while True:
                i += (part[at] & 127) << shift
                shift += 7
                at += 1
                if part[at - 1] < 128:
                    break
            here[i] = part[at]
            at, i = at + 1, i + 1
    return modules


def show(path):
    modules = read(path)
    places = [b for m in modules.values() for b in m.values()]
    print(f"{path}: {os.path.getsize(path)} bytes, {len(modules)} modules, {len(places)} places, {sum(b > 15 for b in places)} of them branches")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="what", required=True)
    m = sub.add_parser("make", help="make the weights that come with the program from counted runs")
    m.add_argument("counts", nargs="+")
    m.add_argument("--into", default=os.path.join(REPO, "media", "dragoon.weights"))
    sub.add_parser("count", help="what is in weights").add_argument("weights", nargs="+")
    a = p.parse_args()
    if a.what == "make":
        total = {}
        for path in a.counts:
            add(total, path)
        write(a.into, make(total))
        show(a.into)
    else:
        for path in a.weights:
            show(path)


if __name__ == "__main__":
    main()
