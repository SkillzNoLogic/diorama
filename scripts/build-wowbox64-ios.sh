#!/usr/bin/env bash
# Build Box64's 32-bit x86 CPU backend for Wine's WoW64 (wowbox64.dll, an aarch64 PE DLL that
# Wine loads as the x86 CPU of a 32-bit process; HKLM\Software\Microsoft\Wow64\x86 or the
# xtajit.dll slot). docs/m4/wow64.md.
#
# Source: the Box64 worktree build/box64-ios-wow64/src (branch winios/wow64 = winios/jit-split,
# i.e. pinned upstream + patches/box64, + WoW64 commits). Create it with
#   git -C vendor/box64 worktree add "$PWD/build/box64-ios-wow64/src" -b winios/wow64 winios/jit-split
# Output: build/box64-ios-wow64/wow64[-stock]/wowbox64.dll
#
# Usage: scripts/build-wowbox64-ios.sh [--stock]
#   --stock   upstream configuration (x18 TEB, RWX JIT, image base 0x004c0000): Linux/Hangover
#             behaviour, for comparison only
# Env:   JOBS (default 4), BUILD_TYPE (default RelWithDebInfo), BOX64_SRC, BOX64_OUT
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT="${BOX64_OUT:-${ROOT}/build/box64-ios-wow64}"
SRC="${BOX64_SRC:-${OUT}/src}"
JOBS="${JOBS:-4}"
BUILD_TYPE="${BUILD_TYPE:-RelWithDebInfo}"
LLVM_MINGW="${ROOT}/vendor/llvm-mingw"
STOCK=0
[[ "${1:-}" == "--stock" ]] && STOCK=1
die() { echo "error: $*" >&2; exit 1; }
[[ -f "${SRC}/wine/wow64/wowbox64.c" ]] || die "no Box64 tree at ${SRC} (see the header of this script)"

extract() { # regex-of-set-line -> comma separated absolute paths (as scripts/build-box64-ios.sh)
  awk -v start="$1" '$0 ~ start {f=1; next} f && /^[[:space:]]*\)/ {exit} f' "${SRC}/CMakeLists.txt" \
    | grep -o '"[^"]*"' | tr -d '"' | sed "s|\${BOX64_ROOT}|${SRC}|" | paste -sd, -
}
INTERPRETER_STR="$(extract '^set[(]INTERPRETER$')"
DYNAREC_PASS_STR="$(extract '^[[:space:]]*set[(]DYNAREC_PASS$'),${SRC}/src/dynarec/dynarec_native_pass.c"
DYNAREC_ASM_STR="$(awk '/arm64_prolog.S/ && !d {print; d=1; getline; print; getline; print; getline; print}' "${SRC}/CMakeLists.txt" \
  | grep -o '"[^"]*"' | tr -d '"' | sed "s|\${BOX64_ROOT}|${SRC}|" | paste -sd, -)"
[[ -n "${INTERPRETER_STR}" && -n "${DYNAREC_PASS_STR}" && -n "${DYNAREC_ASM_STR}" ]] || die "could not extract source lists"
[[ -f "${SRC}/src/git_head.h" ]] || echo "#define GITREV \"$(git -C "${SRC}" rev-parse --short=8 HEAD)+wow64\"" > "${SRC}/src/git_head.h"

args=()
if [[ ${STOCK} -eq 1 ]]; then
  B="${OUT}/wow64-stock"; args=(-DWINIOS=OFF)
else
  B="${OUT}/wow64"
  slot="$(sed -n 's/^#define WINIOS_TEB_TSD_SLOT[[:space:]]\{1,\}\([0-9][0-9]*\).*/\1/p' "${ROOT}/shared/winios_teb.h" | head -1)"
  [[ -n "${slot}" ]] || die "cannot read WINIOS_TEB_TSD_SLOT from shared/winios_teb.h"
  args=(-DWINIOS=ON -DWINIOS_SHARED_DIR="${ROOT}/shared" -DWINIOS_TEB_TSD_SLOT="${slot}")
fi
echo "== wowbox64.dll ($([[ ${STOCK} -eq 1 ]] && echo stock || echo WiniOS)) from ${SRC} ($(git -C "${SRC}" rev-parse --short HEAD 2>/dev/null)) -> ${B}"
PATH="${LLVM_MINGW}/bin:${PATH}" cmake -S "${SRC}/wine/wow64" -B "${B}" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="${SRC}/wine/toolchain_mingw.cmake" \
  -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" "${args[@]}" \
  -DINTERPRETER_STR="${INTERPRETER_STR}" -DDYNAREC_PASS_STR="${DYNAREC_PASS_STR}" \
  -DDYNAREC_ASM_STR="${DYNAREC_ASM_STR}" >"${B}.configure.log" 2>&1 \
  || { tail -20 "${B}.configure.log"; die "configure failed, see ${B}.configure.log"; }
PATH="${LLVM_MINGW}/bin:${PATH}" ninja -C "${B}" -j "${JOBS}" >"${B}.build.log" 2>&1
r=$?
grep -E "error:|FAILED:" "${B}.build.log" | sort | uniq -c | sort -rn | head -20
[[ $r -eq 0 ]] && ls -l "${B}/wowbox64.dll"
exit $r
