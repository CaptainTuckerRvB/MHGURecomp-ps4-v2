#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
ARCHIVE="${1:?usage: build-game-module.sh <game-objects.a> [output.so]}"
OUT="${2:-$ROOT/build-stage2/mhgugame.so}"
OPENORBIS="${OPENORBIS:-/opt/pacbrew/ps4/openorbis}"
LLD="${PS4_LLD:-$OPENORBIS/bin/ld.lld}"
STRIP="${PS4_STRIP:-$OPENORBIS/bin/llvm-strip}"

for tool in "$LLD" readelf; do
    command -v "$tool" >/dev/null 2>&1 || [[ -x "$tool" ]] || {
        echo "error: required tool not found: $tool" >&2
        exit 2
    }
done
[[ -f "$ARCHIVE" ]] || { echo "error: missing game object archive: $ARCHIVE" >&2; exit 2; }

mkdir -p "$(dirname "$OUT")"
echo "=== Linking PS4 mhgugame.so from $ARCHIVE ==="
"$LLD" -shared -Bsymbolic \
    -z max-page-size=16384 -z common-page-size=16384 \
    --hash-style=sysv \
    --whole-archive "$ARCHIVE" --no-whole-archive \
    -o "$OUT"

if [[ -x "$STRIP" ]]; then
    "$STRIP" --strip-unneeded "$OUT"
fi

SIZE=$(stat -c%s "$OUT")
echo "Size: $SIZE bytes ($((SIZE / 1048576)) MiB)"
if (( SIZE > 256 * 1024 * 1024 )); then
    echo "error: mhgugame.so exceeds the 256 MiB limit" >&2
    exit 1
fi

HEADER=$(readelf -h "$OUT")
grep -q 'Class:.*ELF64' <<<"$HEADER" || { echo "error: expected ELF64 output" >&2; exit 1; }
grep -q 'Type:.*DYN' <<<"$HEADER" || { echo "error: expected ET_DYN output" >&2; exit 1; }
grep -q 'Machine:.*X86-64' <<<"$HEADER" || { echo "error: expected x86-64 output" >&2; exit 1; }
if readelf -l -W "$OUT" | grep -q ' TLS '; then
    echo "error: game module must not contain PT_TLS" >&2
    exit 1
fi
echo "Verified PS4 ELF64 ET_DYN x86-64 module: $OUT"
