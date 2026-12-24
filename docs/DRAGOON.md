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
| A module that isn't known | Saved in `dump/nro/`, works after a build | Loaded directly from memory on `nn::ro::LoadModule` (no fighter NRO extraction needed) |
| First start | | Compiles all of the game's functions in the background, on a few threads with low priority |
| Later starts | | The same, but first what the last run used (`dump/modules/regions.bin`) |

## The AppImage

For Linux there is a file with everything in it: `OpenSmash-x86_64.AppImage`, about 90 MB. The program in it is finished, so
nothing is compiled or installed on your PC. You need a processor with AVX2, a graphics driver with Vulkan, Ubuntu 22.04 or
anything newer, and your own copy of the game with its 13.0.5 update, your keys and, if you have it, the DLC.

1. Make the file executable and start it. It puts OpenSmash into `~/.local/share/OpenSmash` (`OPENSMASH_HOME` names another
   folder) and opens the launcher.
2. Choose the folder with your game files and the one with your keys, and press **Set up**. yuzu's and Ryujinx's
   folders (including Flatpak installs) are filled in. Modding plugins are fetched only if you later turn on a mod or HDR.
3. Press **Play Now**. **OpenSmash Launcher** is in the applications menu from now on.

The game is read from your own files while you play, so leave them where they are. If you move them, run the setup again.

To update, start a newer AppImage: it replaces OpenSmash's own files in that folder, and your save, mods and settings stay. To
remove OpenSmash, delete the folder. Your save is in it, under `save/`.

If your system has no FUSE, start it with `APPIMAGE_EXTRACT_AND_RUN=1`.

[`tools/linux/ready_made.py`](../tools/linux/ready_made.py) makes the file from a commit, with Dragoon's committed source. It
needs what [Building it](#building-it) names, the .NET 8 SDK, `mksquashfs` (squashfs-tools), and podman or Docker. It links
against Ubuntu 22.04's libraries, builds SDL there with libusb, which Nintendo's GameCube adapter needs, and stops if a folder of
your PC is anywhere in the package. There is no game code or data in it; the source of
OpenSmash and Dragoon is.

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
- **Comparisons across calls.** The game's own functions neither get the result of a comparison from their callers nor return
  one, so Dragoon leaves it out there. A plugin that was compiled to be small does both (about 1,900 of HDR's functions
  return one), so plugin code keeps it: every module but `main`, `sdk`, `subsdk0` and `lua2cpp_*`.
- **Hooks.** Dragoon has hooks at any instruction. Where a plugin writes into code, the regions with that code are dropped.
- **Threads.** Each of the guest's is one of the host's. Its atomic instructions become the host's, and the order that ARM
  promises for memory accesses is kept.

## Rollback

[Rollback](MULTIPLAYER.md#rollback-in-online-mode) keeps the game's state at each frame that a guess went into, and goes back
to one of them when a guess was wrong. [TECHNICAL.md](TECHNICAL.md#rollback-netplay-ssbu_rb) describes how. With Dragoon it works
the same way and with the same other games, but it finds what was written since the last state in another way, which is the
same on Linux and Windows.

- **Marks** ([`runtime/rt_marks.h`](../runtime/rt_marks.h)). There is a byte for every 256 bytes of the game's memory. Dragoon's code
  sets it with each store (`dragoon_marks`), and native code sets it where it writes to the game's memory. `P` and `G2H` give
  pointers that can only be read, and [a test](../tests/dragoon/guest_writes.py) finds native code that writes through one. No
  memory of the game is write-protected, and the system isn't asked what was written.
- **A save** ([`runtime/hle_rb_marked.h`](../runtime/hle_rb_marked.h)) looks at the marked blocks, about 8 MB in a fight's frame, and copies those
  that changed, about 3 MB. It looks only at the marks that can be set: they are write-protected in pages, one for each megabyte of
  the game's memory, until the first one in a page is set. In a fight that is about 390 of the game's 2,000 megabytes.
- **Before a save**, eight threads begin to copy while the game still runs, and look again at what was written after that. While
  the game waits for the display, they also take back the marks of blocks that were written and are the same as before.
- **Going back** writes the blocks that changed since then. Drawing that was handed over for those frames, but not begun, is dropped.
- **The game's threads** sleep on stacks that no state includes, so a save or a load doesn't have to wake them.
- **Linux.** Rollback is on, as on Windows, where the recompiled game has it off. The crash behind that came from the bounds that
  [`runtime/linux/win32.c`](../runtime/linux/win32.c) gave for a thread's stack. Loads begin while the game waits for the display, as on Windows.
- **Memory.** With rollback on, there is a copy of all the game's memory: about 2 GB more.

| Variable | What it does |
| :--- | :--- |
| `SSBU_RB=0`, or *Online > Rollback netcode* off | No rollback: the game's own netcode |
| `SSBU_RB_LINUX=0` | Linux: rollback only with `SSBU_RB=1`, as in the recompiled game |
| `SSBU_RB_MARKS=0` | What was written is found as in the recompiled game: slower, but without the copy |
| `SSBU_RB_NET_SAVE_EVERY=<n>` | A state only at every n-th guessed frame. Default: 1 with marks, 2 without |
| `SSBU_RB_CUT=0` | The drawing of frames that are run again isn't dropped |
| `SSBU_RB_EARLY=0` | Nothing is copied before the save |
| `SSBU_RB_CHECKLOAD=3` | For tests: after every save and load, all memory is compared with what it should be. Slow |

**How long it takes.** Mario against Fox on Battlefield, on the computer of [The real game](#the-real-game), with a second player
whose buttons take 3 frames on the way and 2 frames of input delay, so that about every ninth frame goes back. 900 frames, the mean of 4
runs of each in turns, with the lowest and highest, in milliseconds. "Recompiled" has the same fix for its threads' stacks, without which it can
crash with rollback on Linux:

| | Dragoon | Dragoon, `SSBU_RB_MARKS=0` | Recompiled |
| :--- | ---: | ---: | ---: |
| A save | 0.15 (0.14-0.15) | 2.7 (2.6-2.7) | 2.8 (2.6-3.3) |
| Going back | 0.23 (0.22-0.24) | 2.9 (2.9-2.9) | 5.6 (5.4-6.0) |
| A frame with a save | 4.3 (4.1-4.4) | 7.6 (7.0-8.0) | 7.2 (6.7-7.5) |
| A frame that goes back and runs two again, median | 6.2 (5.7-6.6) | 8.7 (8.5-8.9) | 11.7 (11.5-11.9) |

These are the times that the game waits. What the eight threads copy before a save is not in them.

**What was tried**, on one computer:

- **Two games against each other**, on the direct link and through a lobby server of our own, with made-up lag, jitter and
  lost packets, and buttons from a script. Dragoon against Dragoon and Dragoon against the recompiled game had the same state in
  every frame that both had settled: up to 5,900 frames and 1,000 rollbacks in a run.
- **Every state compared** (`SSBU_RB_CHECKLOAD=3`) in 440 rollbacks with 2 to 8 frames on the way, some with lost
  packets: no byte was other than at the save.
- **Dropped drawing.** 386 pictures after a rollback were compared with those of a game that drops none, and nothing was missing.
- **The Windows program**, with Wine: the same bench once took 0.17 ms for a save, 0.26 ms for going back and 6.5 ms for a frame
  that goes back. With every state compared, 97 rollbacks had no byte other than at the save.

Not tried: the official lobbies, Quickplay, more than two players, and people.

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
- Most plugins and mods. HewDraw Remix 0.50.12 with ARCropolis 4.1.1, Smashline 2.0.0 and the NRO hook was tried on Linux
  only: one fight of 40 seconds against the computer and a few of 12 seconds or less. HDR online was not tried.
- Online play against people, and through the official lobbies. What was tried is under [Rollback](#rollback).
- The installer's steps before the build, which need the game. The build step itself was run with the made-up game.
- Windows itself: see [Windows](#windows).
- Other Linux distributions beyond the primary test host. The AppImage's launcher also opened on Ubuntu 22.04 and Debian 12, in containers
  without a graphics card.
