---
name: ps5-recomp-preflight
description: >-
  Pre-flight checklist, reusable golden-kit patterns, and automated build/asset
  gates for porting static recompilations and games to native PS5 RADV/Vulkan
  homebrew. Use before starting any new PS5 port, modifying PS5 platform glue,
  repacking Switch/console assets for PS5, or preparing a first console boot.
---

# PS5 Recomp & Homebrew Pre-Flight Runbook

Follow these gates in order before deploying any PS5 port to the console so
first-boot failures are caught on build #1 instead of across multiple audits.

## 1. Audit Before Building
Before writing custom PS5 glue, linker scripts, WSI code, or audio/input shims:
1. Inspect local reference ports and active multi-port PS5 repos first:
   - `Cloudiny/*-ps5-recomp` (`bayo3-ps5-recomp`, `dkb-ps5-recomp`, `orb-ps5-recomp`, `totk-ps5-recomp`, `eow-ps5-recomp`)
   - `griches/PS5_*` (`PS5_Dusklight`, `PS5_EternalDarkness`, `PS5_DevLoop`, `PS5_DevTools`)
   - `mihawk-99/PS5_Vulkan` + `PS5_Mesa` + `PS5_PayloadSDK`
2. Reuse the existing `ps5/` golden kit (`platform_ps5.c`, `filesystem.c`,
   `vulkan_surface_ps5.c`, `watchdog_ps5.c`, `shims.c`, `link-title.sh`,
   `ps5_tools/`) rather than reinventing per-game glue.

## 2. Automated ELF, ABI & Runtime Contract Gate
Verify these on every Stage 1 (`NULL_GPU`) and Stage 2 (`RADV Vulkan`) link:
- **Zero null imports:** `null_imports == 0` against loaded PS5 PRXs (excluding
  `libkernel_sys.so` and `libScePosixForWebKit.so`), and `ps5-native-tool self
  --inspect --file eboot.bin` reports `integrity: valid`.
- **Banned FreeBSD/POSIX calls on PS5 titles:**
  - Never call `telldir`/`seekdir` on `libps5platform`'s `DIR*` (`ps5_opendir`);
    re-open with `opendir()` if a count/rewind is needed.
  - Never call `mmap(..., PROT_EXEC, ...)`; use `ps5_exec_allocate()` /
    `ps5_exec_release()` from `<ps5platform/exec.h>`.
  - Route `__wrap_lstat` to `__real_stat` (titles have no symlinks; `lstat` fails).
  - Never call `umask()` (not exported); call `chmod(p, 0777)` on `/data/` dirs
    and `chmod(p, 0666)` on newly created `/data/` files so FTP can read/replace
    saves, logs, and configs.
  - Never let `--wrap=opendir`/`access` collide with `radv-link.sh` `--defsym`;
    filter raw defsyms and bind virtual-cwd wrappers locally in `shims-local.map`
    alongside `mkstemp` (`ps5_mkstemps`), `getnameinfo`, `gai_strerror`,
    `tmpfile`, `clock_gettime`, and `__inet_ntoa`.
- **Memory & thread limits:**
  - Skip huge desktop `pthread_attr_setstacksize` (e.g., 256 MiB) on `__PROSPERO__`
    so threads use `libps5platform`'s 2 MiB direct-memory stack; check
    `pthread_create()` return codes.
  - Commit guest heap eagerly in `svcSetHeapSize` on `__PROSPERO__` in
    `<= 64 MiB` `ps5_shm_create`/`ps5_shm_map` slices.
  - Set `param.json` `"kernel": { "flexibleMemorySize": 1073741824 }` (1 GiB) and
    `"attribute3": 0` for clean 59.94 Hz output on 60 Hz non-VRR TVs.
- **Custom linker sections:** Preserve `.hle*` / `.svc*` / `.init_array` with
  `KEEP(...)` in `registries.ld` and verify sizes survive `--gc-sections`.

## 3. RADV, Audio & Watchdog Golden Kit
Wire all four into `ps5/` on day one:
1. **Persistent RADV ACO cache:** Create `/data/<slug>/mesa-cache` (`0777`) and
   set `MESA_SHADER_CACHE_DIR` before Vulkan init.
2. **Swapchain & WSI:** Use weighted `VK_KHR_display` mode scoring (resolution +
   59–61 Hz default, 120 Hz opt-in), guard `SDL_WINDOW_VULKAN` off when SDL3 is
   built with `-DSDL_VULKAN=OFF`, and gate `VK_IMAGE_USAGE_TRANSFER_SRC_BIT` on
   `caps.supportedUsageFlags`.
3. **Audio stability:** Elevate the audio render thread with
   `scePthreadSetprio(pthread_self(), 600)` and keep at least `30 ms` queue
   target above PS5's 256-frame `sceAudioOut` grain.
4. **Autonomous watchdog (`watchdog_ps5.c`):** Poll `/data/<slug>/exit.flag`
   (graceful shutdown that flushes pipeline caches + saves, 5 s `_exit(0)`
   fallback), `/data/<slug>/snap.flag` (remote PNG screenshot), and log 10 s
   telemetry (`frames`, `fps`, `dmem_largest`, `fmem_free`, `ps5_heap_stats`).

## 4. Asset & Tar Integrity Gate (Zero Repo Leaks)
- Never place keys, firmware, `.nsp`/`.nsz`/`.nca`, or `exefs/`/`romfs/` inside
  any git repo; keep them under `~/ps5/private-<game>/`.
- For Switch Base + Update NCAs with distinct Rights IDs: put all titlekeys in
  `~/.switch/title.keys` and run `hactool -y --basenca=...` **without**
  `--titlekey` on the CLI (passing `--titlekey` decrypts base RomFS blocks with
  the update key).
- Before packing an uncompressed `.tar` for `ps5upload`, verify:
  1. `hactool -y` reports `Level 0..5 (GOOD)` and zero `(FAIL)`.
  2. Expected file count and `exefs/` SHA-256s match.
  3. Spot-extract files directly from the final Windows `.tar` (`tar -xOf`) and
     verify decrypted magic headers (e.g., `ARC\x00`, `MFX\x00`, `ftyp`).

## 5. Host Smoke Boot & Controller-Only UX Gate
- Build an out-of-tree headless Linux `NULL_GPU=1` binary against the real dump,
  run it briefly under `SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy`, and read
  its runtime log + verify save creation and RomFS opens before touching the PS5.
- Verify controller-only usability before first boot:
  - Gamepad chord opens the in-game settings menu.
  - Text entry (`swkbd`) has a controller-driven On-Screen Keyboard (no USB
    keyboard required for naming characters/saves).
  - Default config sets PlayStation button glyphs, disables PC auto-updater,
    Discord RPC, keyboard prompts, and Linux `.desktop` launcher creation.

## 6. WSL2 + PowerShell Build Hygiene
- Write multi-line WSL bash commands to `.sh` scripts with LF line endings and
  invoke `wsl -d Ubuntu-24.04 -- bash /mnt/c/.../script.sh` instead of passing
  `$vars` inline through PowerShell double quotes.
- Run long WSL commands in the foreground of `run_command`; never use
  `nohup ... &` inside short-lived `wsl.exe` invocations.
