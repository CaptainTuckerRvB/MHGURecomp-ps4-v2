#!/usr/bin/env python3
"""MHGU-PS4-Helper core engine.

Builds the external ELF64 ET_DYN game module (mhgugame.so) from a user's own
MHGU v1.4.0 exefs/romfs dump using the PS4 toolchain.
"""
from __future__ import annotations

import concurrent.futures
import dataclasses
import ftplib
import hashlib
import json
import os
import queue
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request
import zipfile
from pathlib import Path
from typing import Callable, Dict, List, Optional, Tuple

HELPER_VERSION = "0.1.1"
TITLE_ID = "CUSA99888"
EXPECTED_BUILD_ID = "FB08F1D20FD1204FE7070672777F869B"
EXPECTED_MAIN_SHA256 = "b3935415499549adaf4c0e89822831daa175cfd456a7990791c79be3997645ef"
GAMELIB_ID = "ps4-dev"
MAX_MODULE_BYTES = 256 * 1024 * 1024

BASE_DIR = (
    Path(sys.executable).resolve().parent
    if getattr(sys, "frozen", False)
    else Path(__file__).resolve().parent
)
RECOMP_DIR = BASE_DIR.parent / "MHGURecomp"
FREESTANDING_INCLUDE_DIR = BASE_DIR / "recomp" / "include"
APP_DIR = BASE_DIR / "app" / TITLE_ID
CATALOG_PATH = BASE_DIR / "mods_catalog.json"

_NO_WIN = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0

LogFn = Callable[[str], None]
ProgressFn = Callable[[float, str], None]


@dataclasses.dataclass
class DumpInfo:
    ok: bool
    source_path: str
    kind: str  # "folder", "zip", "nsz_nsp", "missing", "invalid"
    exefs_path: Optional[str] = None
    romfs_path: Optional[str] = None
    base_pkg: Optional[str] = None
    upd_pkg: Optional[str] = None
    build_id: str = ""
    romfs_count: int = 0
    missing_items: List[str] = dataclasses.field(default_factory=list)
    instructions: str = ""


@dataclasses.dataclass
class ToolchainInfo:
    ok: bool
    mode: str  # "ps4", "wsl", "missing"
    clang: str = ""
    lld: str = ""
    strip: str = ""
    python: str = ""
    openorbis: str = ""
    sysroot: str = ""
    detail: str = ""
    instructions: str = ""


def _read_nso_build_id(data: bytes) -> str:
    if len(data) < 0x60 or data[:4] != b"NSO0":
        return ""
    return data[0x40:0x50].hex().upper()


def _find_exefs_romfs_in_dir(root: Path) -> Tuple[Optional[Path], Optional[Path]]:
    # Check direct children first, then up to 2 levels deep.
    for depth in range(3):
        if depth == 0:
            candidates = [root]
        elif depth == 1:
            candidates = [p for p in root.iterdir() if p.is_dir()] if root.is_dir() else []
        else:
            candidates = []
            if root.is_dir():
                for p in root.iterdir():
                    if p.is_dir():
                        try:
                            candidates.extend(q for q in p.iterdir() if q.is_dir())
                        except OSError:
                            pass
        for cand in candidates:
            ex = cand / "exefs"
            ro = cand / "romfs"
            if (ex / "main").is_file():
                return ex, (ro if ro.is_dir() else None)
            # Also handle flat game folder (main + sdk directly in cand)
            if (cand / "main").is_file() and (cand / "sdk").is_file():
                parent_ro = cand.parent / "romfs"
                return cand, (parent_ro if parent_ro.is_dir() else None)
    return None, None


def inspect_dump(path_str: str) -> DumpInfo:
    raw = path_str.strip().strip('"')
    if not raw:
        return DumpInfo(
            ok=False,
            source_path="",
            kind="missing",
            missing_items=["No game folder or .zip selected"],
            instructions=(
                "Select your legally dumped, decrypted MHGU v1.4.0 folder "
                "(containing exefs/ and romfs/) or a .zip archive containing them."
            ),
        )
    p = Path(raw)
    if not p.exists():
        return DumpInfo(
            ok=False,
            source_path=str(p),
            kind="missing",
            missing_items=[f"Path not found: {p}"],
            instructions="Check the path and select an existing folder or .zip archive.",
        )

    if p.is_file() and p.suffix.lower() == ".zip":
        try:
            with zipfile.ZipFile(p, "r") as zf:
                names = zf.namelist()
                main_entry = None
                has_romfs = False
                for n in names:
                    nl = n.lower().replace("\\", "/")
                    if nl.endswith("/exefs/main") or nl == "exefs/main":
                        main_entry = n
                    if "/romfs/" in nl or nl.startswith("romfs/"):
                        has_romfs = True
                missing = []
                build_id = ""
                if not main_entry:
                    missing.append("exefs/main inside .zip")
                else:
                    build_id = _read_nso_build_id(zf.read(main_entry)[:0x80])
                if not has_romfs:
                    missing.append("romfs/ directory inside .zip")
                if build_id and build_id != EXPECTED_BUILD_ID:
                    missing.append(
                        f"Wrong MHGU version (Build ID {build_id}, need v1.4.0 {EXPECTED_BUILD_ID})"
                    )
                if missing:
                    return DumpInfo(
                        ok=False,
                        source_path=str(p),
                        kind="zip",
                        build_id=build_id,
                        missing_items=missing,
                        instructions=(
                            "Your .zip must contain decrypted MHGU v1.4.0 exefs/ (main, sdk, subsdk*) "
                            "and romfs/ folders. Re-dump base + v1.4.0 update together."
                        ),
                    )
                return DumpInfo(
                    ok=True,
                    source_path=str(p),
                    kind="zip",
                    exefs_path=main_entry,
                    romfs_path="romfs/",
                    build_id=build_id,
                    romfs_count=sum(1 for n in names if "/romfs/" in n.lower().replace("\\", "/") or n.lower().startswith("romfs/")),
                    instructions="Valid MHGU v1.4.0 .zip detected. Ready to build.",
                )
        except Exception as exc:
            return DumpInfo(
                ok=False,
                source_path=str(p),
                kind="invalid",
                missing_items=[f"Unreadable .zip: {exc}"],
                instructions="The .zip archive appears corrupted or encrypted. Re-download or extract it manually.",
            )

    if p.is_dir():
        # Check for raw Switch .nsz / .nsp packages first
        pkgs = sorted(
            [f for f in p.iterdir() if f.is_file() and f.suffix.lower() in (".nsz", ".nsp")],
            key=lambda f: f.stat().st_size,
            reverse=True,
        )
        if pkgs:
            base_pkg = None
            upd_pkg = None
            for f in pkgs:
                un = f.name.upper()
                if "0100770008DD8800" in un or "V262144" in un or "UPDATE" in un:
                    upd_pkg = upd_pkg or str(f)
                elif "0100770008DD8000" in un or "V0]" in un or "BASE" in un:
                    base_pkg = base_pkg or str(f)
            if not base_pkg and pkgs:
                base_pkg = str(pkgs[0])
            if not upd_pkg and len(pkgs) >= 2:
                upd_pkg = str(pkgs[-1])
            missing = []
            if not base_pkg:
                missing.append("Base game .nsz/.nsp (0100770008DD8000)")
            if not upd_pkg:
                missing.append("v1.4.0 update .nsz/.nsp (0100770008DD8800 / v262144)")
            if missing:
                return DumpInfo(
                    ok=False,
                    source_path=str(p),
                    kind="nsz_nsp",
                    base_pkg=base_pkg,
                    upd_pkg=upd_pkg,
                    missing_items=missing,
                    instructions=(
                        "Put both the MHGU base game (.nsz/.nsp) and the v1.4.0 update (.nsz/.nsp) "
                        "in this folder, then select your prod.keys (or ProdKeys*.zip)."
                    ),
                )
            return DumpInfo(
                ok=True,
                source_path=str(p),
                kind="nsz_nsp",
                base_pkg=base_pkg,
                upd_pkg=upd_pkg,
                instructions=(
                    f"Switch Base + v1.4.0 Update ({Path(base_pkg).suffix.upper()}) detected. "
                    "Provide prod.keys (or ProdKeys*.zip) below to extract & build."
                ),
            )

        ex, ro = _find_exefs_romfs_in_dir(p)
        missing = []
        build_id = ""
        if not ex or not (ex / "main").is_file():
            missing.append("exefs/main")
        else:
            with open(ex / "main", "rb") as fh:
                build_id = _read_nso_build_id(fh.read(0x80))
            if not build_id:
                missing.append("exefs/main is not a valid NSO0 binary (is it still encrypted?)")
            elif build_id != EXPECTED_BUILD_ID:
                missing.append(
                    f"Wrong MHGU version: Build ID {build_id} (need v1.4.0: {EXPECTED_BUILD_ID})"
                )
        romfs_count = 0
        if not ro or not ro.is_dir():
            missing.append("romfs/ folder")
        else:
            try:
                romfs_count = sum(1 for _ in ro.rglob("*") if _.is_file())
            except OSError:
                romfs_count = 0
            if romfs_count < 100:
                missing.append(f"romfs/ looks incomplete ({romfs_count} files found)")
        if missing:
            return DumpInfo(
                ok=False,
                source_path=str(p),
                kind="folder",
                exefs_path=str(ex) if ex else None,
                romfs_path=str(ro) if ro else None,
                build_id=build_id,
                romfs_count=romfs_count,
                missing_items=missing,
                instructions=(
                    "Place decrypted MHGU v1.4.0 exefs/ and romfs/ inside one folder and select it. "
                    "If you only have encrypted .nsp/.xci files, extract/merge base + v1.4.0 update first."
                ),
            )
        return DumpInfo(
            ok=True,
            source_path=str(p),
            kind="folder",
            exefs_path=str(ex),
            romfs_path=str(ro),
            build_id=build_id,
            romfs_count=romfs_count,
            instructions=f"Valid MHGU v1.4.0 dump ({romfs_count:,} RomFS files). Ready to build.",
        )

    return DumpInfo(
        ok=False,
        source_path=str(p),
        kind="invalid",
        missing_items=["Unsupported file type (expected folder or .zip)"],
        instructions="Select a folder containing exefs/ and romfs/, or a .zip archive containing them.",
    )


def detect_toolchain() -> ToolchainInfo:
    kit_dir = Path(os.environ.get("PS4_KIT_DIR", Path.home() / "ps4-kit")).expanduser()
    openorbis = Path(os.environ.get("OPENORBIS", "/opt/pacbrew/ps4/openorbis")).expanduser()
    sysroot = Path(os.environ.get("PS4_SYSROOT", Path.home() / "ps4kit-build/sysroot")).expanduser()

    if os.name != "nt":
        clang = os.environ.get("PS4_CC") or shutil.which("clang-21")
        lld = os.environ.get("PS4_LLD") or (str(openorbis / "bin/ld.lld") if (openorbis / "bin/ld.lld").is_file() else shutil.which("ld.lld"))
        strip = os.environ.get("PS4_STRIP") or (str(openorbis / "bin/llvm-strip") if (openorbis / "bin/llvm-strip").is_file() else shutil.which("llvm-strip") or "")
        required_paths = (
            kit_dir / "ps4-kit.cmake",
            kit_dir / "toolchain/ps4-kit-toolchain.cmake",
            openorbis / "include",
            sysroot / "libc-overlay",
        )
        if clang and lld and all(path.exists() for path in required_paths):
            return ToolchainInfo(
                ok=True,
                mode="ps4",
                clang=clang,
                lld=lld,
                strip=strip,
                python=sys.executable,
                openorbis=str(openorbis),
                sysroot=str(sysroot),
                detail=f"ps4-kit / OpenOrbis ({clang})",
            )

    if os.name == "nt" and shutil.which("wsl"):
        probe_script = (
            'KIT="${PS4_KIT_DIR:-$HOME/ps4-kit}"\n'
            'OPENORBIS="${OPENORBIS:-/opt/pacbrew/ps4/openorbis}"\n'
            'SYSROOT="${PS4_SYSROOT:-$HOME/ps4kit-build/sysroot}"\n'
            'CC="${PS4_CC:-$(command -v clang-21 || true)}"\n'
            'LLD="${PS4_LLD:-$OPENORBIS/bin/ld.lld}"\n'
            'STRIP="${PS4_STRIP:-$OPENORBIS/bin/llvm-strip}"\n'
            'PY="$(command -v python3 || true)"\n'
            'if [ -x "$CC" ] && [ -x "$LLD" ] && [ -f "$KIT/ps4-kit.cmake" ] && '
            '[ -f "$KIT/toolchain/ps4-kit-toolchain.cmake" ] && [ -d "$OPENORBIS/include" ] && '
            '[ -d "$SYSROOT/libc-overlay" ]; then\n'
            '  [ -x "$STRIP" ] || STRIP=""\n'
            '  echo "OK|$CC|$LLD|$STRIP|$PY|$OPENORBIS|$SYSROOT"\n'
            'else\n'
            '  echo MISSING\n'
            'fi\n'
        )
        try:
            result = subprocess.run(
                ["wsl", "--", "bash"],
                input=probe_script.encode("utf-8"),
                capture_output=True,
                timeout=10,
                check=False,
            )
        except (OSError, subprocess.SubprocessError):
            result = None
        if result and result.returncode == 0:
            lines = result.stdout.decode("utf-8", errors="replace").strip().splitlines()
            line = lines[-1] if lines else ""
            if line.startswith("OK|"):
                _, clang, lld, strip, python, openorbis, sysroot = (line.split("|") + [""] * 7)[:7]
                return ToolchainInfo(
                    ok=True,
                    mode="wsl",
                    clang=clang,
                    lld=lld,
                    strip=strip,
                    python=python or "python3",
                    openorbis=openorbis,
                    sysroot=sysroot,
                    detail=f"WSL2 ps4-kit / OpenOrbis ({clang})",
                )

    return ToolchainInfo(
        ok=False,
        mode="missing",
        detail="PS4 toolchain not found",
        instructions=(
            "Install ps4-kit, OpenOrbis, Clang 21, and the ps4-kit sysroot. Set PS4_KIT_DIR, "
            "OPENORBIS, and PS4_SYSROOT if they are outside their default locations. On Windows, "
            "install WSL2 and configure these paths inside the WSL distribution."
        ),
    )


def _to_wsl_path(win_path: Path) -> str:
    s = str(win_path.resolve()).replace("\\", "/")
    if len(s) >= 2 and s[1] == ":":
        return f"/mnt/{s[0].lower()}{s[2:]}"
    return s


def _verify_elf64_dyn(so_path: Path) -> Tuple[bool, str]:
    if not so_path.is_file():
        return False, "mhgugame.so was not created"
    sz = so_path.stat().st_size
    if sz < 64 or sz > MAX_MODULE_BYTES:
        return False, f"Invalid mhgugame.so size: {sz:,} bytes (limit 256 MiB)"
    with open(so_path, "rb") as fh:
        eh = fh.read(64)
    if eh[:4] != b"\x7fELF" or eh[4] != 2 or eh[5] != 1:
        return False, "Not a valid ELF64 little-endian binary"
    e_type, e_machine = struct.unpack_from("<HH", eh, 16)
    if e_type != 3 or e_machine != 62:
        return False, f"Expected ET_DYN (3) / EM_X86_64 (62), got type={e_type} machine={e_machine}"
    return True, f"ELF64 ET_DYN x86_64 OK ({sz / (1024*1024):.1f} MiB)"


def _resolve_nsz_hactool() -> Tuple[Optional[str], Optional[str], str]:
    """Returns (nsz_cmd, hactool_cmd, mode) where mode is 'native' or 'wsl'."""
    ext = ".exe" if os.name == "nt" else ""
    bundled_nsz = BASE_DIR / "tools" / f"nsz{ext}"
    bundled_hac = BASE_DIR / "tools" / f"hactool{ext}"
    nsz_local = str(bundled_nsz) if bundled_nsz.is_file() else shutil.which("nsz")
    hac_local = str(bundled_hac) if bundled_hac.is_file() else shutil.which("hactool")
    if hac_local and nsz_local:
        return nsz_local, hac_local, "native"
    if os.name == "nt" and shutil.which("wsl"):
        probe = (
            'NSZ=$(command -v nsz || ([ -x "$HOME/ps5/private-mhgu/.venv/bin/nsz" ] && echo "$HOME/ps5/private-mhgu/.venv/bin/nsz") || true)\n'
            'HAC=$(command -v hactool || ([ -x "$HOME/ps5/private-mhgu/tools/hactool" ] && echo "$HOME/ps5/private-mhgu/tools/hactool") || true)\n'
            'echo "$NSZ|$HAC"\n'
        )
        try:
            r = subprocess.run(
                ["wsl", "--", "bash"],
                input=probe.replace("\r\n", "\n").encode("utf-8"),
                capture_output=True,
                timeout=10,
            )
            stdout_txt = r.stdout.decode("utf-8", errors="replace")
            parts = stdout_txt.strip().splitlines()[-1].split("|")
            if len(parts) == 2 and parts[1]:
                return parts[0] or None, parts[1], "wsl"
        except Exception:
            pass
    if hac_local:
        return nsz_local, hac_local, "native"
    return None, None, "missing"


def extract_nsz_nsp(
    dump: DumpInfo,
    keys_path: str,
    out_game_dir: Path,
    exefs_only: bool,
    log: LogFn,
    progress: ProgressFn,
    cancel_ev: Optional[threading.Event] = None,
) -> Path:
    if dump.kind != "nsz_nsp" or not dump.base_pkg or not dump.upd_pkg:
        raise RuntimeError("Invalid NSZ/NSP dump info (need both base and v1.4.0 update).")
    kp = Path(keys_path.strip().strip('"')) if keys_path else None
    if not kp or not kp.is_file():
        raise RuntimeError(
            "Missing prod.keys! Select your prod.keys file (or ProdKeys*.zip) to decrypt Switch .nsz/.nsp packages."
        )
    nsz_bin, hac_bin, mode = _resolve_nsz_hactool()
    if not hac_bin:
        raise RuntimeError(
            "hactool not found. Install hactool on PATH (or place hactool.exe in tools/), "
            "or install it inside WSL2."
        )
    base_p = Path(dump.base_pkg)
    upd_p = Path(dump.upd_pkg)
    need_nsz = base_p.suffix.lower() == ".nsz" or upd_p.suffix.lower() == ".nsz"
    if need_nsz and not nsz_bin:
        raise RuntimeError(
            "nsz not found (required to decompress .nsz files). Install with `pip install nsz` "
            "or provide already-decompressed .nsp files."
        )

    out_game_dir.mkdir(parents=True, exist_ok=True)
    tmp_keys_win = Path(tempfile.mkdtemp(prefix="mhgu_keys_"))
    try:
        # 1. Stage prod.keys (+ optional title.keys) into temporary directory
        if kp.suffix.lower() == ".zip":
            with zipfile.ZipFile(kp, "r") as zf:
                found_prod = False
                for n in zf.namelist():
                    bn = Path(n).name.lower()
                    if bn in ("prod.keys", "title.keys") and not n.endswith("/"):
                        (tmp_keys_win / bn).write_bytes(zf.read(n))
                        if bn == "prod.keys":
                            found_prod = True
                if not found_prod:
                    raise RuntimeError(f"No prod.keys found inside {kp.name}")
        else:
            shutil.copy2(kp, tmp_keys_win / "prod.keys")

        prod_keys_win = tmp_keys_win / "prod.keys"

        if mode == "wsl":
            progress(0.05, "Preparing NSZ/NSP extraction in WSL2...")
            log(f"[extract] Using WSL2 hactool ({hac_bin})" + (f" + nsz ({nsz_bin})" if need_nsz else ""))
            out_exefs_win = out_game_dir / "exefs"
            out_romfs_win = out_game_dir / "romfs"
            out_exefs_win.mkdir(parents=True, exist_ok=True)
            if not exefs_only:
                out_romfs_win.mkdir(parents=True, exist_ok=True)

            wsl_script = f"""set -euo pipefail
WORK=$(mktemp -d "$HOME/.cache/mhgu_helper_ext_XXXXXX")
TMP_HOME="$WORK/home"
mkdir -p "$WORK/nsp" "$WORK/nca-base" "$WORK/nca-upd" "$TMP_HOME/.switch"
trap 'rm -rf "$WORK"' EXIT

PROD_KEYS='{_to_wsl_path(prod_keys_win)}'
BASE_PKG='{_to_wsl_path(base_p)}'
UPD_PKG='{_to_wsl_path(upd_p)}'
OUT_EXEFS='{_to_wsl_path(out_exefs_win)}'
OUT_ROMFS='{_to_wsl_path(out_romfs_win)}'
HAC='{hac_bin}'
NSZ='{nsz_bin or ""}'

if [[ "$BASE_PKG" == *.nsz || "$UPD_PKG" == *.nsz ]]; then
    echo "[extract] Decompressing NSZ -> NSP (fast WSL ext4 scratch)..."
    cp -f "$PROD_KEYS" "$TMP_HOME/.switch/prod.keys"
    HOME="$TMP_HOME" "$NSZ" -D -t 4 -o "$WORK/nsp/" "$BASE_PKG" "$UPD_PKG" > "$WORK/nsz.log" 2>&1 || {{
        tail -n 30 "$WORK/nsz.log" >&2
        exit 1
    }}
    BASE_NSP=$(find "$WORK/nsp" -maxdepth 1 -iname '*0100770008DD8000*.nsp' | head -n1 || true)
    UPD_NSP=$(find "$WORK/nsp" -maxdepth 1 -iname '*0100770008DD8800*.nsp' | head -n1 || true)
    if [[ -z "$BASE_NSP" || -z "$UPD_NSP" ]]; then
        BASE_NSP=$(ls -S "$WORK/nsp/"*.nsp | head -n1)
        UPD_NSP=$(ls -S "$WORK/nsp/"*.nsp | tail -n1)
    fi
else
    BASE_NSP="$BASE_PKG"
    UPD_NSP="$UPD_PKG"
fi

echo "[extract] Unpacking NSPs -> NCAs..."
"$HAC" -t pfs0 -k "$PROD_KEYS" --disablekeywarns --outdir="$WORK/nca-base" "$BASE_NSP" > "$WORK/nca-base.log" 2>&1
"$HAC" -t pfs0 -k "$PROD_KEYS" --disablekeywarns --outdir="$WORK/nca-upd" "$UPD_NSP" > "$WORK/nca-upd.log" 2>&1

# Extract titlekeys from .tik files into isolated temp HOME/.switch/title.keys
python3 - "$WORK/nca-base" "$WORK/nca-upd" "$TMP_HOME/.switch/title.keys" <<'PY'
import glob, sys
out = []
for d in (sys.argv[1], sys.argv[2]):
    for t in sorted(glob.glob(f"{{d}}/*.tik")):
        data = open(t, "rb").read()
        if len(data) >= 0x2B0:
            rights_id = data[0x2A0:0x2B0].hex()
            title_key = data[0x180:0x190].hex()
            out.append(f"{{rights_id}}={{title_key}}")
if out:
    open(sys.argv[3], "w").write("\\n".join(out) + "\\n")
print(f"[extract] Extracted {{len(out)}} titlekey(s) from tickets")
PY

BASE_PROG=$(ls -S "$WORK/nca-base/"*.nca | grep -v '\\.cnmt\\.nca$' | head -n1)
UPD_PROG=$(ls -S "$WORK/nca-upd/"*.nca | grep -v '\\.cnmt\\.nca$' | head -n1)

echo "[extract] Merging Base + v1.4.0 Update and extracting ExeFS{' only' if exefs_only else ' + RomFS'}..."
ROMFS_ARG=""
if [[ "{1 if exefs_only else 0}" -eq 0 ]]; then
    ROMFS_ARG="--romfsdir=$OUT_ROMFS"
fi
HOME="$TMP_HOME" "$HAC" -y -k "$PROD_KEYS" --disablekeywarns \\
    --basenca="$BASE_PROG" "$UPD_PROG" \\
    --exefsdir="$OUT_EXEFS" $ROMFS_ARG > "$WORK/extract.log" 2>&1 || {{
        tail -n 30 "$WORK/extract.log" >&2
        exit 1
    }}
if grep -q "(FAIL)" "$WORK/extract.log"; then
    echo "ERROR: hactool reported hash verification failure!" >&2
    grep -n "(FAIL)" "$WORK/extract.log" | head -n 20 >&2
    exit 1
fi
echo "[extract] Hash verification clean (zero FAIL entries)."
"""
            proc = subprocess.Popen(
                ["wsl", "--", "bash"],
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                bufsize=0,
            )
            assert proc.stdin is not None and proc.stdout is not None
            proc.stdin.write(wsl_script.replace("\r\n", "\n").encode("utf-8"))
            proc.stdin.close()
            for raw_line in proc.stdout:
                if cancel_ev and cancel_ev.is_set():
                    proc.kill()
                    raise RuntimeError("Cancelled by user")
                line = raw_line.decode("utf-8", errors="replace").rstrip()
                if line:
                    log(line)
            rc = proc.wait()
            if rc != 0:
                raise RuntimeError(f"NSZ/NSP extraction failed (exit code {rc})")
        else:
            raise RuntimeError(
                "Native Windows NSZ/NSP extraction is not yet bundled in this build. "
                "Either extract exefs/+romfs/ first, or run on a machine with WSL2 + nsz + hactool."
            )

        main_bin = out_game_dir / "exefs" / "main"
        if not main_bin.is_file():
            raise RuntimeError("Extraction completed but exefs/main is missing.")
        raw_hdr = main_bin.read_bytes()[:0x80]
        bid = _read_nso_build_id(raw_hdr)
        if bid != EXPECTED_BUILD_ID:
            raise RuntimeError(
                f"Extracted exefs/main Build ID {bid} does not match MHGU v1.4.0 ({EXPECTED_BUILD_ID})."
            )
        sha = hashlib.sha256(main_bin.read_bytes()).hexdigest()
        if sha != EXPECTED_MAIN_SHA256:
            raise RuntimeError(f"Extracted exefs/main SHA-256 mismatch: {sha}")
        log(f"[extract] VERIFIED MHGU v1.4.0 exefs/main (Build ID {bid}, SHA-256 OK)")
        progress(0.18, "Extraction verified (MHGU v1.4.0)")
        return out_game_dir / "exefs"
    finally:
        shutil.rmtree(tmp_keys_win, ignore_errors=True)


def build_mhgugame_so(
    dump: DumpInfo,
    out_dir: Path,
    tc: ToolchainInfo,
    log: LogFn,
    progress: ProgressFn,
    cancel_ev: Optional[threading.Event] = None,
    keys_path: Optional[str] = None,
) -> Path:
    if not dump.ok:
        raise RuntimeError("Game dump is invalid. Fix the missing items shown in Step 1 first.")
    if not tc.ok:
        raise RuntimeError("No compiler toolchain found. Check Tools & Diagnostics for instructions.")

    out_dir.mkdir(parents=True, exist_ok=True)
    work = out_dir / "_build_tmp"
    gen_dir = work / "generated"
    obj_dir = work / "obj"
    out_so = out_dir / "mhgugame.so"

    if work.exists():
        shutil.rmtree(work)
    gen_dir.mkdir(parents=True)
    obj_dir.mkdir(parents=True)

    # Extract exefs/ if input is a .zip or raw Switch .nsz/.nsp folder
    if dump.kind == "nsz_nsp":
        exefs_dir = extract_nsz_nsp(
            dump,
            keys_path or "",
            work / "extracted_game",
            exefs_only=True,
            log=log,
            progress=progress,
            cancel_ev=cancel_ev,
        )
    elif dump.kind == "zip":
        progress(0.05, "Extracting exefs/ from .zip...")
        log("[build] Extracting exefs/ from archive...")
        exefs_dir = work / "exefs"
        exefs_dir.mkdir(parents=True)
        with zipfile.ZipFile(dump.source_path, "r") as zf:
            for n in zf.namelist():
                nl = n.replace("\\", "/")
                idx = nl.lower().find("exefs/")
                if idx >= 0 and not nl.endswith("/"):
                    rel = nl[idx + len("exefs/"):]
                    target = exefs_dir / rel
                    target.parent.mkdir(parents=True, exist_ok=True)
                    with zf.open(n) as src, open(target, "wb") as dst:
                        shutil.copyfileobj(src, dst)
    else:
        exefs_dir = Path(dump.exefs_path or "")

    # Step A-C (WSL2 fast path): lift, compile, link & strip entirely on native ext4 scratch.
    if tc.mode == "wsl":
        gen_script = RECOMP_DIR / "tools" / "gen.py"
        hle_syms = RECOMP_DIR / "runtime" / "hle" / "hle_symbols.txt"
        entry_c = RECOMP_DIR / "tools" / "gamelib_entry.c"
        inc_dir = RECOMP_DIR / "runtime"
        if not gen_script.is_file():
            raise RuntimeError(f"Missing pinned MHGURecomp checkout; run scripts/fetch-upstream.sh ({gen_script})")
        if not (exefs_dir / "sdk").is_file() or not (exefs_dir / "main").is_file():
            raise RuntimeError(f"Expected both exefs/sdk and exefs/main in {exefs_dir}")

        wsl_flags = (
            "--target=x86_64-pc-freebsd12-elf -march=btver2 -mtune=btver2 "
            "-O2 -fno-strict-aliasing -ffp-contract=off -fno-math-errno "
            "-Wno-return-type -Wno-unused-label -Wno-parentheses-equality -Wno-unused-value "
            "-fvisibility=hidden -fPIC -fno-omit-frame-pointer -ffreestanding "
            "-D__PS4__ -D__OPENORBIS__ -D__ORBIS__"
        )
        script_body = (
            "#!/usr/bin/env bash\n"
            "set -euo pipefail\n"
            'WSL_WORK=$(mktemp -d "$HOME/.cache/mhgu_helper_build_XXXXXX")\n'
            'trap \'rm -rf "$WSL_WORK"\' EXIT\n'
            'mkdir -p "$WSL_WORK/gen/sdk" "$WSL_WORK/gen/main" "$WSL_WORK/obj/sdk" "$WSL_WORK/obj/main"\n'
            f'PY_BIN="{tc.python or "python3"}"\n'
            f'CC_BIN="{tc.clang}"\n'
            f'LLD_BIN="{tc.lld}"\n'
            f'STRIP_BIN="{tc.strip or ""}"\n'
            f'OPENORBIS_W="{tc.openorbis}"\n'
            f'SYSROOT_W="{tc.sysroot}"\n'
            f'GEN_PY="{_to_wsl_path(gen_script)}"\n'
            f'HLE_SYMS="{_to_wsl_path(hle_syms)}"\n'
            f'EXEFS_W="{_to_wsl_path(exefs_dir)}"\n'
            f'INC_W="{_to_wsl_path(inc_dir)}"\n'
            f'FREESTANDING_W="{_to_wsl_path(FREESTANDING_INCLUDE_DIR)}"\n'
            f'ENTRY_W="{_to_wsl_path(entry_c)}"\n'
            f'OUT_SO_W="{_to_wsl_path(out_so)}"\n'
            f'PLAIN_FLAGS="{wsl_flags}"\n'
            f'GID=\'"{GAMELIB_ID}"\'\n'
            'export CC_BIN INC_W FREESTANDING_W OPENORBIS_W SYSROOT_W PLAIN_FLAGS GID WSL_WORK\n'
            'echo "[build] Lifting sdk + main on fast WSL ext4 scratch..."\n'
            '"$PY_BIN" "$GEN_PY" sdk "$EXEFS_W/sdk" 0x02400000 "$WSL_WORK/gen/sdk" --hle "$HLE_SYMS"\n'
            '"$PY_BIN" "$GEN_PY" main "$EXEFS_W/main" 0x00200000 "$WSL_WORK/gen/main"\n'
            'compile_one() {\n'
            '    local f="$1"\n'
            '    local rel="${f#$WSL_WORK/gen/}"\n'
            '    # shellcheck disable=SC2086\n'
            '    "$CC_BIN" $PLAIN_FLAGS --sysroot="$SYSROOT_W" -isystem "$OPENORBIS_W/include" -isystem "$SYSROOT_W/libc-overlay" "-DGAMELIB_ID=$GID" -I"$FREESTANDING_W" -I"$INC_W" -c "$f" -o "$WSL_WORK/obj/${rel%.c}.o"\n'
            '}\n'
            'export -f compile_one\n'
            'TOTAL_C=$(find "$WSL_WORK/gen/main" "$WSL_WORK/gen/sdk" -name "*.c" | wc -l)\n'
            'echo "[build] Compiling $((TOTAL_C + 1)) C files for PS4 (btver2)..."\n'
            'find "$WSL_WORK/gen/main" "$WSL_WORK/gen/sdk" -name "*.c" | sort | xargs -P"$(nproc)" -I{} bash -c \'compile_one "$1"\' _ {}\n'
            '# shellcheck disable=SC2086\n'
            '"$CC_BIN" $PLAIN_FLAGS --sysroot="$SYSROOT_W" -isystem "$OPENORBIS_W/include" -isystem "$SYSROOT_W/libc-overlay" "-DGAMELIB_ID=$GID" -I"$FREESTANDING_W" -I"$INC_W" -c "$ENTRY_W" -o "$WSL_WORK/obj/gamelib_entry.o"\n'
            'echo "[build] Linking mhgugame.so..."\n'
            'find "$WSL_WORK/obj" -name "*.o" | sort > "$WSL_WORK/objs.rsp"\n'
            '"$LLD_BIN" -shared -Bsymbolic -z max-page-size=16384 -z common-page-size=16384 --hash-style=sysv "@$WSL_WORK/objs.rsp" -o "$WSL_WORK/mhgugame.so"\n'
            'if [[ -n "$STRIP_BIN" && -x "$STRIP_BIN" ]]; then "$STRIP_BIN" --strip-unneeded "$WSL_WORK/mhgugame.so"; fi\n'
            'cp -f "$WSL_WORK/mhgugame.so" "$OUT_SO_W"\n'
        )
        progress(0.25, "Lifting, compiling & linking on WSL2 ext4...")
        proc = subprocess.Popen(
            ["wsl", "--", "bash"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            bufsize=0,
        )
        assert proc.stdin is not None and proc.stdout is not None
        proc.stdin.write(script_body.encode("utf-8"))
        proc.stdin.close()
        for raw_line in proc.stdout:
            if cancel_ev and cancel_ev.is_set():
                proc.kill()
                raise RuntimeError("Cancelled by user")
            line = raw_line.decode("utf-8", errors="replace").rstrip()
            if line:
                log(line)
        rc = proc.wait()
        if rc != 0:
            raise RuntimeError(f"WSL2 build failed (exit code {rc})")
        ok, detail = _verify_elf64_dyn(out_so)
        if not ok:
            raise RuntimeError(f"Output verification failed: {detail}")
        log(f"[build] SUCCESS: {out_so} — {detail}")
        progress(0.95, detail)
        shutil.rmtree(work, ignore_errors=True)
        return out_so

    # Step A: Run gen.py (exact upstream args: sdk @ 0x02400000 + --hle, then main @ 0x00200000)
    progress(0.15, "Lifting ARM32 code to C (gen.py)...")
    log("[build] Running recomp/tools/gen.py (sdk + main)...")
    gen_script = RECOMP_DIR / "tools" / "gen.py"
    hle_syms = RECOMP_DIR / "runtime" / "hle" / "hle_symbols.txt"
    if not gen_script.is_file():
        raise RuntimeError(f"Missing pinned MHGURecomp checkout; run scripts/fetch-upstream.sh ({gen_script})")
    if not (exefs_dir / "sdk").is_file() or not (exefs_dir / "main").is_file():
        raise RuntimeError(f"Expected both exefs/sdk and exefs/main in {exefs_dir}")

    (gen_dir / "sdk").mkdir(parents=True, exist_ok=True)
    (gen_dir / "main").mkdir(parents=True, exist_ok=True)
    gen_jobs = [
        ("sdk", exefs_dir / "sdk", "0x02400000", gen_dir / "sdk", ["--hle", str(hle_syms)]),
        ("main", exefs_dir / "main", "0x00200000", gen_dir / "main", []),
    ]
    for mod_name, nso_p, base_addr, out_sub, extra_args in gen_jobs:
        if tc.mode == "wsl":
            wsl_extra = []
            for a in extra_args:
                wsl_extra.append(_to_wsl_path(Path(a)) if Path(a).exists() else a)
            cmd = [
                "wsl", "--", tc.python or "python3",
                _to_wsl_path(gen_script), mod_name, _to_wsl_path(nso_p),
                base_addr, _to_wsl_path(out_sub), *wsl_extra,
            ]
        else:
            if getattr(sys, "frozen", False):
                cmd = [
                    sys.executable, "--run-gen", str(gen_script),
                    mod_name, str(nso_p), base_addr, str(out_sub), *extra_args,
                ]
            else:
                cmd = [
                    tc.python or sys.executable, str(gen_script),
                    mod_name, str(nso_p), base_addr, str(out_sub), *extra_args,
                ]
        r = subprocess.run(cmd, capture_output=True, text=True, creationflags=_NO_WIN)
        if r.returncode != 0:
            err_txt = r.stderr[-1200:] or r.stdout[-1200:]
            if "No module named 'lz4'" in err_txt:
                err_txt += "\nInstall lz4 with: pip install lz4"
            raise RuntimeError(f"gen.py ({mod_name}) failed:\n{err_txt}")
        if r.stdout.strip():
            log(r.stdout.strip())

    # Step B: Compile generated C files + gamelib_entry.c
    c_files = sorted(gen_dir.rglob("*.c"))
    if not c_files:
        raise RuntimeError("gen.py produced no .c files")
    c_files.append(RECOMP_DIR / "tools" / "gamelib_entry.c")
    log(f"[build] Compiling {len(c_files)} C files for PS4 (btver2)...")

    base_flags = [
        "-O2",
        "-fno-strict-aliasing",
        "-ffp-contract=off",
        "-fno-math-errno",
        "-Wno-return-type",
        "-Wno-unused-label",
        "-Wno-parentheses-equality",
        "-Wno-unused-value",
        "-fvisibility=hidden",
        "-fPIC",
        "--target=x86_64-pc-freebsd12-elf",
        f"--sysroot={tc.sysroot}",
        "-isystem",
        str(Path(tc.openorbis) / "include"),
        "-isystem",
        str(Path(tc.sysroot) / "libc-overlay"),
        "-march=btver2",
        "-mtune=btver2",
        "-fno-omit-frame-pointer",
        "-ffreestanding",
        "-D__PS4__",
        "-D__OPENORBIS__",
        "-D__ORBIS__",
        f'-DGAMELIB_ID="{GAMELIB_ID}"',
    ]

    freestanding_inc = FREESTANDING_INCLUDE_DIR
    inc_dir = RECOMP_DIR / "runtime"
    jobs = max(1, os.cpu_count() or 4)
    obj_files: List[Path] = []
    done = 0

    def compile_one(src_path: Path) -> Path:
        if cancel_ev and cancel_ev.is_set():
            raise RuntimeError("Cancelled by user")
        if src_path.name == "gamelib_entry.c":
            out_obj = obj_dir / "gamelib_entry.o"
        else:
            rel = src_path.relative_to(gen_dir)
            out_obj = obj_dir / rel.with_suffix(".o")
        out_obj.parent.mkdir(parents=True, exist_ok=True)
        if tc.mode == "wsl":
            cc_cmd = [
                "wsl", "--", tc.clang, *base_flags,
                f"-I{_to_wsl_path(inc_dir)}",
                "-c", _to_wsl_path(src_path), "-o", _to_wsl_path(out_obj),
            ]
        else:
            cc_cmd = [
                tc.clang, *base_flags,
                f"-I{freestanding_inc}", f"-I{inc_dir}",
                "-c", str(src_path), "-o", str(out_obj),
            ]
        res = subprocess.run(cc_cmd, capture_output=True, text=True, creationflags=_NO_WIN)
        if res.returncode != 0:
            raise RuntimeError(f"Compile failed ({src_path.name}):\n{res.stderr[-800:]}")
        return out_obj

    if tc.mode == "wsl":
        # Write a clean LF-terminated shell script using a bash array + exported fn (zero escaping issues).
        plain_flags = " ".join(f for f in base_flags if not f.startswith("-DGAMELIB_ID="))
        gen_w = _to_wsl_path(gen_dir)
        obj_w = _to_wsl_path(obj_dir)
        inc_w = _to_wsl_path(inc_dir)
        entry_w = _to_wsl_path(RECOMP_DIR / "tools" / "gamelib_entry.c")
        script_path = work / "compile_wsl.sh"
        script_body = (
            "#!/usr/bin/env bash\n"
            "set -euo pipefail\n"
            f'mkdir -p "{obj_w}/main" "{obj_w}/sdk"\n'
            f'CC_BIN="{tc.clang}"\n'
            f'GEN_W="{gen_w}"\n'
            f'OBJ_W="{obj_w}"\n'
            f'INC_W="{inc_w}"\n'
            f'PLAIN_FLAGS="{plain_flags}"\n'
            f'GID=\'"{GAMELIB_ID}"\'\n'
            'export CC_BIN GEN_W OBJ_W INC_W PLAIN_FLAGS GID\n'
            'compile_one() {\n'
            '    local f="$1"\n'
            '    local rel="${f#$GEN_W/}"\n'
            '    # shellcheck disable=SC2086\n'
            '    "$CC_BIN" $PLAIN_FLAGS "-DGAMELIB_ID=$GID" -I"$INC_W" -c "$f" -o "$OBJ_W/${rel%.c}.o"\n'
            '}\n'
            'export -f compile_one\n'
            'find "$GEN_W/main" "$GEN_W/sdk" -name "*.c" | sort | xargs -P"$(nproc)" -I{} bash -c \'compile_one "$1"\' _ {}\n'
            '# shellcheck disable=SC2086\n'
            f'"$CC_BIN" $PLAIN_FLAGS "-DGAMELIB_ID=$GID" -I"$INC_W" -c "{entry_w}" -o "$OBJ_W/gamelib_entry.o"\n'
        )
        script_path.write_bytes(script_body.encode("utf-8"))
        progress(0.45, f"Compiling {len(c_files)} C files in WSL2...")
        res = subprocess.run(["wsl", "--", "bash", _to_wsl_path(script_path)], capture_output=True, text=True)
        if res.returncode != 0:
            raise RuntimeError(f"WSL2 compile failed:\n{res.stderr[-1200:]}")
        obj_files = sorted(obj_dir.rglob("*.o"))
    else:
        with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as ex:
            futs = [ex.submit(compile_one, f) for f in c_files]
            for fut in concurrent.futures.as_completed(futs):
                obj_files.append(fut.result())
                done += 1
                if done % 15 == 0 or done == len(c_files):
                    frac = 0.20 + 0.65 * (done / len(c_files))
                    progress(frac, f"Compiled {done}/{len(c_files)} C files...")
        obj_files.sort()

    # Step C: Link mhgugame.so
    progress(0.88, "Linking mhgugame.so...")
    log(f"[build] Linking {len(obj_files)} objects into mhgugame.so...")
    if tc.mode == "wsl":
        rsp = work / "objs.rsp"
        rsp.write_text("\n".join(_to_wsl_path(o) for o in obj_files), encoding="utf-8")
        link_cmd = [
            "wsl", "--", tc.lld, "-shared", "-Bsymbolic",
            "-z", "max-page-size=16384", "-z", "common-page-size=16384",
            "--hash-style=sysv",
            f"@{_to_wsl_path(rsp)}",
            "-o", _to_wsl_path(out_so),
        ]
        res = subprocess.run(link_cmd, capture_output=True, text=True)
        if res.returncode != 0:
            raise RuntimeError(f"Link failed:\n{res.stderr[-1200:]}")
        if tc.strip:
            subprocess.run(["wsl", "--", tc.strip, "--strip-unneeded", _to_wsl_path(out_so)], check=False)
    else:
        rsp = work / "objs.rsp"
        rsp.write_text("\n".join(f'"{str(o).replace(os.sep, "/")}"' for o in obj_files), encoding="utf-8")
        link_cmd = [
            tc.lld, "-shared", "-Bsymbolic",
            "-z", "max-page-size=16384", "-z", "common-page-size=16384",
            "--hash-style=sysv",
            f"@{rsp}",
            "-o", str(out_so),
        ]
        res = subprocess.run(link_cmd, capture_output=True, text=True, creationflags=_NO_WIN)
        if res.returncode != 0:
            raise RuntimeError(f"Link failed:\n{res.stderr[-1200:]}")
        if tc.strip:
            subprocess.run([tc.strip, "--strip-unneeded", str(out_so)], check=False, creationflags=_NO_WIN)

    ok, detail = _verify_elf64_dyn(out_so)
    if not ok:
        raise RuntimeError(f"Output verification failed: {detail}")
    log(f"[build] SUCCESS: {out_so} — {detail}")
    progress(0.95, detail)
    shutil.rmtree(work, ignore_errors=True)
    return out_so


def write_mhgurecomp_ini(dest_path: Path, auto_res: bool = True, world_controls: bool = True) -> None:
    lines = [
        "[Graphics]",
        f"RenderResolution = {'Auto' if auto_res else '1080p'}",
        "MSAA = 2x",
        "AnisotropicFiltering = 16x",
        "",
        "[Input]",
        "ButtonIcons = PlayStation",
        "",
        "[Controls]",
        "MenuConfirm = Original",
        "TitleBackExit = Off",
        "",
    ]
    if world_controls:
        lines.extend([
            "[Actions]",
            "Enable = 1",
            "ManageMenus = 0",
            "SplitDashWeaponR = 1",
            "SprintSheathes = 1",
            "",
            "[Actions.Pad]",
            "Dash = pad:rshoulder | pad:lstick",
            "WeaponR = pad:rtrigger",
            "FieldZR = pad:ltrigger+pad:rtrigger",
            "TownRun = pad:rshoulder | pad:lstick",
            "",
        ])
    dest_path.parent.mkdir(parents=True, exist_ok=True)
    dest_path.write_text("\n".join(lines), encoding="utf-8")


def load_mods_catalog() -> List[dict]:
    if not CATALOG_PATH.is_file():
        return []
    try:
        data = json.loads(CATALOG_PATH.read_text(encoding="utf-8"))
        return list(data.get("mods", []))
    except Exception:
        return []


def download_and_stage_mods(
    mod_ids: List[str],
    mods_out_dir: Path,
    log: LogFn,
    progress: ProgressFn,
    cancel_ev: Optional[threading.Event] = None,
) -> List[str]:
    catalog = {m["id"]: m for m in load_mods_catalog()}
    selected = [catalog[mid] for mid in mod_ids if mid in catalog]
    if not selected:
        return []

    dl_dir = mods_out_dir / "_downloads"
    dl_dir.mkdir(parents=True, exist_ok=True)
    staged: List[str] = []

    for idx, mod in enumerate(selected, 1):
        if cancel_ev and cancel_ev.is_set():
            break
        progress(idx / (len(selected) + 1), f"Fetching {mod['name']}...")
        archive = dl_dir / mod["filename"]
        if not archive.is_file() or archive.stat().st_size == 0:
            log(f"[mods] Downloading {mod['name']} from upstream...")
            req = urllib.request.Request(mod["url"], headers={"User-Agent": "Mozilla/5.0"})
            try:
                with urllib.request.urlopen(req, timeout=60) as resp, open(archive, "wb") as out:
                    shutil.copyfileobj(resp, out)
            except Exception as exc:
                log(f"[mods] SKIPPED {mod['name']}: {exc}")
                continue
        else:
            log(f"[mods] Using cached {mod['filename']}")

        target = mods_out_dir / mod["id"]
        if target.exists():
            shutil.rmtree(target)
        target.mkdir(parents=True, exist_ok=True)

        if archive.suffix.lower() == ".zip":
            with zipfile.ZipFile(archive, "r") as zf:
                zf.extractall(target)
            staged.append(mod["id"])
            log(f"[mods] Staged {mod['id']}")
        elif archive.suffix.lower() == ".7z":
            sz_bin = shutil.which("7z") or (r"C:\Program Files\7-Zip\7z.exe" if os.path.isfile(r"C:\Program Files\7-Zip\7z.exe") else None)
            if not sz_bin:
                log(f"[mods] NEED 7-Zip to extract {mod['filename']} — saved to {archive}")
                continue
            r = subprocess.run([sz_bin, "x", "-y", f"-o{target}", str(archive)], capture_output=True, text=True)
            if r.returncode == 0:
                staged.append(mod["id"])
                log(f"[mods] Staged {mod['id']}")
            else:
                log(f"[mods] 7z extract failed for {mod['filename']}")

    # Write load_order.txt (native Cross-Confirm handles X/O swap automatically)
    order_file = mods_out_dir / "load_order.txt"
    order_file.write_text("\n".join(sorted(staged)) + ("\n" if staged else ""), encoding="utf-8")
    progress(1.0, f"Staged {len(staged)} mods")
    return staged


def test_ps5_ftp(host: str, port: int = 2121) -> Tuple[bool, str]:
    host = host.strip()
    if not host:
        return False, "Enter your PS5 IP address first."
    try:
        ftp = ftplib.FTP()
        ftp.connect(host, int(port), timeout=6)
        ftp.login()
        has_app = False
        has_save = False
        try:
            has_app = (ftp.size(f"/data/homebrew/{TITLE_ID}/eboot.bin") or 0) > 0
        except Exception:
            pass
        try:
            ftp.cwd("/data/mhgu/save")
            has_save = True
        except Exception:
            pass
        ftp.quit()
        app_txt = f"PPSA99888 app: {'INSTALLED' if has_app else 'not installed yet'}"
        save_txt = f"saves: {'found (will preserve)' if has_save else 'none'}"
        return True, f"Connected (FTP :{port}) — {app_txt}, {save_txt}."
    except Exception as exc:
        return (
            False,
            f"FTP failed on {host}:{port} ({exc}). "
            "Make sure ftpsrv (port 2121) or etaHEN FTP (port 1337) is running on your PS5.",
        )


def _ftp_mkdirs(ftp: ftplib.FTP, remote_dir: str) -> None:
    parts = [p for p in remote_dir.replace("\\", "/").split("/") if p]
    cur = ""
    for part in parts:
        cur += "/" + part
        try:
            ftp.mkd(cur)
        except Exception:
            pass


def ftp_export_save(host: str, port: int, dest_dir: Path, log: LogFn) -> Tuple[int, int]:
    """Download /data/mhgu/save/save_0/* (and friends-id.bin if present) over FTP."""
    host = host.strip()
    if not host:
        raise ValueError("Enter your PS5 IP address first.")
    dest_save0 = dest_dir / "save_0"
    dest_save0.mkdir(parents=True, exist_ok=True)
    count = 0
    total_bytes = 0
    with ftplib.FTP() as ftp:
        ftp.connect(host, int(port), timeout=15)
        ftp.login()
        try:
            entries = ftp.nlst("/data/mhgu/save/save_0")
        except Exception as exc:
            raise RuntimeError(f"Could not list /data/mhgu/save/save_0 on PS5: {exc}") from exc
        for entry in entries:
            name = entry.replace("\\", "/").rstrip("/").split("/")[-1]
            if not name or name in (".", ".."):
                continue
            remote = f"/data/mhgu/save/save_0/{name}"
            local = dest_save0 / name
            try:
                with local.open("wb") as fh:
                    ftp.retrbinary(f"RETR {remote}", fh.write)
                sz = local.stat().st_size
                count += 1
                total_bytes += sz
                log(f"[save-export] {name} ({sz:,} bytes)")
            except Exception as exc:
                log(f"[save-export] skipped {name}: {exc}")
        # Optional friends-id.bin
        try:
            fid_local = dest_dir / "friends-id.bin"
            with fid_local.open("wb") as fh:
                ftp.retrbinary("RETR /data/mhgu/save/friends-id.bin", fh.write)
            sz = fid_local.stat().st_size
            count += 1
            total_bytes += sz
            log(f"[save-export] friends-id.bin ({sz:,} bytes)")
        except Exception:
            fid_local = dest_dir / "friends-id.bin"
            if fid_local.exists() and fid_local.stat().st_size == 0:
                fid_local.unlink()
        # Optional /data/mhgu/save/backups/<ts>/*
        try:
            b_entries = ftp.nlst("/data/mhgu/save/backups")
        except Exception:
            b_entries = []
        for be in b_entries:
            sub = be.replace("\\", "/").rstrip("/").split("/")[-1]
            if not sub or sub in (".", ".."):
                continue
            remote_sub = f"/data/mhgu/save/backups/{sub}"
            try:
                sub_files = ftp.nlst(remote_sub)
            except Exception:
                continue
            local_sub = dest_dir / "backups" / sub
            local_sub.mkdir(parents=True, exist_ok=True)
            for sf in sub_files:
                sfn = sf.replace("\\", "/").rstrip("/").split("/")[-1]
                if not sfn or sfn in (".", ".."):
                    continue
                local_f = local_sub / sfn
                try:
                    with local_f.open("wb") as fh:
                        ftp.retrbinary(f"RETR {remote_sub}/{sfn}", fh.write)
                    sz = local_f.stat().st_size
                    count += 1
                    total_bytes += sz
                except Exception:
                    if local_f.exists() and local_f.stat().st_size == 0:
                        local_f.unlink()
            log(f"[save-export] backup {sub} exported")
    log(f"[save-export] DONE: {count} file(s), {total_bytes:,} bytes -> {dest_dir}")
    return count, total_bytes


def ftp_import_save(host: str, port: int, src_dir: Path, log: LogFn) -> Tuple[int, int]:
    """Upload save_0/ (or a folder containing 'system') to /data/mhgu/save/save_0/ over FTP."""
    host = host.strip()
    if not host:
        raise ValueError("Enter your PS5 IP address first.")
    src_save0 = src_dir / "save_0" if (src_dir / "save_0" / "system").is_file() else src_dir
    if not (src_save0 / "system").is_file():
        raise FileNotFoundError(f"No 'system' save file found in {src_dir} or {src_dir / 'save_0'}.")
    count = 0
    total_bytes = 0
    with ftplib.FTP() as ftp:
        ftp.connect(host, int(port), timeout=15)
        ftp.login()
        _ftp_mkdirs(ftp, "/data/mhgu/save/save_0")
        # Back up existing PS5 system save before overwriting
        try:
            buf = bytearray()
            ftp.retrbinary("RETR /data/mhgu/save/save_0/system", buf.extend)
            if buf:
                import io
                ftp.storbinary("STOR /data/mhgu/save/save_0/system.bak", io.BytesIO(bytes(buf)))
                log(f"[save-import] Backed up existing PS5 system -> system.bak ({len(buf):,} bytes)")
        except Exception:
            pass
        for item in sorted(src_save0.iterdir()):
            if not item.is_file():
                continue
            remote = f"/data/mhgu/save/save_0/{item.name}"
            with item.open("rb") as fh:
                ftp.storbinary(f"STOR {remote}", fh)
            sz = item.stat().st_size
            count += 1
            total_bytes += sz
            log(f"[save-import] Uploaded {item.name} ({sz:,} bytes)")
        fid = src_dir / "friends-id.bin"
        if src_save0 != src_dir and fid.is_file():
            with fid.open("rb") as fh:
                ftp.storbinary("STOR /data/mhgu/save/friends-id.bin", fh)
            sz = fid.stat().st_size
            count += 1
            total_bytes += sz
            log(f"[save-import] Uploaded friends-id.bin ({sz:,} bytes)")
    log(f"[save-import] DONE: {count} file(s), {total_bytes:,} bytes -> /data/mhgu/save/save_0/")
    return count, total_bytes


def deploy_ftp(
    host: str,
    port: int,
    mhgugame_so: Optional[Path],
    dump: Optional[DumpInfo],
    ini_path: Optional[Path],
    install_app_if_missing: bool,
    mods_dir: Optional[Path],
    log: LogFn,
    progress: ProgressFn,
    cancel_ev: Optional[threading.Event] = None,
) -> None:
    host = host.strip()
    if not host:
        raise RuntimeError("Enter your PS5 IP address first.")

    # Gather upload list: (local_path, remote_path)
    uploads: List[Tuple[Path, str]] = []
    param_last: List[Tuple[Path, str]] = []

    ftp_probe = ftplib.FTP()
    ftp_probe.connect(host, int(port), timeout=10)
    ftp_probe.login()
    app_exists = False
    try:
        app_exists = (ftp_probe.size(f"/data/homebrew/{TITLE_ID}/eboot.bin") or 0) > 0
    except Exception:
        pass
    ftp_probe.quit()

    if install_app_if_missing and not app_exists and APP_DIR.is_dir():
        log(f"[ftp] {TITLE_ID} not found on PS5 — including bundled zero-game-code app.")
        for fp in sorted(APP_DIR.rglob("*")):
            if fp.is_file():
                rel = fp.relative_to(APP_DIR).as_posix()
                dest = f"/data/homebrew/{TITLE_ID}/{rel}"
                if rel == "sce_sys/param.json":
                    param_last.append((fp, dest))
                else:
                    uploads.append((fp, dest))
    elif app_exists:
        log(f"[ftp] {TITLE_ID} already installed on PS5 (e.g., via ProsperoStore) — skipping app.")

    if mhgugame_so and mhgugame_so.is_file():
        uploads.append((mhgugame_so, "/data/mhgu/mhgugame.so"))
    if ini_path and ini_path.is_file():
        uploads.append((ini_path, "/data/mhgu/mhgurecomp.ini"))

    if dump and dump.ok and dump.kind == "folder":
        if dump.exefs_path:
            ex = Path(dump.exefs_path)
            for fp in sorted(ex.rglob("*")):
                if fp.is_file():
                    rel = fp.relative_to(ex).as_posix()
                    uploads.append((fp, f"/data/mhgu/exefs/{rel}"))
        if dump.romfs_path:
            ro = Path(dump.romfs_path)
            for fp in sorted(ro.rglob("*")):
                if fp.is_file():
                    rel = fp.relative_to(ro).as_posix()
                    uploads.append((fp, f"/data/mhgu/romfs/{rel}"))

    if mods_dir and mods_dir.is_dir():
        for fp in sorted(mods_dir.rglob("*")):
            if fp.is_file() and "_downloads" not in fp.parts:
                rel = fp.relative_to(mods_dir).as_posix()
                uploads.append((fp, f"/data/mhgu/mods/{rel}"))

    total = len(uploads) + len(param_last)
    if total == 0:
        raise RuntimeError("Nothing to upload.")

    log(f"[ftp] Uploading {total:,} files to {host}:{port} (4 threads, saves preserved)...")
    dirs_lock = threading.Lock()
    made_dirs: set[str] = set()
    counter_lock = threading.Lock()
    done = [0]
    skipped = [0]

    q: "queue.Queue[Tuple[Path, str]]" = queue.Queue()
    for item in uploads:
        q.put(item)

    def worker() -> None:
        ftp = ftplib.FTP()
        ftp.connect(host, int(port), timeout=30)
        ftp.login()
        try:
            while True:
                if cancel_ev and cancel_ev.is_set():
                    break
                try:
                    local_p, remote_p = q.get_nowait()
                except queue.Empty:
                    break
                rdir = remote_p.rsplit("/", 1)[0]
                with dirs_lock:
                    need_mk = rdir not in made_dirs
                    if need_mk:
                        made_dirs.add(rdir)
                if need_mk:
                    _ftp_mkdirs(ftp, rdir)
                local_sz = local_p.stat().st_size
                try:
                    remote_sz = ftp.size(remote_p)
                except Exception:
                    remote_sz = None
                if remote_sz == local_sz and not remote_p.endswith(("mhgugame.so", "mhgurecomp.ini", "load_order.txt")):
                    with counter_lock:
                        done[0] += 1
                        skipped[0] += 1
                    continue
                with open(local_p, "rb") as fh:
                    ftp.storbinary(f"STOR {remote_p}", fh, 262144)
                with counter_lock:
                    done[0] += 1
                    if done[0] % 50 == 0 or done[0] == len(uploads):
                        progress(done[0] / total, f"Uploaded {done[0]:,}/{total:,} ({skipped[0]:,} skipped)")
        finally:
            try:
                ftp.quit()
            except Exception:
                pass

    threads = [threading.Thread(target=worker, daemon=True) for _ in range(min(4, len(uploads) or 1))]
    for t in threads:
        t.start()
    for t in threads:
        t.join()

    # Upload param.json last so ShadowMountPlus detects the complete title folder cleanly.
    if param_last and not (cancel_ev and cancel_ev.is_set()):
        ftp = ftplib.FTP()
        ftp.connect(host, int(port), timeout=20)
        ftp.login()
        for local_p, remote_p in param_last:
            _ftp_mkdirs(ftp, remote_p.rsplit("/", 1)[0])
            with open(local_p, "rb") as fh:
                ftp.storbinary(f"STOR {remote_p}", fh, 65536)
        ftp.quit()

    progress(1.0, f"FTP deploy complete ({done[0]:,} files, {skipped[0]:,} unchanged skipped)")
    log(f"[ftp] DONE: {done[0]:,} processed, {skipped[0]:,} skipped. Saves untouched.")


def export_usb(
    dest_root: Path,
    mhgugame_so: Optional[Path],
    ini_path: Optional[Path],
    include_app: bool,
    mods_dir: Optional[Path],
    log: LogFn,
    progress: ProgressFn,
) -> Path:
    dest_root.mkdir(parents=True, exist_ok=True)
    if include_app and APP_DIR.is_dir():
        progress(0.2, "Copying PPSA99888 app folder...")
        app_dest = dest_root / TITLE_ID
        if app_dest.exists():
            shutil.rmtree(app_dest)
        shutil.copytree(APP_DIR, app_dest)
        log(f"[usb] Copied {TITLE_ID}/ -> {app_dest}")

    mhgu_dest = dest_root / "mhgu"
    mhgu_dest.mkdir(parents=True, exist_ok=True)
    if mhgugame_so and mhgugame_so.is_file():
        progress(0.5, "Copying mhgugame.so...")
        shutil.copy2(mhgugame_so, mhgu_dest / "mhgugame.so")
        log(f"[usb] Copied mhgugame.so -> {mhgu_dest / 'mhgugame.so'}")
    if ini_path and ini_path.is_file():
        shutil.copy2(ini_path, mhgu_dest / "mhgurecomp.ini")
        log(f"[usb] Copied mhgurecomp.ini -> {mhgu_dest / 'mhgurecomp.ini'}")
    if mods_dir and mods_dir.is_dir():
        progress(0.75, "Copying staged mods...")
        mods_dest = mhgu_dest / "mods"
        if mods_dest.exists():
            shutil.rmtree(mods_dest)
        shutil.copytree(
            mods_dir,
            mods_dest,
            ignore=shutil.ignore_patterns("_downloads"),
        )

    readme = dest_root / "README_USB.txt"
    readme.write_text(
        f"MHGU for PS5 ({TITLE_ID}) — Offline USB Staging Folder\n"
        "======================================================\n\n"
        f"1. Copy '{TITLE_ID}/' to /data/homebrew/{TITLE_ID}/ on your PS5\n"
        "   (skip if you already installed it from ProsperoStore).\n"
        "2. Copy 'mhgu/' contents (mhgugame.so, mhgurecomp.ini, exefs/, romfs/, mods/)\n"
        "   into /data/mhgu/ on your PS5. Do NOT overwrite /data/mhgu/save/.\n"
        "3. Refresh/rescan ShadowMountPlus (or reboot) and launch MHGU from the home screen.\n",
        encoding="utf-8",
    )
    progress(1.0, f"USB staging ready: {dest_root}")
    log(f"[usb] DONE: {dest_root}")
    return dest_root
