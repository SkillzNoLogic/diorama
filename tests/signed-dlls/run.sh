#!/usr/bin/env bash
# Host test of the signed-DLL path (docs/m3/signed-dlls.md), macOS arm64 (16 KB pages):
#   1. packs real Wine PE modules with scripts/make-signed-dll-code.py (macOS dylibs),
#   2. test:        App/Runtime/wi_signed.c looks every file up by content and vm_remap()s its
#                   code to the assigned / arbitrary bases; byte-compared with what Wine's
#                   loader produces for that base and view (Wine's own relocation and ARM64X
#                   fixup code, extracted from dlls/ntdll/unix/virtual.c); real ntdll.dll
#                   functions are executed from the remapped pages,
#   3. winios_test: ntdll's side (dlls/ntdll/unix/winios.c): hook table v1/v2/v3, signed
#                   range tracking, map failure recovery, replacing signed pages by primed ones.
#
# Usage: tests/signed-dlls/run.sh [--all] [--pe DIR] [--fixed-base=skip]
#   default PE set: the staged runtime (build/wine-runtime/wine/lib/wine/aarch64-windows)
#   --all:          every module of the iOS Wine build (build/wine-ios, stripped like the
#                   staging script does, ~750 files) plus box64ec.dll; snapshot in build/signed-dlls/pe-all
#   --pe DIR:       any directory of PE files
# Environment: WINE_SRC (default vendor/wine, the integrated winios/m3 branch; the original
# worktree vendor/wine-signed-wt if that checkout has no hooks v3): the tree whose
# virtual.c / winios.c is tested.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
T="${ROOT}/tests/signed-dlls"
OUT="${ROOT}/build/signed-dlls/test"
PE="${ROOT}/build/wine-runtime/wine/lib/wine/aarch64-windows"
GEN_ARGS=()
while [ $# -gt 0 ]; do
  case "$1" in
    --all)
      PE="${ROOT}/build/signed-dlls/pe-all"
      if [ ! -d "${PE}" ]; then
        mkdir -p "${PE}"
        find "${ROOT}/build/wine-ios/dlls" "${ROOT}/build/wine-ios/programs" -path '*aarch64-windows/*' -type f \
             ! -name '*.o' ! -name '*.a' ! -name '*.res' ! -name '*.c' -print0 |
          while IFS= read -r -d '' f; do
            "${ROOT}/vendor/llvm-mingw/bin/llvm-strip" --strip-debug -o "${PE}/$(basename "$f")" "$f"
          done
        cp "${ROOT}/vendor/box64-build-ios/arm64ec/box64ec.dll" "${PE}/xtajit64.dll"
      fi ;;
    --pe) PE="$2"; shift ;;
    --fixed-base=*) GEN_ARGS+=("$1") ;;
    *) echo "unknown option $1" >&2; exit 2 ;;
  esac
  shift
done
[ -d "${PE}" ] || { echo "no PE directory ${PE} (scripts/stage-wine-runtime.sh, or --all / --pe DIR)" >&2; exit 1; }

W="${WINE_SRC:-${ROOT}/vendor/wine}"
grep -qs signed_image_find "${W}/include/wine/winios_host.h" || W="${ROOT}/vendor/wine-signed-wt"
grep -qs signed_image_find "${W}/include/wine/winios_host.h" || { echo "error: ${W} has no host hooks v3 (branch winios/m3)" >&2; exit 1; }
CFG=""
for c in "${ROOT}/build/wine-inproc-host/include" "${ROOT}/build/wine-host/include" "${ROOT}/build/wine-ios-signed/include" "${ROOT}/build/wine-ios/include"; do
  [ -f "$c/config.h" ] && { CFG="$c"; break; }
done
[ -n "${CFG}" ] || { echo "error: need a configured Wine build tree for config.h" >&2; exit 1; }

rm -rf "${OUT}"; mkdir -p "${OUT}/code" "${OUT}/tmp"
echo "== pack ${PE} (Wine source ${W#${ROOT}/})"
# The device's arena for fixed-base images (0x78_0000_0000) lies where macOS puts malloc
# zones at random; the test uses a range that is free in every macOS process (2 TB).
python3 "${ROOT}/scripts/make-signed-dll-code.py" -q --platform macos --out "${OUT}/code" --arena-base 0x20000000000 \
        --report "${OUT}/report.json" ${GEN_ARGS[@]+"${GEN_ARGS[@]}"} "${PE}"

# Wine's own image fixup code, verbatim, for the reference loader
for fn in apply_arm64x_relocations update_arm64x_mapping get_data_dir process_relocation_block; do
  awk -v fn="${fn}" '
    $0 ~ "^static .*[ *]" fn "\\(" { on = 1 }
    on { print }
    on && /^}/ { on = 0; print "" }' "${W}/dlls/ntdll/unix/virtual.c"
done > "${OUT}/wine_virtual_extract.inc"
[ "$(grep -c '^static ' "${OUT}/wine_virtual_extract.inc")" -eq 4 ] || { echo "error: couldn't extract Wine's fixup functions" >&2; exit 1; }

WINE_CFLAGS=(-DWINE_UNIX_LIB -D__WINESRC__ -I"${CFG}" -I"${W}/include" -I"${W}/dlls/ntdll" -I"${W}/dlls/ntdll/unix")
CFLAGS=(-O1 -g -Wall -Wno-unused-function)
cc "${CFLAGS[@]}" "${WINE_CFLAGS[@]}" -I"${OUT}" -I"${T}" -c "${T}/ref_loader.c" -o "${OUT}/ref_loader.o"
cc "${CFLAGS[@]}" -DWI_SIGNED_STANDALONE -c "${ROOT}/App/Runtime/wi_signed.c" -o "${OUT}/wi_signed.o"
cc "${CFLAGS[@]}" -I"${ROOT}/App/Runtime" -I"${T}" "${T}/test.c" "${OUT}/ref_loader.o" "${OUT}/wi_signed.o" -o "${OUT}/test"
cc "${CFLAGS[@]}" "${WINE_CFLAGS[@]}" -c "${W}/dlls/ntdll/unix/winios.c" -o "${OUT}/winios.o"
cc "${CFLAGS[@]}" -I"${W}/include" -I"${ROOT}/App/Runtime" "${T}/winios_test.c" "${OUT}/winios.o" "${OUT}/wi_signed.o" -o "${OUT}/winios_test"

"${OUT}/test" "${OUT}/code" "${PE}" "${OUT}/tmp"
"${OUT}/winios_test" "${OUT}/code" "${PE}"
