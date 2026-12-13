# MHGURecomp-PS5 (`PPSA99888`)

**MHGURecomp-PS5 is a passion project, not a piracy project.**

> **NO WARRANTY:** This software is provided **"AS IS"**, with **ABSOLUTELY NO WARRANTY** of any kind, express or implied, including but not limited to merchantability, fitness for a particular purpose, or non-infringement. Use entirely at your own risk.

- **Piracy is not condoned.**
- **No games, BIOS, console firmware, or decryption keys are included, now or ever.**
- **Only use legally obtained backups of games you own and keys/files dumped from hardware you own.**
- **Do not request or post links to copyrighted game files, firmware, or keys.**

## Overview

Native PlayStation 5 homebrew port of the `MHGURecomp` static-recompilation runtime, rendering through Mesa RADV (`VK_KHR_display` / `sceVideoOut`) on the `PS5_Vulkan` + `PS5_PayloadSDK` stack.

### Split Zero-Game-Code Architecture

`eboot.bin` contains **zero** lifted game functions (`0` `T f_*` symbols). At startup it dynamically loads `/data/mhgu/mhgugame.so` (built locally on your PC from your own legal game dump) through a W^X ELF64 `ET_DYN` loader (`ps5/module_loader.cpp`).

### Features Verified on PS5 Hardware (FW 13.60)

- **120 Hz & 4K Auto-Detect:** Declares `attribute3: 524352` (`0x80040`) in `param.json`. Locks **119.9 FPS** on 120 Hz displays (tested at 4K render / 1440p120 output, `7.5 GiB` DMEM free) and automatically falls back to **60.0 FPS** on 60 Hz displays.
- **Native PlayStation 5 System Keyboard:** Uses `libSceImeDialog.sprx` (with DualSense L3+R3 gyro typing and predictive text) for both naming prompts and multiplayer chat, with an automatic ImGui DualSense OSK fallback.
- **Online Multiplayer (LDN Relay):** Includes a real UDP RFC 1035 DNS resolver (`ps5/shims.c`) replacing `libps5platform.a`'s stub.
- **Optional `confirm_on_x` Support:** Dynamic lossless BC3 face-button glyph swap (`prompts.c`) and matching overlay/OSK confirm policy when the optional `04-confirm-on-x` plugin is enabled.
- **All-in-One PC Helpers (Windows & Linux):** Self-contained Win32 `.exe` and standalone Linux x64 bundle with portable LLVM 23.1.7 — compiles `mhgugame.so` natively on Windows (zero WSL2 required) or Linux, manages optional mods, and transfers directly over plain FTP (`ftpsrv` / `etaHEN`) or offline USB.

## Quick Start

1. Download the release package for your PC (`MHGU-PS5-Helper-v0.1.0-win-x64.zip` or `MHGU-PS5-Helper-v0.1.0-linux-x64.zip`).
   - If you already installed `PPSA99888` from **ProsperoStore**, you still run the PC Helper once to build `mhgugame.so` and copy your game data to `/data/mhgu/`.
2. Launch `MHGU-PS5-Helper` and point it at your legally dumped game archive + `prod.keys`.
3. Click **Build & Transfer to PS5** (FTP over LAN/Wi-Fi, or **Stage to USB** for offline transfer).
4. Launch `PPSA99888` on your PS5.

## Tested Status

Measured on a PS5 Slim (FW 13.60) via live klog:
- Split runtime load: `/data/mhgu/mhgugame.so` (`100 MiB` span, `6,417` pages, `72,695 + 28,089` functions)
- 4K render / 1440p120 output: **119.9 FPS** steady, `7,478 MiB` largest DMEM free, `856 MiB` flexible memory free, `libc_fb=0`
- 4K60 output: **60.0 FPS** steady, `5,580` shaders translated + `731` cached (`0` failed)
- Native PS5 `libSceImeDialog.sprx` keyboard: verified live in chat and naming prompts
- Clean exit via `/data/mhgu/exit.flag`: `code 0`

## Licensing & Attribution

- **Human-readable credits & file-by-file provenance:** [CREDITS.md](CREDITS.md)
- **Agent / developer guide (for forking, fixing, or modifying):** [AGENTS.md](AGENTS.md)
- **Bundled agent skills used to build this port:** [skills/](skills/)
- **Licenses & exact upstream pins:** [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) and [SOURCES.txt](SOURCES.txt)

*PlayStation and DualSense are registered trademarks of Sony Interactive Entertainment Inc. This project is an independent, unofficial homebrew effort and is not affiliated with or endorsed by Sony or Capcom.*
