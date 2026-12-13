#!/usr/bin/env bash
set -euo pipefail

ROOT="$HOME/ps5/mhgu-ps5"
DEPS="$ROOT/deps-ps5"
VULKAN="$HOME/ps5/PS5_Vulkan"
SDK="$VULKAN/.deps/native/ps5-payload-sdk"
ARCHIVE="${1:-$DEPS/libmhgugame.a}"
OUT="${2:-$ROOT/build-stage2/mhgugame.so}"

mkdir -p "$(dirname "$OUT")"

echo "=== Linking $OUT from $ARCHIVE ==="
"$SDK/bin/ld.lld" -shared -Bsymbolic \
    -z max-page-size=16384 -z common-page-size=16384 \
    --hash-style=sysv \
    --whole-archive "$ARCHIVE" --no-whole-archive \
    -o "$OUT"

"$SDK/bin/llvm-strip" --strip-unneeded "$OUT"

SIZE=$(stat -c%s "$OUT")
echo "Size: $SIZE bytes ($((SIZE / 1048576)) MiB)"
if (( SIZE > 256 * 1024 * 1024 )); then
    echo "ERROR: mhgugame.so exceeds 256 MiB limit" >&2
    exit 1
fi

echo "=== ELF Header ==="
readelf -h "$OUT" | grep -E 'Class:|Data:|Type:|Machine:'

echo "=== Program Headers (checking for PT_TLS) ==="
readelf -l -W "$OUT" | grep -E 'Type|LOAD|TLS|DYNAMIC|GNU_RELRO' || true

echo "=== Sections (checking INIT_ARRAY/FINI_ARRAY/REL) ==="
readelf -S -W "$OUT" | grep -E 'Name|INIT_ARRAY|FINI_ARRAY|REL|DYNSYM|eh_frame' || true

echo "=== Dynamic Exports ==="
"$SDK/bin/llvm-nm" -D --defined-only "$OUT"

echo "=== Relocation Types ==="
readelf -r -W "$OUT" | awk 'NF >= 3 && $3 ~ /^R_X86_64_/ { count[$3]++ } END { for (k in count) print k, count[k] }' | sort

echo "=== Undefined Dynamic Symbols ==="
"$SDK/bin/llvm-nm" -D --undefined-only "$OUT" | awk '{ print $NF }' | sort -u
echo "=== Undefined Count ==="
"$SDK/bin/llvm-nm" -D --undefined-only "$OUT" | awk '{ print $NF }' | sort -u | wc -l
