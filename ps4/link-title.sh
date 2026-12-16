#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
PS4_KIT_DIR="${PS4_KIT_DIR:-$HOME/ps4-kit}"
BUILD_DIR="${1:-$ROOT/build-ps4}"
PKG_DIR="${2:-$BUILD_DIR/pkg}"

[[ "$BUILD_DIR" = /* ]] || BUILD_DIR="$ROOT/$BUILD_DIR"
[[ "$PKG_DIR" = /* ]] || PKG_DIR="$ROOT/$PKG_DIR"

for file in \
    "$PS4_KIT_DIR/ps4-kit.cmake" \
    "$PS4_KIT_DIR/toolchain/ps4-kit-toolchain.cmake" \
    "$PS4_KIT_DIR/scripts/make-pkg.sh" \
    "$ROOT/ps4/sce_sys/icon0.png"; do
    [[ -f "$file" ]] || { echo "error: required PS4 build file not found: $file" >&2; exit 2; }
done

cmake -S "$ROOT" -B "$BUILD_DIR" -DPS4_KIT_DIR="$PS4_KIT_DIR"
cmake --build "$BUILD_DIR" --target MHGURecompPS4_eboot

EBoot="$BUILD_DIR/MHGURecompPS4_eboot/eboot.bin"
[[ -f "$EBoot" ]] || { echo "error: ps4-kit did not create $EBoot" >&2; exit 2; }

STAGE="$BUILD_DIR/pkg-stage"
mkdir -p "$STAGE/sce_sys"
cp "$EBoot" "$STAGE/eboot.bin"
cp "$ROOT/ps4/sce_sys/icon0.png" "$STAGE/sce_sys/icon0.png"
mkdir -p "$PKG_DIR"

"$PS4_KIT_DIR/scripts/make-pkg.sh" \
    "$STAGE" \
    "CUSA99888" \
    "MHGURecomp PS4" \
    "01.00" \
    "MHGURecompPS4" \
    "$PKG_DIR"

echo "PS4 package build complete: $PKG_DIR"
