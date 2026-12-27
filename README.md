# OunceVault v2.0.0-b1 (Switch 2)

All-in-one offline USB-C game, mod, save and custom cover manager for Nintendo Switch 2 running **kaiHEN**.

**Port made by CATLANTERN with Grok Bot**

OunceVault is built for a console that stays **100% offline**: no Wi-Fi, and no need to pull out the microSD card. Files move over a single USB-C cable through the built-in MTP server (`OunceVault MTP`, exposed to OpenMTP and to the Mac companion below).

## Features

### Offline USB-C workflow
- Built-in MTP server (`libhaze` + `ov_mtp.cpp`) with 64-bit streaming, so single files larger than 4 GB transfer correctly.
- Browse and manage internal NAND (`user:/`) and the SD card from one 1280×720 interface.
- NAND writes made by OunceVault are confined to the safety zone `user:/project_spider/` (see `source/ov_safety.c`).

### Direct USB-C `.nup` streaming + Mac companion
- Stream a native Switch 2 `.nup` dump from the computer over USB-C straight to HOME, without first copying the whole dump onto NAND or SD (so no double free space is needed).
- The Mac companion lives in [`tools/mac-companion/`](tools/mac-companion/) and is released as `OunceVault-MTP-Mac.zip`: a Python MTP engine, a local web UI (`OunceVault MTP.app` / `Start OunceVault MTP.command`) and a CLI (`ov_mtp_cli.py`).

### Standalone update `.nsp` installer
- Install a standalone game update `.nsp` onto a title that is already on the HOME screen, without keeping the original base dump on the console.

### LayeredFS & `nx2-flow` mod installer
- Drop a mod folder or a `.zip` (including ZIP64 archives larger than 4 GB) over USB-C into `user:/project_spider/mods/`, `sdmc:/switch/ouncevault/mods/` or `sdmc:/mods/`.
- Recognised layouts: `atmosphere/contents/<TitleID>/...`, `kaihen/contents/<TitleID>/...`, `contents/<TitleID>/...`, `<TitleID>/...`, plain `romfs/` or `exefs/` (with an in-app HOME game picker), and `nx2-flow` packs (`nx2-flow/<TitleID>/mods/...`, `modsets/<name>/...`, `exefs_patches/...`). Files are installed into `sdmc:/kaihen/contents/<TitleID>/`.
- macOS junk (`.DS_Store`, `._*`, `__MACOSX/`, ...) is skipped automatically.
- 4 MiB chunked I/O with file pre-allocation; the progress screen is redrawn at most a few times per second and shows the current MB/s. `B` cancels.
- SeedSwap files (`exefs.seedswap`, `standin.seedswap`, `romfs.replace`) are never overwritten or deleted.
- Each installed mod gets a manifest in `sdmc:/switch/ouncevault/mod_manifests/`, so it can be toggled on/off or uninstalled cleanly.
- In the `kaiHEN` tab, `ZL` / `ZR` switch between `Plugins`, `Installed Mods` and `Install Mods`.

### Custom game covers with live preview
- Apply a JPEG or PNG cover to any installed game, with a live preview in the app.
- Switch 2 titles (`0400...`) get a native **384×384** baseline JPEG; Switch 1 titles (`0100...`) get **256×256**.
- The control cache is invalidated with `ns` command 404 before the `ApplicationRecord` is pushed again, so HOME redraws the new tile. If a tile still looks stale, opening *All Software* or launching and closing the game refreshes it.

### 3-tab Save Data Manager
- **Backup** the current game's saves to NAND (`user:/project_spider/saves/`, reachable over USB-C) or to SD.
- **Restore** from backups for that game.
- **Find Everywhere** scans live HOS system NAND saves (including orphaned saves from other Title IDs) plus NAND, SD, JKSV and Checkpoint backups, and makes a safety backup before restoring.

### Touchscreen and controller
- Full handheld touch controls: tap top tabs, sub-tabs, bottom action buttons and modal buttons; swipe to scroll lists; tap once to select a row and tap again to activate it.
- Joy-Con / controller input works as before.

### Forwarders, NAND `.nro` launcher, kaiHEN plugins
- Manage `.nro` apps stored on NAND, HOME forwarders, and kaiHEN plugins (including the LayeredFS mod toggle) from the same interface.

## Install

1. Download `OunceVault_v2b.nro` from the [Releases](https://github.com/345688646789-ui/ounce-vault/releases) page.
2. Copy it over USB-C (OpenMTP) to `user:/project_spider/apps/` or to `sdmc:/switch/`.
3. Launch it from kaiHEN / the homebrew loader.
4. Optional: download `OunceVault-MTP-Mac.zip`, unpack it on the Mac and start `OunceVault MTP.app`. Python 3 and `libusb` are required; `pyusb` is installed into a local `.venv` on first launch. See [`tools/mac-companion/README.txt`](tools/mac-companion/README.txt).

Some operations (encrypted `.nsp` updates, DLC, rebuilding a game's Control data for covers) need your own console keys at `sdmc:/switch/prod.keys` or `sdmc:/switch/ouncevault/prod.keys`.

## Build

Requirements: [devkitPro](https://devkitpro.org/) with **devkitA64**, **libounce** (Switch 2 support) and the Switch 2 portlibs used by the Makefile (`libhaze` is vendored in `third_party/libhaze`, with a prebuilt `build_sw2/libhaze.a`).

The Makefile also expects extra dependency headers/libraries in `DEPS_DIR` (default `/workspace/ounce-vault/reference/build-audit/deps`, providing zstd, zlib and json-c for the target). Point it at your own copy if needed:

```sh
export DEVKITPRO=/opt/devkitpro
make DEPS_DIR=/path/to/deps
```

The result is `OunceVault_v2b.nro`. `make clean` removes `build/` and the intermediate files.

Host-side tests live in `host/` (`host_test.c`, `modinst_test.c`, `touch_test.c`) and build with the host compiler against the shims in `host/`.

## Repository layout

- `source/`, `include/` — OunceVault application code
- `seedswap_engine/` — SeedSwap v1.13.0 engine (GPL-2.0-only, see `seedswap_engine/LICENSE-SeedSwap-GPLv2`)
- `third_party/libhaze/` — MTP library
- `vendor/` — vendored third-party code (stb, lz4, sha256, ...)
- `tools/mac-companion/` — macOS MTP companion source
- `host/` — host test shims and UI preview renders
- `icon.jpg` — Forest Damask homebrew icon

## Disclaimer

OunceVault does not include or distribute any games, game files, console keys, or copyrighted assets. You need your own `prod.keys` and backups of games you legally own. Use at your own risk.
