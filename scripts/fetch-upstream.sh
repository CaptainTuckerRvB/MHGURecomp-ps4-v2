#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
UPSTREAM_URL="https://github.com/morerokk/MHGURecomp.git"
UPSTREAM_COMMIT="7f9fcd6b0014a529e50f81f17e6efb326a89cc2c"
UPSTREAM_DIR="${MHGU_RECOMP_DIR:-$ROOT/MHGURecomp}"
PS4_PATCH="$ROOT/patches/MHGURecomp-ps4.patch"

if [[ -e "$UPSTREAM_DIR" ]]; then
    if [[ ! -d "$UPSTREAM_DIR/.git" ]]; then
        echo "error: $UPSTREAM_DIR exists but is not a Git checkout" >&2
        exit 2
    fi
    if [[ "$(git -C "$UPSTREAM_DIR" remote get-url origin)" != "$UPSTREAM_URL" ]]; then
        echo "error: $UPSTREAM_DIR has an unexpected origin; refusing to modify it" >&2
        exit 2
    fi
    if [[ "$(git -C "$UPSTREAM_DIR" rev-parse HEAD)" != "$UPSTREAM_COMMIT" ]]; then
        echo "error: expected upstream commit $UPSTREAM_COMMIT in $UPSTREAM_DIR" >&2
        exit 2
    fi
else
    git clone --no-checkout "$UPSTREAM_URL" "$UPSTREAM_DIR"
    git -C "$UPSTREAM_DIR" checkout --detach "$UPSTREAM_COMMIT"
fi

apply_or_verify_patch() {
    local patch_file=$1
    if git -C "$UPSTREAM_DIR" apply --check "$patch_file" >/dev/null 2>&1; then
        git -C "$UPSTREAM_DIR" apply "$patch_file"
    elif git -C "$UPSTREAM_DIR" apply --reverse --check "$patch_file" >/dev/null 2>&1; then
        echo "already applied: ${patch_file##*/}"
    else
        echo "error: ${patch_file##*/} does not apply cleanly to the pinned checkout" >&2
        exit 2
    fi
}

apply_or_verify_patch "$PS4_PATCH"

for required in runtime/platform.h runtime/gamelib.h runtime/textinput.h runtime/main.c; do
    if [[ ! -f "$UPSTREAM_DIR/$required" ]]; then
        echo "error: pinned upstream checkout is missing $required" >&2
        exit 2
    fi
done

echo "Upstream runtime ready at $UPSTREAM_DIR ($UPSTREAM_COMMIT)"
