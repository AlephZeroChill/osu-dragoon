# The game with Dragoon: compiled while it runs

[← README](../README.md) · [Linux](LINUX.md) · [Technical guide](TECHNICAL.md)

OpenSmash turns the game's ARM64 code into C and compiles that, which takes from half an hour to a few hours. This fork can
also leave the game's code as it is and compile it to x86-64 while the game runs, with Dragoon, a library for emulators
written in Rust (MIT license, in a repository of its own). Everything else is the same runtime: the native functions, the
renderer, sound, input and online play.

> [!IMPORTANT]
> Linux and Windows on x86-64, and experimental. The real game runs, but only automated tests have played it so far
> ([The real game](#the-real-game)). The Windows program was only run with Wine, never on Windows itself ([Windows](#windows)).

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

You need what the recompiled build needs ([Linux](LINUX.md#installing-on-linux), [Windows](BUILDING.md)), a processor with
AVX2, and Rust ([`cargo`](https://rustup.rs)). Put Dragoon's folder beside this one as `dragoon/`, or name it in
`SSBU_DRAGOON_DIR`. Then, on Linux:

```bash
bash install-opensmash.sh --dragoon
```

or, if the game is set up already, `python3 tools/build_game.py --dragoon`. On Windows the installer sets the game up without
building it, and the second command builds it:

```bat
powershell -ExecutionPolicy Bypass -File tools\install_opensmash.ps1 -SkipBuild
deps\venv\Scripts\python.exe tools\build_game.py --dragoon
```

Later builds, updates and plugin builds keep to the kind that was built last. `--no-dragoon` goes back to the recompiled game,
and writes the modules' images again, since the two kinds have them at different addresses. Both make the same program,
`build-linux/ssbu` or `build\ssbu.exe`. Beside one with Dragoon there is `dragoon.txt`, which says which version of Dragoon is
in it.

The two steps by themselves:

```bash
python3 tools/dragoon.py dump/exefs
python3 tools/linux/build_linux.py --dragoon     # Linux
python3 tools/dragoon.py --windows               # Windows
```

The first writes each module's image and its tables into `dump/modules/`. They hold the game's code and are yours alone, like
the rest of `dump/`.

### Windows' program on Linux

`tools/dragoon.py --windows` works on Linux as well and makes `build/ssbu.exe`. It needs LLVM with `clang-cl`, `lld-link` and
`llvm-lib`, `rustup target add x86_64-pc-windows-msvc`, and Microsoft's C runtime and Windows SDK in `deps/msvc`, laid out as
[`tools/msvc_deps.py`](../tools/msvc_deps.py) does on Windows. That script unpacks them with Windows' own `msiexec`, so the
simplest way is to copy the folder from a Windows PC. They are under Microsoft's license.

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
- **Running** ([`runtime/dragoon.cpp`](../runtime/dragoon.cpp)). `Cpu` holds the guest's registers, as before.
  Dragoon runs guest code until it comes to a native function, then the runtime calls that. A native function that calls the
  guest starts a run inside its own.
- **Without leaving compiled code.** Small native functions that only look at memory, such as `memcpy` and `strlen`, are called
  straight from it (`dragoon_leaf`). So are some that look at a call and then have the game's own function run
  (`ORIGINAL_LAST` and `WRAPPED_LAST` in [`host.h`](../runtime/host.h)). Such a function must not run guest code itself: the
  program ends with a message if it does. The wrappers for rollback are left out while rollback is off.
- **Calls and returns** of the guest are the processor's own, so it predicts where a function returns to.
- **Exceptions and longjmp.** The guest's frames are only on the guest's stack, so its own unwinder does the work. If the
  frame it goes to is in an outer run, an exception on the host takes the native functions in between off the stack: a C++
  one on Linux, a structured one on Windows.
- **Crash reports.** The first line of the guest's backtrace is the start of the code that was compiled together: usually the
  function that crashed, sometimes the one that calls it. The second can be an old return address, because `x30` may still be in a
  register of the host. The others come from the guest's stack and are right.
- **Hooks.** Dragoon has hooks at any instruction. Where a plugin writes into code, the regions with that code are dropped.
- **Threads.** Each of the guest's is one of the host's. Its atomic instructions become the host's, and the order that ARM
  promises for memory accesses is kept.

## The real game

Version 13.0.5 with every fighter, drawn with Direct3D 11 through DXVK on Linux x86-64 (AVX2, integrated Radeon
graphics). The shaders were prepared before ([`tools/shader_aot.py`](../tools/shader_aot.py)), and all runs were silent, without a
network and without controllers.

- **Fights:** all fighters but the Miis, on 24 stages, with items, level 9 CPUs and Final Smashes. Fighters, stages and moves
  are those of [`tools/dev/pipeline_sweep.py`](../tools/dev/pipeline_sweep.py). Pyra and Mythra need `flame_first` and `light_first` in
  `SSBU_DEBUG_MATCH`; with that script's `element` the fourth player had no name or picture.
- **Frame times:** Mario against Link on Battlefield, at normal speed, four times. Of 1,798 frames each, 0, 1, 2 and 0 took over 25
  ms, and the longest took 42 ms. One of the four was a first start.
- **Compiling:** 21 to 24 million instructions, about 40 seconds of processor time on 12 threads with low priority. That makes 290 to 330
  MB of machine code and 190 to 220 MB of tables.
- **Always the same fight.** With `SSBU_FIXED_SEED` the fight's log (`SSBU_FIGHT_HASH`) was the same with and without compiling ahead,
  with 200 MB for code, and with all code dropped every 3 seconds. That last one stutters, as it should.
- **One stop:** Mega Man's Final Smash with King K. Rool's forced 300 frames later ended in the game's own `svcBreak`. With 900
  frames between them, as that script has it, the same fight went on to its end.

Beside the recompiled game, on the same computer with the same save, shaders and settings:

- **The same fights.** Seven of them with a fixed seed, 26 fighters and seven stages, gave the same `SSBU_FIGHT_HASH` log, 49,600
  lines. At normal speed player 1's scripted buttons came two or three frames later in the recompiled game. Without them the
  logs were the same there too.
- **Speed.** Mario against Link with `SSBU_SPEED=0` and `SSBU_CORES=0`, the mean of 4 runs of each in turns, with the lowest and
  highest. All gave the same `SSBU_FIGHT_HASH` log:

| | Dragoon | Recompiled | Dragoon ÷ recompiled |
| :--- | ---: | ---: | ---: |
| Frames a second | 326 (322-334) | 340 (333-345) | 0.96 |
| Processor time per frame | 10.8 ms (10.7-10.9) | 10.6 ms (10.4-10.9) | 1.01 |
| Of that, the game's own threads | 5.2 ms (5.2-5.3) | 5.1 ms (5.0-5.2) | 1.03 |
| Memory | 4.5 GB | 3.3 GB | 1.39 |
| From the start to the fight | 10.8 s (10.6-11.3) | 8.6 s (8.4-8.9) | 1.26 |

The first version of this fork had 205 (195-212) frames a second in the same set of runs. Most of the difference is in the
runtime, and the recompiled game gains from that as well: the renderer keeps models on the graphics card (`SSBU_MODELS`), the write
watch leaves the game's memory in large pages (`SSBU_LARGE_PAGES`), and the Lua collector has no more than its share of a frame.
With the threads on separate L3 caches (`SSBU_CORES`), where the processor has them, Dragoon has 346 (343-351) and the recompiled
game 366 (358-371).

At normal speed both keep 60 frames a second. In 4 runs each of the first version, 2 frames of a fight took over 25 ms with Dragoon
and 1 recompiled.

## Windows

`build/ssbu.exe` was made on Linux and run there with Wine 11.22, with the DXVK of GE-Proton 11-7 for Direct3D 11.

- **The made-up game** prints the same lines as on Linux, in all of [the test's](#the-test) starts.
- **The same fight.** Mario, Pichu, Sonic and Ken on Battlefield for 900 frames, with a fixed seed: all 4,468 lines of the
  `SSBU_FIGHT_HASH` log were those of the Linux program. It kept 60 frames a second but for shaders drawn for the first time.
- **Under Wine or Proton**, set `SSBU_SHADER_PREWARM=0`. The game loads every prepared shader at the start, 65,000 of them, and
  DXVK's threads then wait for each other in Wine's allocator for many minutes. The fight above had 3 to 20 frames a second
  while they did.

What Wine can't show: whether the build works on a Windows PC, how Windows' own Direct3D drivers and allocator do, and how fast it is there.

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

These are small programs. The real game is under [The real game](#the-real-game).

## The test

[`tests/test_dragoon.py`](../tests/test_dragoon.py) builds a game from [`tests/dragoon/`](../tests/dragoon) and runs it without
a window. It has a main, a subsdk0, an sdk and an NRO at the addresses the real ones have, and there is nothing of the real game
or a console SDK in it. It goes through start-up, static constructors, C++ exceptions and `longjmp` (also past native
functions), LLVM's C++ library, threads with atomics, a mutex and a condition variable, fibers, loading an NRO, code patches,
Skyline's two kinds of hooks, Lua 5.3 and eleven small programs. The test starts it with nothing compiled, with what the last
run left, without compiling ahead, with little memory, and with all code dropped every 40 to 80 ms. It runs the program for Windows as
well if `build/ssbu.exe` is there: on Linux with Wine, in a prefix of its own.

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

- How the real game sounds, and hours of play by hand. Of its modes only Smash was played, not the adventure or Classic Mode.
- Real plugins and mods. The made-up game calls Skyline's functions, but no plugin of the community was loaded.
- Online play and the rollback ring. The registers Dragoon keeps are in `Cpu`, but restoring an earlier moment wasn't tried.
- The installer's steps before the build, which need the game. The build step itself was run with the made-up game.
- Windows itself: see [Windows](#windows).
- Other Linux distributions beyond the primary test host.
