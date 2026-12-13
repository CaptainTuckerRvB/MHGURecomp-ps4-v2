#!/usr/bin/env bash
set -euo pipefail

work=$1
vulkan=$2
sdk=$3
shift 3
objects=("$@")

ps5=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
archive=${RADV_ARCHIVE:-$vulkan/.deps/native/radv-release/lib/libvulkan_radeon.ps5.a}
export PS5_CLANG=${PS5_CLANG:-$(command -v clang || true)}
tool="$vulkan/build/host/ps5-native-tool"
native="$vulkan/tooling/native"
param="$ps5/sce_sys/param.json"

for file in "$archive" "$tool" "$param" "$sdk/bin/prospero-lld" "$vulkan/tools/radv-link.sh" "$vulkan/runtime/libc.prx"; do
    [[ -e $file ]] || { echo "missing: $file" >&2; exit 2; }
done

mkdir -p "$work/link/obj" "$work/link/stubs"
cc() { PS5_PAYLOAD_SDK="$sdk" sh "$vulkan/tooling/prospero-clang18" "$@"; }

cc -std=c++20 -O2 -fno-exceptions -fno-rtti -c "$native/app_crt.cpp" -o "$work/link/obj/app_crt.o"
stub() {
    local library=$1 source=$2
    cc -std=c11 -O2 -fPIC -c "$vulkan/$source" -o "$work/link/obj/${library}_stub.o"
    "$sdk/bin/prospero-lld" --shared -soname "${library}.prx" \
        -o "$work/link/stubs/${library}.so" "$work/link/obj/${library}_stub.o"
}
stub libSceAgc vendor/ps5/sdk/stubs/agc_canary_link_stub.c
stub libSceAgcDriver vendor/ps5/sdk/stubs/agc_driver_canary_link_stub.c

recipe="$work/link/radv-link-local.sh"
sed 's@local map="$root/build/radv-platform-local.map"@local map="${RADV_LOCAL_MAP:-$root/build/radv-platform-local.map}"@' \
    "$vulkan/tools/radv-link.sh" > "$recipe"
export RADV_LOCAL_MAP="$work/link/radv-platform-local.map"
# shellcheck source=/dev/null
source "$recipe"
radv_link_recipe "$vulkan" "$sdk" "$archive" || exit 2

# Filter out radv-link.sh's raw opendir/access defsyms so our virtual-cwd wrappers win cleanly
filtered_radv_flags=()
for flag in "${radv_link_flags[@]}"; do
    case "$flag" in
        --defsym=opendir=ps5_opendir|--defsym=access=ps5_access|--defsym=getaddrinfo=ps5_getaddrinfo|--defsym=freeaddrinfo=ps5_freeaddrinfo) continue ;;
    esac
    filtered_radv_flags+=("$flag")
done
radv_link_flags=("${filtered_radv_flags[@]}")

# Bind PS5_Shipwright/ps5/src/shims.c ps5dl_* symbols to names missing from loaded PS5 modules
shim_flags=()
for sym in isatty getresuid getresgid dl_iterate_phdr fchown fork vfork execlp readlink setsid mkstemp pathconf getnameinfo gai_strerror tmpfile clock_gettime __inet_ntoa; do
    shim_flags+=("--defsym=$sym=ps5dl_$sym")
done
shim_flags+=("--defsym=opendir=mhgu_opendir" "--defsym=access=mhgu_access" "--defsym=getaddrinfo=mhgu_getaddrinfo" "--defsym=freeaddrinfo=mhgu_freeaddrinfo")
printf '{\n    local:\n' > "$work/link/shims-local.map"
for sym in isatty getresuid getresgid dl_iterate_phdr fchown fork vfork execlp readlink setsid mkstemp pathconf getnameinfo gai_strerror tmpfile clock_gettime __inet_ntoa opendir access __wrap_getcwd __wrap_lstat gethostbyname getaddrinfo freeaddrinfo; do
    printf '        %s;\n' "$sym" >> "$work/link/shims-local.map"
done
printf '};\n' >> "$work/link/shims-local.map"
shim_flags+=(--version-script "$work/link/shims-local.map")

# Extra local: localeconv if present in platform
platform_syms=$("$sdk/bin/llvm-nm" --defined-only "$sdk/target/lib/libps5platform.a" 2>/dev/null || true)
if grep -q " T ps5_localeconv$" <<<"$platform_syms" && [[ " ${radv_link_flags[*]} " != *" --defsym=localeconv=ps5_localeconv "* ]]; then
    printf '{\n    local:\n        localeconv;\n};\n' > "$work/link/localeconv-local.map"
    radv_link_flags+=(--defsym=localeconv=ps5_localeconv --version-script "$work/link/localeconv-local.map")
fi

path_wraps=()
for name in fopen open stat lstat mkdir rmdir unlink remove rename realpath chdir getcwd; do
    path_wraps+=("--wrap=$name")
done

"$sdk/bin/prospero-lld" "${radv_linker_script[@]}" -T "$ps5/registries.ld" \
    "${path_wraps[@]}" --gc-sections --eh-frame-hdr \
    --wrap=exit --wrap=_Exit --wrap=_exit --wrap=abort \
    "${radv_link_flags[@]}" "${shim_flags[@]}" \
    --version-script "$native/app-symbols.map" --exclude-libs=ALL \
    -e _start -o "$work/link/llvm-pie.elf" \
    "$work/link/obj/app_crt.o" "${objects[@]}" \
    "$work/link/stubs/libSceAgc.so" "$work/link/stubs/libSceAgcDriver.so" \
    "${radv_link_inputs[@]}" \
    --as-needed "$sdk"/target/lib/*.so

# Strict null-import check
null_imports=$(comm -23 \
    <("$sdk/bin/llvm-nm" -D --undefined-only "$work/link/llvm-pie.elf" |
        awk '$1 == "U" { sub(/@.*/, "", $2); print $2 }' | sort -u) \
    <(for library in "$sdk"/target/lib/*.so "$work/link/stubs/libSceAgc.so" "$work/link/stubs/libSceAgcDriver.so"; do
        case ${library##*/} in libkernel_sys.so | libScePosixForWebKit.so) continue ;; esac
        "$sdk/bin/llvm-nm" -D --defined-only "$library" 2>/dev/null | awk '{ print $NF }'
    done | sort -u))
if [[ -n $null_imports ]]; then
    echo "NULL_IMPORTS_FOUND: ${null_imports//$'\n'/ }" >&2
    exit 3
fi

"$tool" link --in "$work/link/llvm-pie.elf" --out "$work/eboot.elf.new" \
    --stub-dir "$sdk/target/lib" --stub "$work/link/stubs/libSceAgc.so" \
    --stub "$work/link/stubs/libSceAgcDriver.so" --module-sdk 0x02000009 \
    --companion-sdk 0x08050001 --file-name eboot.elf

"$tool" self --sign --in "$work/eboot.elf.new" --out "$work/eboot.bin" --magic 0x1D3D154F
"$tool" self --inspect --file "$work/eboot.bin"
mv "$work/eboot.elf.new" "$work/eboot.elf"
echo "LINK_TITLE_OK: $work/eboot.bin"
