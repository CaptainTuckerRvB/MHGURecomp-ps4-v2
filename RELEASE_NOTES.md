**MHGURecomp-PS5 is a passion project, not a piracy project.**

> **NO WARRANTY:** This software is provided **"AS IS"**, with **ABSOLUTELY NO WARRANTY** of any kind, express or implied, including but not limited to merchantability, fitness for a particular purpose, or non-infringement. Use entirely at your own risk.

- **Piracy is not condoned.**
- **No games, BIOS, console firmware, or decryption keys are included, now or ever.**
- **Only use legally obtained backups of games you own and keys/files dumped from hardware you own.**
- **Do not request or post links to copyrighted game files, firmware, or keys.**

## What's New in v0.1.0

- First native PlayStation 5 release (`PPSA99888`) using a split zero-game-code `eboot.bin` + external `/data/mhgu/mhgugame.so` W^X ELF64 loader.
- Automatic 120 Hz output (`attribute3: 524352`) with seamless 60 Hz fallback.
- Native PS5 system keyboard (`libSceImeDialog.sprx`) with DualSense L3+R3 gyro typing for chat and naming prompts, plus ImGui OSK fallback.
- Working UDP DNS resolver for LDN relay multiplayer.
- Dynamic lossless BC3 face-button glyph swap and overlay/OSK confirm sync when optional `confirm_on_x` is enabled.
- Self-contained Windows x64 (`.exe`, zero WSL2) and Linux x64 PC Helpers bundling portable LLVM 23.1.7 for native `mhgugame.so` compilation and FTP/USB deployment.

## Verified on Console (PS5 Slim, FW 13.60)

- 4K render / 1440p120 output: 119.9 FPS steady, 7,478 MiB DMEM free, 856 MiB FMEM free.
- 4K60 output: 60.0 FPS steady, 5,580 shaders translated, 0 failed.
- Split runtime (`eboot.bin`): 0 lifted `T f_*` game symbols.
- Native PS5 keyboard verified in live multiplayer chat.

## Downloads

- `PPSA99888-v0.1.0.zip` — Standalone PS5 app folder (ProsperoStore / manual `/data/homebrew/PPSA99888/` install).
- `MHGU-PS5-Helper-v0.1.0-win-x64.zip` — All-in-one Windows x64 helper (includes `PPSA99888`, portable LLVM, mod manager, FTP/USB transfer).
- `MHGU-PS5-Helper-v0.1.0-linux-x64.zip` — All-in-one Linux x64 helper (`MAX_GLIBC=2.34`).
- `SHA256SUMS.txt` and `SOURCES.txt` — Checksums and exact component commit pins.

*PlayStation and DualSense are registered trademarks of Sony Interactive Entertainment Inc. Not affiliated with or endorsed by Sony or Capcom.*
