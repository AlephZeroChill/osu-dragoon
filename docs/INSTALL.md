# Installing OSU-Dragoon

[← README](../README.md) · [Dragoon guide](DRAGOON.md) · [Linux](LINUX.md) · [Playing](PLAYING.md) · [Multiplayer](MULTIPLAYER.md) · [Mods](SKYLINE.md)

Quickest path from download to playing. Nothing in this repository or its releases contains game data, keys, firmware, or saves.

> [!IMPORTANT]
> You need your own copy of *Super Smash Bros. Ultimate* dumped from your own Nintendo Switch, along with `prod.keys` and `title.keys`. Version **13.0.5** is required: either base game + 13.0.5 update `.nsp` side by side, an existing yuzu/Ryujinx installation with 13.0.5 installed, or a merged 13.0.5 dump ([supported formats](UPDATES.md#what-counts-as-1305)). Switch firmware (`.nca`) is optional for console and CJK fonts.

## Requirements

- **CPU:** x86-64 with **AVX2** (for Dragoon JIT; SSE4.2-only CPUs and Apple Silicon require the static recompilation build in [BUILDING.md](BUILDING.md) / [MACOS.md](MACOS.md)).
- **GPU:** Vulkan 1.1+ driver (AMD, NVIDIA, or Intel). Native Vulkan is used by default on Linux and Windows, with Direct3D 11 / DXVK fallback.
- **OS:** Linux (Ubuntu 22.04 / glibc 2.35 or newer) or 64-bit Windows 10/11.
- **Disk space:** ~1 GB free (game files and the 13.0.5 update are read in place).

## Linux (AppImage — Recommended)

1. Download **`OpenSmash-x86_64.AppImage`** from [GitHub Releases](https://github.com/AlephZeroChill/osu-dragoon/releases/latest) (verify against `.sha256` if desired).
2. Make it executable and launch it:
   ```bash
   chmod +x OpenSmash-x86_64.AppImage
   ./OpenSmash-x86_64.AppImage
   ```
   (If your system lacks FUSE, run with `APPIMAGE_EXTRACT_AND_RUN=1`.)
   It unpacks into `~/.local/share/OpenSmash` (`OPENSMASH_HOME` overrides this) and opens the launcher.
3. If your game and keys are in an emulator's folders (yuzu, its forks, Ryujinx, Flatpak installs too), the launcher finds them and sets itself up. Otherwise choose your **Game files** folder and your **Keys** folder; setup starts by itself.
   - Setup takes a few seconds. It reads your game and its 13.0.5 update where they are.
   - Leave your game files there; if you move them later, set up again from **Settings → Manage Install → Update**.
   - Your name for online play, and the optional firmware for your console's own fonts, are in the settings.
4. Choose a way to play, then **Play**.

## Building from source (Linux & Windows)

Requires Rust (`cargo`), the Dragoon repository checked out at `../dragoon` (or `SSBU_DRAGOON_DIR`), and platform build tools ([Linux](LINUX.md), [Windows](BUILDING.md)).

**Linux:**
```bash
bash install-opensmash.sh --dragoon
```

**Windows:**
```bat
powershell -ExecutionPolicy Bypass -File tools\install_opensmash.ps1 -SkipBuild
deps\venv\Scripts\python.exe tools\build_game.py --dragoon
```

See [DRAGOON.md](DRAGOON.md#building-from-source) for manual build steps and cross-building `build/ssbu.exe` from Linux.

## Updating

- **Shipped AppImage / binary builds:** Open **Settings → Manage Install → Update** (or accept the startup prompt). The launcher checks [GitHub Releases](https://github.com/AlephZeroChill/osu-dragoon/releases), verifies SHA-256 checksums, and updates the installation in place while keeping your saves, mods, and settings.
- **Source checkouts:** Pull the latest commits with `git pull` and rebuild with `python3 tools/build_game.py --dragoon`.

## Mods & Online

- **Mods:** Manage GameBanana mods, local `.zip` archives, conflict checks, mod lists, and one-click HDR installation in the launcher's **Mods** and **Play** views. ARCropolis, Smashline 2, `lib_paramconfig`, and CSK Collection are built into the runtime — do not install separate copies. See [SKYLINE.md](SKYLINE.md).
- **Online:** Configure your display name, lobby mode, and server region in **Settings → Online** or in-game (<kbd>Esc</kbd> → **Online**). All players need game version 13.0.5, OpenSmash 0.6.4 or newer (this fork's or the original), and the same mods. See [MULTIPLAYER.md](MULTIPLAYER.md).

## Troubleshooting

- Check `build/opensmash-play.log` / `build/play.log` and `build/logs/installer_window.log` (review for local paths or IPs before sharing).
- If Vulkan hits a driver issue on your GPU, switch to **Settings → Display & Graphics → Renderer → Direct3D 11** (or set `SSBU_RENDERER=direct3d11`).
- See [BUILDING.md](BUILDING.md) for manual setup or static recompilation (`--no-dragoon`).
