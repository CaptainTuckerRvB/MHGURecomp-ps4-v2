<p align="center">
  <img src="ps4/sce_sys/icon0.png" alt="MHGURecomp PS4" width="160">
</p>

# MHGURecomp PS4 — Monster Hunter Generations Ultimate for PlayStation 4 (`CUSA99888`)

Native PlayStation 4 homebrew port of **Monster Hunter Generations Ultimate** (Nintendo Switch v1.4.0), forked from [Fiqiri-Arifi/MHGURecomp-PS5](https://github.com/Fiqiri-Arifi/MHGURecomp-PS5) (originally built on [morerokk/MHGURecomp](https://github.com/morerokk/MHGURecomp)) and retargeted to PS4 using [iHaiDeeZ/ps4-kit](https://github.com/iHaiDeeZ/ps4-kit) (OpenOrbis toolchain with Clang 21 + libc++ 21 targeting AMD Jaguar `-march=btver2`, Mesa RADV on GNM, and `ps4_vk_wsi` VideoOut presentation).

> **Bring your own game dump:** No games, BIOS, console firmware, or decryption keys are included. Only use legally obtained backups of games you own and keys dumped from hardware you own.

## Project Status

**Active Porting — Runtime & WSI/Platform Bring-Up** — Forked from `MHGURecomp-PS5` and moved past initial directory scaffolding:
- **Completed / Scaffolded:** Pinned upstream `morerokk/MHGURecomp` (`7f9fcd6b0014a529e50f81f17e6efb326a89cc2c`) fetch script and PS4 `gamelib.c` dynamic loader patch; `ps4/shims.c`, `ps4/filesystem.c`, W^X `ps4/module_loader.cpp`, and watchdog ported to `ps4-kit` APIs; `ps4/tools/build-game-module.sh` (`btver2`) and `ps4/link-title.sh` (`eboot.bin` + `.pkg`) updated; CMake configured with and without fetched upstream sources.
- **In Progress:** Porting the remaining excluded runtime files (`vulkan_surface_ps5.c` -> `ps4_vk_wsi` 1080p60 SDR, `platform_ps5.c` & `native_platform.c` -> OpenOrbis/DualShock 4/audio, `ime_ps5.c` -> PS4 IME/ImGui OSK, and `main_ps5.c` -> startup/setup checklist) and wiring them into CMake.
- **Pending:** End-to-end build verification with a local `ps4-kit` sysroot/toolchain, real PS4 hardware testing, and retargeting the PC Helper GUI + FTP/USB deployment for `CUSA99888`.

- ON HOLD FOR THE HOLIDAYS, TBC JAN 1 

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
- **All-in-One Windows & Linux PC Helpers:** Self-contained Win32 `.exe` and standalone Linux x64 bundle with portable LLVM — compiles `/data/mhgu/mhgugame.so` locally from your Switch v1.4.0 dump (zero WSL2 required), manages optional mods, transfers over FTP or USB, and includes 1-click **Export Save / Import Save** (with all Forge mod plugin `.ini`s and backups).

### Split Zero-Game-Code Architecture

`eboot.bin` contains **zero** lifted game functions (`0` `T f_*` symbols). At startup it dynamically loads `/data/mhgu/mhgugame.so` (built locally on your PC from your own Switch v1.4.0 dump) through a W^X ELF64 `ET_DYN` loader (`ps4/module_loader.cpp`).

## Porting To-Do Checklist

### 1. Build System, Upstream & Toolchain (`ps4-kit`)
- [x] Pin upstream `morerokk/MHGURecomp` (`7f9fcd6b0014a529e50f81f17e6efb326a89cc2c`) fetch script and apply PS4 `gamelib.c` loader adaptation.
- [x] Update `ps4/tools/build-game-module.sh` (`-march=btver2` / OpenOrbis) and `ps4/link-title.sh` (`eboot.bin` + `.pkg` flow).
- [x] Configure CMake cleanly both with and without fetched upstream sources while `ps4-kit` is absent.
- [ ] Run a full `ps4-kit` sysroot/toolchain build and verify `0` `T f_*` symbols in `eboot.bin`.
- [ ] Retarget the PC Helper's bundled LLVM target triple and flags to cross-compile `mhgugame.so` for PS4 (`btver2`) and update FTP/USB deployment for `CUSA99888`.

### 2. Graphics, VideoOut & Memory
- [ ] Port `ps4/vulkan_surface_ps5.c` to `ps4_vk_wsi` (`libSceVideoOut`) and strip PS5 4K/120 Hz (`attribute3` `0x80040`) and HDR10 (`BT.2020 PQ`) paths; lock swapchain defaults to 1080p60 (with optional 720p/900p scaling).
- [ ] Resize DMEM, RADV descriptor/staging pools, and allocator arenas (`dlmalloc` via `ps4_kit.h`) to stay under PS4's ~4.5–5 GiB userland memory limit.
- [ ] Verify RADV pipeline/shader cache persistence under `/data/mhgu/cache` on GCN 1.1 hardware.

### 3. OS Runtime, Input & Audio
- [x] Port `ps4/shims.c`, `ps4/filesystem.c`, W^X `ps4/module_loader.cpp`, and watchdog to `ps4-kit` APIs.
- [ ] Port `ps4/platform_ps5.c` and `ps4/native_platform.c` to PS4 OpenOrbis (`libScePad` DualShock 4, `libSceAudioOut`, system lifecycle) and enable in CMake.
- [ ] Port `ps4/ime_ps5.c` to PS4 `libSceImeDialog` (with ImGui DualShock 4 OSK fallback) and `ps4/main_ps5.c` to PS4 startup/setup checklist.
- [ ] Verify audio output and LDN UDP DNS relay networking on PS4.

### 4. Packaging & Hardware Verification
- [ ] Generate PS4 `param.sfo` (`CUSA99888`) and finalize `ps4-kit`'s `.pkg` packaging flow (`scripts/make-pkg.sh` / `link-title.sh`).
- [ ] Verify clean boot to the first-time setup checklist screen on a jailbroken PS4 (FW 9.00 / 11.00 / 12.02).
- [ ] Test full in-game boot, shader compilation/caching, framerate pacing, save import/export, and LDN multiplayer on real PS4 hardware.
- [ ] Update `AGENTS.md`, `CREDITS.md`, `THIRD_PARTY_NOTICES.md`, and `SOURCES.txt` to reflect PS4 `ps4-kit` dependencies.

## Quick Start (Target Workflow)

1. Download the latest **MHGU-PS4-Helper** for Windows or Linux from **Releases** (once built) and install the `MHGURecomp-PS4` (`CUSA99888`) `.pkg` on your jailbroken PS4.
2. Launch `MHGU-PS4-Helper` and point it at your legally dumped Switch v1.4.0 game files (`exefs` + `romfs`, or `.nsp`/`.xci` + `prod.keys`).
3. Click **Build & Deploy All** to transfer `/data/mhgu/mhgugame.so` and assets over FTP or **Stage to USB** for offline transfer.
4. Launch **MHGURecomp PS4** (`CUSA99888`) on your PS4.

## Documentation & Credits

- **Upstream PS5 Port:** [Fiqiri-Arifi/MHGURecomp-PS5](https://github.com/Fiqiri-Arifi/MHGURecomp-PS5)
- **Upstream PC Recompilation:** [morerokk/MHGURecomp](https://github.com/morerokk/MHGURecomp)
- **PS4 SDK & Mesa RADV Stack:** [iHaiDeeZ/ps4-kit](https://github.com/iHaiDeeZ/ps4-kit)
- **Human-readable credits & file-by-file provenance:** [CREDITS.md](CREDITS.md)
- **Agent / developer guide:** [AGENTS.md](AGENTS.md)
- **Licenses & exact upstream pins:** [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) and [SOURCES.txt](SOURCES.txt)

*PlayStation and DualShock are registered trademarks of Sony Interactive Entertainment Inc. This project is an independent, unofficial homebrew effort and is not affiliated with or endorsed by Sony or Capcom.*
