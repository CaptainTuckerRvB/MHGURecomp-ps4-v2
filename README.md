<p align="center">
  <img src="ps4/sce_sys/icon0.png" alt="MHGURecomp PS4" width="160">
</p>

# MHGURecomp PS4 — Monster Hunter Generations Ultimate for PlayStation 4 (`CUSA99888`)

Native PlayStation 4 homebrew port of **Monster Hunter Generations Ultimate** (Nintendo Switch v1.4.0), forked from [Fiqiri-Arifi/MHGURecomp-PS5](https://github.com/Fiqiri-Arifi/MHGURecomp-PS5) (originally built on [morerokk/MHGURecomp](https://github.com/morerokk/MHGURecomp)) and retargeted to PS4 using [iHaiDeeZ/ps4-kit](https://github.com/iHaiDeeZ/ps4-kit) (OpenOrbis toolchain with Clang 21 + libc++ 21 targeting AMD Jaguar `-march=btver2`, Mesa RADV on GNM, and `ps4_vk_wsi` VideoOut presentation).

> **Bring your own game dump:** No games, BIOS, console firmware, or decryption keys are included. Only use legally obtained backups of games you own and keys dumped from hardware you own.

## Project Status

**Early Port / Scaffolding Phase** — Forked from `MHGURecomp-PS5` and actively migrating the build system, Vulkan/WSI backend, memory budgets, and PC Helper compilation pipeline to PS4 (`ps4-kit`). Expect incomplete builds and unverified runtime behavior until the checklist items below are completed.

## Porting Goals

- **1080p60 Target on PS4 Hardware:** Render smoothly on PS4's Liverpool GCN 1.1 GPU via `ps4-kit`'s Mesa RADV driver and `ps4_vk_wsi` VideoOut swapchain (with optional 720p/900p scaling modes for base PS4 performance headroom).
- **PS4 Memory Ceiling Compliance:** Fit all RADV/DMEM pools, shader caches, and the `mhgugame.so` runtime span comfortably within PS4's ~4.5–5 GiB userland flexible memory budget (down from PS5's 7.5 GiB DMEM assumptions).
- **Zero-Game-Code Split Architecture:** Preserve the clean-room `eboot.bin` (`0` `T f_*` symbols) + locally compiled `/data/mhgu/mhgugame.so` (`-march=btver2` ELF64 `ET_DYN` module) design.
- **Turnkey `.pkg` & PC Helper Workflow:** Deliver a standard PS4 `.pkg` (`param.sfo` + `eboot.bin`) alongside an updated Windows/Linux PC Helper that cross-compiles `mhgugame.so` for PS4 and syncs saves/mods over FTP or USB.

## Features (Inherited & Target)

- **1080p60 / 720p–900p Output:** `ps4_vk_wsi` VideoOut presentation locked to 60 Hz without PS5 4K/120 Hz or HDR10 (`BT.2020 PQ`) dependencies.
- **Full-Screen First-Time Setup Page:** Launching `CUSA99888` before transferring game files displays an on-screen status checklist (`/data/mhgu/mhgugame.so`, `exefs/main`, `romfs/nativeNX`) and setup instructions (Triangle to re-check, Cross/Circle to exit).
- **PlayStation 4 System Keyboard & ImGui OSK:** Uses PS4 `libSceImeDialog` for chat and naming prompts, with an automatic ImGui DualShock 4 OSK fallback.
- **Online Multiplayer (LDN Relay):** Retains the UDP RFC 1035 DNS resolver (`ps4/shims.c`) for cross-compatible Local Play hubs.
- **Mods & DualShock 4 Controls:** Supports RomFS texture packs and Forge `.nro` plugins, optional World/Wilds weapon controls, and dynamic lossless BC3 A/B face-button glyph swap when `confirm_on_x` is enabled.
- **PS4 Module Build (in Progress):** The core compilation path targets the PS4 FreeBSD triple and `btver2` using ps4-kit/OpenOrbis; Windows builds require WSL2. The inherited Helper GUI, FTP, USB, and save-transfer flows are not yet ported.

### Split Zero-Game-Code Architecture

`eboot.bin` contains **zero** lifted game functions (`0` `T f_*` symbols). At startup it dynamically loads `/data/mhgu/mhgugame.so` (built locally on your PC from your own Switch v1.4.0 dump) through a W^X ELF64 `ET_DYN` loader (`ps4/module_loader.cpp`).

## Porting To-Do Checklist

### 1. Build System & Toolchain (`ps4-kit`)
- [ ] Replace `PS5_PayloadSDK` / `PS5_Vulkan` CMake toolchain files with `ps4-kit` (`ps4-kit-toolchain.cmake` and `ps4-kit.cmake` using Clang 21 + libc++ 21).
- [ ] Set target CPU flags to AMD Jaguar (`-march=btver2 -mtune=btver2`) across host runtime and shims.
- [ ] Port the copied `ps4/` platform sources and replace their PS5-specific build scripts and runtime dependencies.
- [ ] Complete the PC Helper migration: its core now targets `x86_64-pc-freebsd12-elf` / `btver2` with ps4-kit, but the GUI, packaging assets, FTP, and USB deployment paths remain PS5-derived.

### 2. Graphics, VideoOut & Memory
- [ ] Swap `PS5_Vulkan` / `PS5_Mesa` initialization for `ps4-kit`'s Mesa RADV on GNM and `ps4_vk_wsi` VideoOut swapchain.
- [ ] Strip PS5 4K/120 Hz auto-detect (`attribute3` `0x80040`) and HDR10 (`BT.2020 PQ` / `SUPPORT_HDR`) code paths; lock swapchain defaults to 1080p60 (with optional 720p/900p scaling).
- [ ] Resize DMEM, RADV descriptor/staging pools, and allocator arenas (`dlmalloc` via `ps4_kit.h`) to stay under PS4's ~4.5–5 GiB userland memory limit.
- [ ] Verify RADV pipeline/shader cache persistence under `/data/mhgu/cache` on GCN 1.1 hardware.

### 3. OS Runtime, Input & Audio
- [x] Port `ps4/shims.c`, `ps4/filesystem.c`, and `ps4/module_loader.cpp` to ps4-kit APIs (`ps4_kit_io.h`, `ps4_kit.h`) with W^X `mmap`/`mprotect` loading for `mhgugame.so`.
- [ ] Map DualShock 4 inputs via `libScePad` and remove DualSense-only haptics/triggers/gyro typing assumptions.
- [ ] Wire up PS4 `libSceImeDialog` (or default cleanly to the ImGui DualShock 4 OSK fallback).
- [ ] Verify audio output via `libSceAudioOut` and LDN UDP DNS relay networking on PS4.

### 4. Packaging & Hardware Verification
- [ ] Generate PS4 `param.sfo` (`CUSA99888`) and integrate `ps4-kit`'s `.pkg` packaging script (`scripts/make-pkg.sh`).
- [ ] Verify clean boot to the first-time setup checklist screen on a jailbroken PS4 (FW 9.00 / 11.00 / 12.02).
- [ ] Test full in-game boot, shader compilation/caching, framerate pacing, save import/export, and LDN multiplayer on real PS4 hardware.
- [ ] Update `AGENTS.md`, `CREDITS.md`, `THIRD_PARTY_NOTICES.md`, and `SOURCES.txt` to reflect PS4 `ps4-kit` dependencies.

## Quick Start (Target Workflow)

1. Download the latest **MHGU-PS4-Helper** for Windows or Linux from **Releases** (once built) and install the `MHGURecomp-PS4` (`CUSA99888`) `.pkg` on your jailbroken PS4.
2. Launch `MHGU-PS4-Helper` and point it at your legally dumped Switch v1.4.0 game files (`exefs` + `romfs`, or `.nsp`/`.xci` + `prod.keys`).
3. Build `mhgugame.so` with the PS4-configured Helper core and transfer it manually; the inherited FTP/USB UI is still PS5-specific.
4. Launch **MHGURecomp PS4** (`CUSA99888`) on your PS4.

## Building from Source

Fetch the pinned runtime and apply the PS4 loader adaptation with `scripts/fetch-upstream.sh`.
Install `ps4-kit`, OpenOrbis, Clang 21, and the ps4-kit sysroot. `ps4/link-title.sh` contains the
intended configure/build/package flow, but cannot produce a title until the excluded PS5-derived
graphics, input, audio, startup, and system-keyboard sources have PS4 implementations.

## Documentation & Credits

- **Upstream PS5 Port:** [Fiqiri-Arifi/MHGURecomp-PS5](https://github.com/Fiqiri-Arifi/MHGURecomp-PS5)
- **Upstream PC Recompilation:** [morerokk/MHGURecomp](https://github.com/morerokk/MHGURecomp)
- **PS4 SDK & Mesa RADV Stack:** [iHaiDeeZ/ps4-kit](https://github.com/iHaiDeeZ/ps4-kit)
- **Human-readable credits & file-by-file provenance:** [CREDITS.md](CREDITS.md)
- **Agent / developer guide:** [AGENTS.md](AGENTS.md)
- **Licenses & exact upstream pins:** [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) and [SOURCES.txt](SOURCES.txt)

*PlayStation and DualShock are registered trademarks of Sony Interactive Entertainment Inc. This project is an independent, unofficial homebrew effort and is not affiliated with or endorsed by Sony or Capcom.*
