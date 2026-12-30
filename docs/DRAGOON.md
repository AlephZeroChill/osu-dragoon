# Dragoon JIT Runtime

[← README](../README.md) · [Install](INSTALL.md) · [Linux](LINUX.md) · [Technical guide](TECHNICAL.md)

Upstream OpenSmash translates the game's ARM64 code into C and x86-64 code and compiles it on your PC. **OSU-Dragoon** (based on OpenSmash 0.6.4) replaces static recompilation with **Dragoon**, an MIT-licensed optimizing JIT library written in Rust (in its own repository), while keeping the Switch HLE runtime (Vulkan/Direct3D 11 graphics, audio, controllers, modding, and rollback netplay).

## Comparison with static recompilation

| | Static recompilation (upstream) | Dragoon JIT |
| :--- | :--- | :--- |
| Setup & build | Generates and compiles the game's code (5–30 min on most PCs, a compiler to download, ~8 GB free; 0.6.3: 30 min – hours) | Pre-built runtime; the launcher finds the game files and reads them in place (seconds) |
| Function hooks | Immediate, except inlined call sites require a rebuild | Immediate |
| Inline hooks & code patches | Logged in `dump/skyline/`, active after rebuild + restart | Immediate |
| Dynamic / fighter NROs | Extracted to `dump/nro/` and recompiled ahead of time | Loaded directly from guest memory on `nn::ro::LoadModule` |
| Rollback dirty tracking | Store marks of its own since 0.6.4 (not compared yet); 0.6.3: OS page protection (`GetWriteWatch` / `userfaultfd`) | Inline 256-byte store marks (`dragoon_marks`), ~18× faster saves than with page protection |
| First start | — | Precompiles game functions on low-priority background threads |
| Subsequent starts | — | Also compiles what prior sessions recorded (`dump/modules/ran.bin`), and what ran before comes first |

## Linux AppImage

The pre-built Linux package (`OpenSmash-x86_64.AppImage`, ~95 MB) bundles the Dragoon runtime (`build-linux/ssbu`), the shader tool (`build-linux/shaderaot`) with the lists it works from (`media/`: `vulkan_pipelines.warm`, `vulkan_pipelines.groups`, `shader_prewarm*.txt`), SDL2 (with libusb for GameCube adapters), DXVK fallback libraries, the Avalonia launcher, and an isolated Python environment (for mods and HDR, and for unpacking the AppImage). Nothing is compiled or installed system-wide.

**Requirements:** x86-64 CPU with **AVX2**, a **Vulkan** driver, Ubuntu 22.04+ (glibc 2.35+), and your own copy of *Super Smash Bros. Ultimate* **13.0.5** with `prod.keys` and `title.keys`.

1. Make `OpenSmash-x86_64.AppImage` executable and run it. It unpacks into `~/.local/share/OpenSmash` (`OPENSMASH_HOME` overrides the path) and opens the launcher.
2. If your game and keys are in an emulator's folders (yuzu, its forks, Ryujinx, Flatpak installs too), the launcher finds them and sets itself up. Otherwise choose the two folders. Modding plugins are fetched only if you enable mods or HDR.
3. Choose a way to play, then **Play**.

Game data (`.nsp`/`.xci`/`.nca`) and the 13.0.5 BKTR update patch are read **in place** via `romfs.crypt`. Leave your source game files where they are; if you move them, re-run setup.

### What setup does

The launcher does it itself ([`OpenSmash.Core/GameFiles/`](../OpenSmash.Core/GameFiles)), with no Python, PowerShell or installer: it reads the packages' headers, copies the game's program into `dump/exefs`, takes the fonts from the firmware if you chose one, writes the map of the game's data with its update (`dump/modules/romfs.cfg`), and lists your DLC (`aoc.cfg`). The game reads its own program when it starts ([`runtime/dragoon_modules.c`](../runtime/dragoon_modules.c)). Without a window: `OpenSmash-Launcher --setup --game <folder> --keys <folder> [--firmware <folder>]`.

### Updating & removing
- **Automatic updates:** **Settings → Manage Install → Update** checks [GitHub Releases](https://github.com/AlephZeroChill/osu-dragoon/releases), verifies the SHA-256 digest, and updates the installation in place (`--update-only`) while preserving saves, mods, and settings.
- **Manual update:** Run a newer AppImage directly.
- **Without FUSE:** Run with `APPIMAGE_EXTRACT_AND_RUN=1`.
- **Uninstall:** Delete `~/.local/share/OpenSmash` (back up `save/` first if needed).

### Packaging an AppImage from git

```bash
python3 tools/linux/ready_made.py [--tag vX.Y.Z-dragoon.N] [--icons opensmash-fighter-icons.zip] [--out dist-linux]
```

Requires the build dependencies below, the .NET 8 SDK, `mksquashfs` (`squashfs-tools`, or `MKSQUASHFS=...`), and Podman or Docker. Links against an Ubuntu 22.04 sysroot (glibc 2.35) and fails if any local host path leaks into the output.

- **Tag:** `v<OpenSmash version>-dragoon.<N>`. The launcher installs a release only if its tag is higher than its own. A test package needs one between two releases, such as `v0.6.4-dragoon.6.1`: with an older tag, or none, the launcher offers to replace it. Put the `.AppImage` and its `.sha256` into a normal GitHub release: one marked as a pre-release is not found.
- **Fighter icons:** with `--icons`, a zip made by [`tools/release/fighter_icons.py`](../tools/release/fighter_icons.py), the launcher has the fighters' pictures from the start. Without it, it downloads them, or shows initials.

## Native Vulkan on Linux

Linux defaults to **native Vulkan** (`renderer = auto`) on AMD, NVIDIA, and Intel GPUs:
- **Shaders:** Maxwell GPU bytecode is translated to HLSL and then to SPIR-V by OpenSmash's own translator ([`tools/hlsl_spirv.h`](../tools/hlsl_spirv.h)), with `vkd3d-shader` for the few programs it does not know. Both are linked into the program. The results are kept in `dump/shadercache/`.
- **Windowing:** Uses SDL2's Vulkan surface API across both X11 and Wayland.
- **Fast startup:** A start does not wait for shaders that are not prepared yet: they are made at their first use, and the launcher prepares all of them in the background while no game runs. Once that is done, every start loads them all before the menus. `SSBU_PREPARE_SHADERS=1` prepares them before the first frame instead.
- **Fallback:** Set `renderer = direct3d11` (or `SSBU_RENDERER=direct3d11`) to use DXVK (Direct3D 11 on Vulkan). Under `auto`, Vulkan automatically falls back to DXVK if Vulkan cannot initialize, loses the device on the current driver, or exits before 600 frames twice in a row.

## Building from source

Requires an AVX2 x86-64 CPU, Rust (`cargo`), the standard platform build dependencies ([Linux](LINUX.md), [Windows](BUILDING.md)), and the Dragoon repository checked out at `../dragoon` (or pointed to by `SSBU_DRAGOON_DIR`).

**Linux:**
```bash
bash install-opensmash.sh --dragoon
# Or if game files are already set up:
python3 tools/build_game.py --dragoon
```

**Windows:**
```bat
powershell -ExecutionPolicy Bypass -File tools\install_opensmash.ps1 -SkipBuild
deps\venv\Scripts\python.exe tools\build_game.py --dragoon
```

OpenSmash's own compiler (`tools/occ*.py`), the recompiled game's store marks and the pre-built runtime belong to a build without Dragoon: with `--dragoon` none of them is run or downloaded, and there is no big compile to wait for. The Linux build kit has no Rust, so on systems that come as an image (Bazzite, SteamOS) `install-opensmash.sh --dragoon` builds in a container.

Such a build reads the game and its update where they are, like the AppImage (`SSBU_DATA_IN_PLACE=0` or `SSBU_UPDATE_IN_PLACE=0` copies them instead; [UPDATES.md](UPDATES.md) has the details).

Subsequent builds remember the last mode (`dragoon.txt` beside `ssbu`). Pass `--no-dragoon` to switch back to static recompilation.

Manual two-step build:
```bash
python3 tools/dragoon.py dump/exefs              # modding plugins, if any
python3 tools/linux/build_linux.py --dragoon     # Linux
python3 tools/dragoon.py --windows               # Windows
```

### Cross-building for Windows on Linux

`python3 tools/dragoon.py --windows` builds `build/ssbu.exe` on Linux. Requires LLVM (`clang-cl`, `lld-link`, `llvm-lib`), `rustup target add x86_64-pc-windows-msvc`, and the MSVC CRT / Windows SDK in `deps/msvc` (matching `tools/msvc_deps.py`).

A program built this way is for others, so the names of its source files don't have this PC's folders (and user name) in them, and a program that still has them is removed. Before you give a package to others, check all of it: `python3 tools/this_pc.py <folder>` also looks into the launcher's packed files. `tools/linux/ready_made.py` does so itself.

## Environment variables

| Variable | Effect |
| :--- | :--- |
| `SSBU_DRAGOON_AHEAD=<n>` | Background precompile worker threads (default: half of logical cores, max 12; `0` disables precompile and `ran.bin` recording) |
| `SSBU_DRAGOON_MB=<n>` | JIT code cache budget in MiB (default `1536`, max `2047`; flushes and recompiles on overflow) |
| `SSBU_DRAGOON_WEIGHTS=<file>` | How often code runs, for its layout, instead of `media/dragoon.weights`; `0` for none |
| `SSBU_DRAGOON_PROFILE=<file>` | Counts how often code runs, from a test run's fight start (`SSBU_DEBUG_END` or `SSBU_DEBUG_MATCH`) to the end, for `tools/dev/dragoon_weights.py` |
| `SSBU_DRAGOON_STATUS=1` | Print JIT compile totals and timings on exit |
| `SSBU_DRAGOON_FLUSH_MS=<n>` | Stress testing: flush JIT code cache every `n` ms |
| `SSBU_DRAGOON_DIR=<path>` | Override path to the Dragoon repository during builds |

## Architecture notes

- **Memory layout:** Guest addresses map directly to host addresses. All executable code lives within 4 GiB, so NROs are placed after `sdk` rather than at `bases.txt` addresses ([`tools/dragoon.py`](../tools/dragoon.py)).
- **Execution & HLE calls** ([`runtime/dragoon.cpp`](../runtime/dragoon.cpp)): `Cpu` holds guest registers. Dragoon runs guest code until an HLE call, dispatches into the runtime, and re-enters Dragoon if HLE invokes guest callbacks.
- **Fast leaf & wrapper calls:** Pure memory leaf functions (`memcpy`, `strlen`, etc.) execute directly from JIT code (`dragoon_leaf`), as do `ORIGINAL_LAST` / `WRAPPED_LAST` hooks ([`runtime/host.h`](../runtime/host.h)). Rollback wrappers are omitted when rollback is disabled.
- **Hot and cold code:** Most of the game's code never runs, so Dragoon puts it at the end of what it compiles, where the processor does not fetch it for nothing. `media/dragoon.ran` says what five fights ran, which is mostly what every fight runs. `dump/modules/ran.bin` adds what this PC's sessions ran, such as other fighters' code or a mod's (both go by the modules' build ids). Only code that neither list has notes that it runs, which takes a little time. For a new list, play with `tools/dev/pipeline_sweep.py run --jobs 1`, then `tools/dev/dragoon_ran.py merge dump/modules/ran.bin`.
- **Code that runs in turn:** `media/dragoon.weights` says how often each part of the fight code runs and which way its branches go, so Dragoon puts what runs in turn next to each other. It comes from 83 one-minute fights with every fighter except the Miis on the nine usual legal stages. The hot code is nearly the same in all of them: weights from fights with other fighters on other stages know 99.9 % of what a fight runs, and five fights know almost as much as 83. On a Ryzen AI Max+ 395, with weights that came from neither the fight's fighters nor its stage: 17-20 % fewer instruction cache misses (L2 fills), 13-17 % fewer wrong branch guesses, and going back seven frames and catching up takes about 3-4 % less time (two fights, 6 and 11 alternating runs with and without). A frame without a rollback takes as long as before, as far as could be measured. For new weights, count fights with `SSBU_DRAGOON_PROFILE`, then `tools/dev/dragoon_weights.py make <counts>...`.
- **Call/return prediction:** Guest `BL`/`RET` map to host `CALL`/`RET` for hardware return-stack prediction.
- **Exceptions & `longjmp`:** Guest frames reside on the guest stack so the guest unwinder runs normally. Unwinding across an HLE boundary uses host C++ exceptions on Linux and SEH on Windows.
- **Flag preservation:** Base game modules (`main`, `sdk`, `subsdk0`, `lua2cpp_*`) do not pass NZCV flags across calls, so Dragoon omits cross-call flag materialization there. Mod/plugin modules keep full flag preservation (e.g. size-optimized code in HDR).
- **Dynamic hooks & code patching:** Dragoon supports hooks at any guest instruction and invalidates affected JIT regions when plugins patch guest code.
- **Threading & atomics:** Each guest thread maps 1:1 to a host OS thread with ARMv8 atomic and memory-ordering semantics preserved.

## Rollback

Mark-based rollback ([`runtime/rt_marks.h`](../runtime/rt_marks.h), [`runtime/hle_rb_marked.h`](../runtime/hle_rb_marked.h)) replaces OS write-watch page faults on both Linux and Windows:

- **256-byte store marks:** Every guest store emitted by Dragoon marks its 256-byte block in a flat mark table (`dragoon_marks`). HLE writes mark through explicit write helpers; [`tests/dragoon/guest_writes.py`](../tests/dragoon/guest_writes.py) statically enforces that `P` / `G2H` read-only pointers are never written to.
- **Fast saves & loads:** Each frame saves only marked blocks whose contents changed (~3 MB out of ~8 MB touched in a typical fight frame), scanning only 1 MiB mark pages that were actually dirtied (~390 of ~2,000 MiB). Eight background threads pre-copy ahead of the save boundary and clear unchanged marks during display wait.
- **Dropped rendering:** Queued GPU work for rolled-back frames that has not begun is discarded.
- **File reads don't hold up a save** ([`runtime/hle_fs_reads.h`](../runtime/hle_fs_reads.h), without Dragoon too): a save or load stops every guest thread, and one that read from the disk could stop only when the disk had answered. Now a helper thread reads, and the guest thread waits where it can be stopped. Files read bit by bit, such as music, are read up to 1 MiB ahead.
- **Memory overhead:** Maintaining the shadow copy adds ~2 GB of RAM when rollback is enabled.

| Variable | Effect |
| :--- | :--- |
| `SSBU_RB=0` | Disable rollback (use standard delay-based netcode) |
| `SSBU_RB_LINUX=0` | Revert Linux rollback default to opt-in (`SSBU_RB=1`) |
| `SSBU_RB_MARKS=0` | Fall back to OS write-watch dirty tracking (slower, avoids 2 GB shadow copy) |
| `SSBU_RB_NET_SAVE_EVERY=<n>` | Save interval in predicted frames (default: `1` with marks, `2` without) |
| `SSBU_RB_CUT=0` | Do not discard pending draws for rolled-back frames |
| `SSBU_RB_EARLY=0` | Disable speculative pre-save copying |
| `SSBU_RB_READS=0` | Read files on the game's own threads, as before: a save waits for the disk |
| `SSBU_RB_READ_AHEAD=0` | Do not read ahead |
| `SSBU_RB_TEST_SLOW_READS=<ms>` | Each new read in a fight takes that much longer (testing only) |
| `SSBU_RB_CHECKLOAD=3` | Verify every byte of guest memory after each save/load (slow, testing only) |

### Rollback timings

Mario vs. Fox on Battlefield, 3-frame latency, 2-frame input delay (~1 rollback every 9 frames), 900 frames, mean (min–max) across 4 alternating runs in milliseconds:

| Metric | Dragoon | Dragoon (`SSBU_RB_MARKS=0`) | Static recomp (0.6.3) |
| :--- | ---: | ---: | ---: |
| Save | 0.15 (0.14–0.15) | 2.7 (2.6–2.7) | 2.8 (2.6–3.3) |
| Load (rollback) | 0.23 (0.22–0.24) | 2.9 (2.9–2.9) | 5.6 (5.4–6.0) |
| Frame with save | 4.3 (4.1–4.4) | 7.6 (7.0–8.0) | 7.2 (6.7–7.5) |
| Rollback frame (resimulating 2 frames, median) | 6.2 (5.7–6.6) | 8.7 (8.5–8.9) | 11.7 (11.5–11.9) |

### Rollback verification
- **Cross-implementation determinism:** Dragoon vs. Dragoon and Dragoon vs. static recomp matches (direct and relayed, with artificial lag, jitter, and packet loss) matched state on every settled frame across up to 5,900 frames and 1,000 rollbacks.
- **Full-memory checks (`SSBU_RB_CHECKLOAD=3`):** 440 rollbacks (2–8 frames of latency with packet loss) on Linux and 97 rollbacks on Windows (Wine) verified byte-for-byte identical state.
- **Dropped rendering:** 386 post-rollback frames matched pixel output against `SSBU_RB_CUT=0`.

## Benchmarks

### Full game throughput (Linux x86-64 AVX2)

Mario vs. Link on Battlefield (`SSBU_SPEED=0`, `SSBU_CORES=0`), mean (min–max) of 4 alternating runs, verified identical `SSBU_FIGHT_HASH` logs. Everything under Benchmarks was measured before 0.6.4, against the recompiled code of that time:

| Metric | Dragoon | Static recomp | Dragoon / recomp |
| :--- | ---: | ---: | ---: |
| FPS (uncapped) | 326 (322–334) | 340 (333–345) | 0.96 |
| CPU time / frame | 10.8 ms (10.7–10.9) | 10.6 ms (10.4–10.9) | 1.01 |
| Guest threads / frame | 5.2 ms (5.2–5.3) | 5.1 ms (5.0–5.2) | 1.03 |
| Memory | 4.5 GB | 3.3 GB | 1.39 |
| Boot to fight | 10.8 s (10.6–11.3) | 8.6 s (8.4–8.9) | 1.26 |

With L3-separated core pinning (`SSBU_CORES`), Dragoon reaches 346 (343–351) FPS vs. 366 (358–371) FPS for static recomp. Background precompilation processes ~21–24M instructions (~40 s total CPU time across 12 low-priority threads, ~290–330 MB machine code + ~190–220 MB metadata).

### Determinism & soak coverage
- Full-roster CPU fights (all non-Mii fighters across 24 stages with items and Final Smashes) completed cleanly.
- Fixed-seed `SSBU_FIGHT_HASH` logs matched bit-for-bit across 7 fights (26 fighters, 7 stages, 49,600 lines) between Dragoon and static recomp, and across precompile on/off, 200 MB code-cache cap, and periodic 3 s cache flushes.

### Synthetic microbenchmarks (Linux x86-64 AVX2)

Mean (min–max) of 10 alternating runs in milliseconds against a `--game-dll` static recomp build:

| Benchmark | Dragoon | Static recomp | Dragoon / recomp |
| :--- | ---: | ---: | ---: |
| 400 fibers | 13.33 (11.73–17.18) | 14.37 (11.78–17.53) | 0.93 |
| CRC-32 | 12.57 (12.49–12.69) | 13.06 (12.85–13.72) | 0.96 |
| Copying | 6.02 (5.52–6.83) | 3.11 (3.02–3.33) | 1.93 |
| Unpacking | 12.35 (12.14–12.74) | 11.33 (10.22–15.31) | 1.09 |
| Sorting | 8.89 (8.66–9.20) | 7.09 (6.39–9.28) | 1.25 |
| Matrices | 1.06 (1.01–1.34) | 1.75 (1.57–2.27) | 0.61 |
| Linked list | 5.58 (5.39–5.89) | 5.95 (5.40–7.67) | 0.94 |
| Display list | 3.48 (3.03–4.29) | 2.97 (2.77–3.92) | 1.17 |
| Small interpreter | 3.68 (3.56–3.85) | 2.13 (1.91–2.83) | 1.73 |
| Skinning | 3.21 (3.08–3.41) | 5.23 (4.80–6.96) | 0.61 |
| Bouncing balls | 7.11 (6.76–8.44) | 8.50 (7.91–11.23) | 0.84 |
| Fixed-point mixing | 5.29 (5.15–5.51) | 5.55 (5.23–7.17) | 0.95 |
| Lua (cold) | 47.91 (45.82–55.66) | 42.03 (40.23–43.68) | 1.14 |
| Lua (warm, best of 3) | 46.31 (44.80–48.75) | 41.22 (39.83–42.89) | 1.12 |

## Windows build notes

`build/ssbu.exe` has been cross-built from Linux and tested under Wine (synthetic test suite, 900-frame 4-player fixed-seed fight matching Linux `SSBU_FIGHT_HASH` logs, and rollback `SSBU_RB_CHECKLOAD=3`). When running under Wine/Proton, set `SSBU_SHADER_PREWARM=0` to avoid Wine allocator contention during D3D11 prewarm. Native Windows testing is still pending.

## Synthetic test suite

[`tests/test_dragoon.py`](../tests/test_dragoon.py) builds and runs a synthetic ARM64 test program ([`tests/dragoon/`](../tests/dragoon)) with no game data required. It exercises startup, static constructors, C++ exceptions and `longjmp` across HLE calls, atomics/mutexes/condvars, fibers, dynamic NRO loading, code patches, Skyline hooks, Lua 5.3, and code-cache flushes.

External test dependencies (placed in `deps/`, git-ignored):
- `deps/aarch64/`: unpacked aarch64 static libc/libcxx/libunwind/compiler-rt headers and archives.
- `deps/lua-5.3.6/`: [Lua 5.3.6](https://www.lua.org/ftp/lua-5.3.6.tar.gz) (SHA-256 `fc5fd69bb8736323f026672b1b7235da613d7177e72558893a0bdcd320466d60`).

```bash
python3 tools/linux/build_linux.py --dragoon --out build-linux-dragoon
python3 tests/dragoon/guest_writes.py
python3 -m unittest tests.test_dragoon
```

## Known gaps

- Native Windows runtime and driver testing (verified under Wine so far).
- Extended interactive testing of World of Light, Classic Mode, >2-player rollback, and official lobbies.
- Broad mod/plugin coverage beyond HewDraw Remix (HDR) + ARCropolis + Smashline + NRO hook smoke runs.
