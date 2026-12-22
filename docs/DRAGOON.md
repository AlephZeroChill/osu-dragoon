# The game with Dragoon: compiled while it runs

[← README](../README.md) · [Linux](LINUX.md) · [Technical guide](TECHNICAL.md)

OpenSmash turns the game's ARM64 code into C and compiles that, which takes from half an hour to a few hours. This fork can
also leave the game's code as it is and compile it to x86-64 while the game runs, with Dragoon, a library for emulators
written in Rust (MIT license, in a repository of its own). Everything else is the same runtime: the native functions, the
renderer, sound, input and online play.

> [!IMPORTANT]
> **The real game has never been run this way.** Everything below was tested with a made-up game of real ARM64 code
> ([The test](#the-test)). Linux on x86-64 only, and experimental.

## What is different

| | Recompiled | With Dragoon |
| :--- | :--- | :--- |
| Build | C is written and compiled: 30 minutes to a few hours | The game's modules are read, and the runtime is compiled |
| A plugin's function hook | Works at once, but calls that the compiler copied into their callers need a build | Works at once |
| A plugin's inline hook or code patch | Noted in `dump/skyline/`, works after a build and another start | Works at once |
| A module that isn't known | Saved in `dump/nro/`, works after a build | The same: its tables have to be written first |
| First start | | Compiles all of the game's functions in the background, on a few threads with low priority |
| Later starts | | The same, but first what the last run used (`dump/modules/regions.bin`) |

## Building it

You need what the [Linux build](LINUX.md#installing-on-linux) needs, a processor with AVX2, and Rust (`cargo`). Put Dragoon's folder beside this one
as `dragoon/`, or name it in `SSBU_DRAGOON_DIR`. Then:

```bash
bash install-opensmash.sh --dragoon
```

or, if the game is set up already, `python3 tools/build_game.py --dragoon`. Later builds, updates and plugin builds keep to
the kind that was built last. `--no-dragoon` goes back to the recompiled game. Both make `build-linux/ssbu`; beside one with
Dragoon there is `build-linux/dragoon.txt`, which says which version of Dragoon is in it.

The two steps by themselves:

```bash
python3 tools/dragoon.py dump/exefs
python3 tools/linux/build_linux.py --dragoon
```

The first writes each module's image and its tables into `dump/modules/`. They hold the game's code and are yours alone, like
the rest of `dump/`.

## Settings

Environment variables, all optional:

| Name | What it does |
| :--- | :--- |
| `SSBU_DRAGOON_AHEAD=<n>` | How many threads compile ahead. Default: half of the processor's threads, at most 12. 0: code is compiled when it first runs, and nothing is noted for the next start |
| `SSBU_DRAGOON_MB=<n>` | Memory for compiled code, at most 2047. When it is full, everything is dropped and compiled again as needed. Default: 1536. At least 4 for each thread and 4 more |
| `SSBU_DRAGOON_STATUS=1` | At the end, how much was compiled and how long it took |
| `SSBU_DRAGOON_FLUSH_MS=<n>` | For tests: drops all compiled code every n milliseconds |
| `SSBU_DRAGOON_DIR=<folder>` | For the build: where Dragoon is |

## How it works

- **Memory.** The guest's addresses are the host's, as in the recompiled build. All code has to lie within 4 GiB, so NROs come
  right after the sdk and not at the addresses in `bases.txt` ([`tools/dragoon.py`](../tools/dragoon.py)).
- **Running** ([`runtime/linux/dragoon.cpp`](../runtime/linux/dragoon.cpp)). `Cpu` holds the guest's registers, as before.
  Dragoon runs guest code until it comes to a native function, then the runtime calls that. A native function that calls the
  guest starts a run inside its own. Small native functions that only look at memory, such as `memcpy` and `strlen`, are
  called straight from compiled code.
- **Exceptions and longjmp.** The guest's frames are only on the guest's stack, so its own unwinder does the work. If the
  frame it goes to is in an outer run, a C++ exception on the host takes the native functions in between off the stack.
- **Hooks.** Dragoon has hooks at any instruction. Where a plugin writes into code, the regions with that code are dropped.
- **Threads.** Each of the guest's is one of the host's. Its atomic instructions become the host's, and the order that ARM
  promises for memory accesses is kept.

## Speed

On Linux x86-64 (AVX2). The made-up game's programs in milliseconds, the mean of 10 runs of each build in
turns, with the lowest and highest. The recompiled one is a `--game-dll` build. Both print the same 53 lines in all runs.

| Program | Dragoon | Recompiled | Dragoon ÷ recompiled |
| :--- | ---: | ---: | ---: |
| 400 fibers | 13.33 (11.73-17.18) | 14.37 (11.78-17.53) | 0.93 |
| CRC-32 | 12.57 (12.49-12.69) | 13.06 (12.85-13.72) | 0.96 |
| Copying | 6.02 (5.52-6.83) | 3.11 (3.02-3.33) | 1.93 |
| Unpacking | 12.35 (12.14-12.74) | 11.33 (10.22-15.31) | 1.09 |
| Sorting | 8.89 (8.66-9.20) | 7.09 (6.39-9.28) | 1.25 |
| Matrices | 1.06 (1.01-1.34) | 1.75 (1.57-2.27) | 0.61 |
| Linked list | 5.58 (5.39-5.89) | 5.95 (5.40-7.67) | 0.94 |
| Display list | 3.48 (3.03-4.29) | 2.97 (2.77-3.92) | 1.17 |
| A small interpreter | 3.68 (3.56-3.85) | 2.13 (1.91-2.83) | 1.73 |
| Skinning | 3.21 (3.08-3.41) | 5.23 (4.80-6.96) | 0.61 |
| Bouncing balls | 7.11 (6.76-8.44) | 8.50 (7.91-11.23) | 0.84 |
| Fixed-point mixing | 5.29 (5.15-5.51) | 5.55 (5.23-7.17) | 0.95 |
| Lua, first time | 47.91 (45.82-55.66) | 42.03 (40.23-43.68) | 1.14 |
| Lua, best of three more | 46.31 (44.80-48.75) | 41.22 (39.83-42.89) | 1.12 |

These say nothing about frame times in the real game.

How long the real game would take to compile isn't known either. A library of about the same size, LLVM 23 for ARM64 with 17.5
million instructions, takes Dragoon 2.4 to 2.5 seconds on 12 threads of this computer.

## The test

[`tests/test_dragoon.py`](../tests/test_dragoon.py) builds a game from [`tests/dragoon/`](../tests/dragoon) and runs it without
a window. It has a main, a subsdk0, an sdk and an NRO at the addresses the real ones have, and there is nothing of the real game
or a console SDK in it. It goes through start-up, static constructors, C++ exceptions and `longjmp` (also past native
functions), LLVM's C++ library, threads with atomics, a mutex and a condition variable, fibers, loading an NRO, code patches,
Skyline's two kinds of hooks, Lua 5.3 and eleven small programs. The test starts it with nothing compiled, with what the last
run left, without compiling ahead, with little memory, and with all code dropped every 40 to 80 ms.

What it needs, in `deps/` (none of it is in this repository):

| Folder | What goes there |
| :--- | :--- |
| `deps/aarch64/` | Linux aarch64 packages (e.g. Fedora's aarch64 RPMs), unpacked: `libcxx-devel`, `libcxx-static`, `libcxxabi-devel`, `libcxxabi-static`, `llvm-libunwind-devel`, `llvm-libunwind-static`, `compiler-rt`, `musl-devel`, `musl-libc-static`, `glibc-devel` |
| `deps/lua-5.3.6/` | [Lua 5.3.6](https://www.lua.org/ftp/lua-5.3.6.tar.gz), SHA-256 `fc5fd69bb8736323f026672b1b7235da613d7177e72558893a0bdcd320466d60` |

```bash
python3 tools/linux/build_linux.py --dragoon --out build-linux-dragoon
python3 -m unittest tests.test_dragoon
```

To compare with the recompiled build, `tests/dragoon/made_up_game.py --recompile <folder>` makes a game tree for it too.

## What was not verified

- The real game, in any part: nobody has started it with this. So also its graphics, sound, saves, fights and speed.
- Real plugins and mods. The made-up game calls Skyline's functions, but no plugin of the community was loaded.
- Online play and the rollback ring. The registers Dragoon keeps are in `Cpu`, but restoring an earlier moment wasn't tried.
- The installer's steps before the build, which need the game. The build step itself was run with the made-up game.
- Other systems beyond the primary test host.
