# OSU-Dragoon

**Dragoon** is a generalized, MIT-licensed optimizing JIT compiler library written in Rust for emulators and native runtimes that demand **high performance, low latency, and fast deterministic rollback** (targeting x86-64 from MIPS/R4300, PowerPC, and AArch64 guests, with first-class store-marking built directly into generated code).

**This repository is Dragoon's first full-scale target:** a fork of [OpenSmash-Ultimate](https://github.com/OpenSmash-Ultimate/OpenSmash-Ultimate) that replaces upstream's static C recompiler with Dragoon while keeping the Switch HLE runtime (Vulkan/Direct3D 11 graphics, audio, controllers and GameCube adapters, ARCropolis/Skyline modding, and rollback netplay).

> [!IMPORTANT]
> **This repository does not contain the game.** It holds no game files, keys, firmware, or saves, and never will. You need your own copy of *Super Smash Bros. Ultimate* (version **13.0.5**) and keys dumped from your own Nintendo Switch.

## Why Dragoon beats static recompilation here

Replacing AOT C recompilation with Dragoon fundamentally changes setup, distribution, modding, and rollback performance:

- **Seconds to set up instead of hours — ~1 GB disk instead of ~60 GB.**
  Upstream generates gigabytes of C, installs a full Clang/LLVM compiler toolchain, decrypts the 14 GB base NCA, writes a 3.6 GB `romfs_patch.bin`, extracts 98 fighter NROs, and compiles for 30 minutes to several hours. This fork ships the runtime pre-built, reads both your base game and 13.0.5 update **in place** via `romfs.crypt`, loads fighter NROs on demand from memory, and sets itself up in seconds.
- **~18× faster rollback saves & ~24× faster rollback loads — built into the JIT.**
  Dragoon instruments guest writes directly into a 256-byte mark table (`dragoon_marks`), eliminating OS page-protection faults (`GetWriteWatch` / `userfaultfd`) and working identically on Linux and Windows. In measured rollback fights ([docs/DRAGOON.md#rollback](docs/DRAGOON.md#rollback)):
  - **Save:** **0.15 ms** vs **2.8 ms** upstream (~18× faster)
  - **Load:** **0.23 ms** vs **5.6 ms** upstream (~24× faster)
  - **Rollback frame (median, resimulating 2 frames):** **6.2 ms** vs **11.7 ms** upstream
  - Plus Brawl Online–style automatic input delay, continuous GGPO-style time sync, mid-match delay adjustment, and solo rollback against vanilla netcode.
- **Near-native throughput & exact determinism.**
  Runs at near the same speed as the recompiled code, compiles ahead on low-priority background threads, and remembers what ran (`ran.bin`) for warm starts and a tighter code layout. Produces bit-identical logs and plays online rollback matches directly against both Dragoon and statically recompiled opponents.
- **Instant modding, Skyline hooks, and HDR.**
  Upstream requires regenerating and recompiling C for inline hooks, code patches, and newly added plugins. Under Dragoon, function hooks, inline hooks, and code patches take effect immediately, fighter NROs load straight from guest memory on `nn::ro::LoadModule`, and standard modding plugins are fetched lazily only if you enable mods or HDR (supported on Linux too).

See [docs/DRAGOON.md](docs/DRAGOON.md) for architecture details, full benchmark tables, and tuning environment variables.

## Quick start

### Linux (ready-made AppImage)

Requires x86-64 with **AVX2**, a **Vulkan** driver, Ubuntu 22.04 or newer, and your own copy of the game (13.0.5) plus `prod.keys` / `title.keys`. Nothing is compiled or installed system-wide.

1. Make `OpenSmash-x86_64.AppImage` executable and launch it. It unpacks into `~/.local/share/OpenSmash` (`OPENSMASH_HOME` overrides the location) and opens the launcher.
2. If your game and keys are in an emulator's folders (yuzu, its forks, Ryujinx, Flatpak installs too), the launcher finds them and sets itself up. Otherwise choose the two folders. (Firmware, for the Switch's own fonts, is optional and in the settings.)
3. Click **Play Now**.

The game is read directly from your own `.nsp`/`.xci`/`.nca` files while playing, so leave them where they are (if you move them, the launcher guides you back to setup). Updates are checked and applied automatically from [GitHub Releases](https://github.com/AlephZeroChill/osu-dragoon/releases) in **Settings → Update** (with SHA-256 verification), or by running a newer AppImage; your saves, mods, and settings stay intact.

To build the AppImage yourself from git: `python3 tools/linux/ready_made.py` (needs the .NET 8 SDK, `mksquashfs`, and Podman or Docker; see [docs/DRAGOON.md#the-appimage](docs/DRAGOON.md#the-appimage)).

### Building from source (Linux & Windows)

Requires x86-64 with **AVX2**, Rust (`cargo`), and the Dragoon repository checked out beside this folder as `../dragoon` (or pointed to by `SSBU_DRAGOON_DIR`).

**Linux:**
```bash
bash install-opensmash.sh --dragoon
```
Or, if game files are already set up:
```bash
python3 tools/build_game.py --dragoon
```

**Windows (or cross-building `ssbu.exe` on Linux):**
```bat
powershell -ExecutionPolicy Bypass -File tools\install_opensmash.ps1 -SkipBuild
deps\venv\Scripts\python.exe tools\build_game.py --dragoon
```
See [docs/DRAGOON.md#cross-building-for-windows-on-linux](docs/DRAGOON.md#cross-building-for-windows-on-linux) for cross-building `build/ssbu.exe` from Linux.

**Static recompilation fallback:** Pass `--no-dragoon` to build the statically recompiled executable instead (required on SSE4.2-only x86-64 CPUs and macOS Apple Silicon; see [docs/BUILDING.md](docs/BUILDING.md) and [docs/MACOS.md](docs/MACOS.md)).

## Features

- **Dragoon JIT runtime:** Generalized optimizing ARM64 → x86-64 JIT with low-priority background precompilation, warm starts from what earlier sessions ran (`ran.bin`), on-demand NRO loading, and built-in write-mark instrumentation.
- **Online & rollback netplay:** Regional official lobbies (EU, NA East, South America; **Auto** picks the fastest), private/LAN rooms with room codes, Discord/account sign-in, GSP & mastery leaderboards, sub-millisecond mark-based rollback with automatic input delay, and solo rollback against vanilla netcode ([docs/MULTIPLAYER.md](docs/MULTIPLAYER.md)).
- **Low-latency rendering:** Draws after the logic frame without queuing extra frames behind presentation, supports 120/240 Hz on Linux, native **Vulkan** by default on both Linux and Windows (with Direct3D 11 / DXVK fallback), ultrawide support ([docs/ULTRAWIDE.md](docs/ULTRAWIDE.md)), and non-blocking async shader compilation with optional background pre-compilation.
- **Complete save out of the box:** All base fighters and stages are unlocked from the very first launch ([docs/DLC-AND-UNLOCKS.md](docs/DLC-AND-UNLOCKS.md)).
- **Mods & HDR:** Built-in Avalonia launcher and mod manager supporting ARCropolis mods, Skyline plugins, custom fighters, and one-click HewDraw Remix (HDR) setup on Windows and Linux ([docs/SKYLINE.md](docs/SKYLINE.md)).
- **Controllers & UI languages:** SDL3/SDL2 gamepads, direct GameCube adapter support via libusb, keyboard remapping, and localized UI in English, Simplified Chinese, Japanese, Korean, Spanish, French, and German ([docs/LOCALIZATION.md](docs/LOCALIZATION.md)).

## Status & known limitations

- **Linux x86-64** is the primary tested platform (automated full-roster fights, HDR fights, rollback matches against Dragoon and recompiled builds, and AppImage packaging).
- **Windows x86-64** (`build/ssbu.exe`) has been cross-built and verified under Wine (made-up game, deterministic fights, and rollback state checks), but has not been extensively tested on native Windows yet.
- **Official lobbies, Quickplay, >2-player rollback, and long interactive sessions** have limited human testing compared to automated soak/determinism runs. See [docs/DRAGOON.md#known-gaps](docs/DRAGOON.md#known-gaps).

## Documentation

| Guide | Covers |
| :--- | :--- |
| [Dragoon guide](docs/DRAGOON.md) | How the JIT works, AppImage builds, rollback marks, benchmarks, and settings |
| [Installation guide](docs/INSTALL.md) | Standard setup, updates, mods, and going online |
| [Building from source](docs/BUILDING.md) | Manual setup and compiling from source |
| [Linux](docs/LINUX.md) · [macOS](docs/MACOS.md) | Platform-specific setup, Steam Deck / Game Mode, and launchers |
| [Playing](docs/PLAYING.md) | Controls, display/latency settings, saves, screenshots, and reports |
| [Multiplayer](docs/MULTIPLAYER.md) | Online lobbies, rollback netplay, private rooms, and LAN |
| [Mods & Skyline plugins](docs/SKYLINE.md) | ARCropolis mods, Skyline plugins, and HDR |
| [DLC & unlocks](docs/DLC-AND-UNLOCKS.md) | Adding DLC and complete-save behavior |
| [The 13.0.5 update](docs/UPDATES.md) | Supported game dumps and in-place update patching |
| [Technical guide](docs/TECHNICAL.md) | Runtime architecture, recompiler, and tooling |

## For developers

### Running tests

All source-only tests use synthetic data and require no game files:

```bash
# Python unit tests
python3 -m pip install -r tests/requirements-dev.txt
python3 -m unittest discover -s tests -v

# Dragoon runtime build, write-mark safety check, and made-up ARM64 game suite
python3 tools/linux/build_linux.py --dragoon --out build-linux-dragoon
python3 tests/dragoon/guest_writes.py
python3 -m unittest tests.test_dragoon -v

# Desktop Avalonia launcher tests (.NET 8 SDK)
dotnet run --project tests/desktop/OpenSmash.Tests.csproj
```

> [!WARNING]
> Never post game files, keys, saves, or generated game code in issues or pull requests. Review logs and crash reports before sharing them, as they may contain local paths, player names, or IP addresses.

## License

OpenSmash-Ultimate is free software under the GNU General Public License, version 3 or (at your option) any later version: **GPL-3.0-or-later** ([`LICENSE`](LICENSE)). Third-party components keep their own licenses ([`NOTICE.md`](NOTICE.md)); Dragoon itself lives in its own repository under the MIT license.
