#!/usr/bin/env bash
# Build Box64's x86-64 CPU core (interpreter + ARM64 dynarec) for WiniOS.
#
# Two targets, both out-of-tree under vendor/box64-build-ios/ (vendor/box64 is never
# modified in place: patches/box64/*.patch are applied to a private copy of the tree):
#
#   arm64ec   box64ec.dll  - Box64EC, the ARM64EC x86-64 emulator DLL Wine loads
#                            (HKLM\...\Wow64\amd64 / xtajit64 slot). PE DLL built with
#                            llvm-mingw (arm64ec-w64-mingw32). THIS is the unit WiniOS
#                            ships (see docs/m2/translator-port.md).
#   ios-core  libbox64core.a - the same CPU core compiled for arm64-apple-ios as a
#                            static library (alternative "Box64 in Wine's Unix side"
#                            plan; also a portability probe of the core on Darwin).
#
# Usage: scripts/build-box64-ios.sh [arm64ec|ios-core|all] [--keep-going]
# Env:   JOBS (default 4), BUILD_TYPE (default RelWithDebInfo), BOX64_FROM_TREE,
#        WINIOS_DUALMAP, WINIOS_TEB_TSD_SLOT, WINIOS_USD_REDIRECT, WINIOS_USD_ADDRESS (see step 3a)
#        BOX64_OUT    output directory instead of vendor/box64-build-ios (source copy and build
#                     trees both go there), e.g. BOX64_OUT=build/box64-ios-perf: a second build
#                     that leaves the DLL scripts/stage-wine-runtime.sh stages alone.
#        BOX64_OPT    C flags that replace CMake's "-O2 -g -DNDEBUG" for box64ec.dll, e.g.
#                     BOX64_OPT="-O3 -g -DNDEBUG -mcpu=apple-a14" (docs/perf/benchmarks.md)
#        BOX64_LTO=1  link box64ec.dll with ThinLTO (-flto=thin)
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SRC_ORIG="${ROOT}/vendor/box64"
OUT="${BOX64_OUT:-${ROOT}/vendor/box64-build-ios}"
[[ "${OUT}" == /* ]] || OUT="${ROOT}/${OUT}"
SRC="${OUT}/src"                     # patched copy of vendor/box64
PATCHES="${ROOT}/patches/box64"
JOBS="${JOBS:-4}"
BUILD_TYPE="${BUILD_TYPE:-RelWithDebInfo}"
LLVM_MINGW="${ROOT}/vendor/llvm-mingw"

TARGET="${1:-all}"
KEEP_GOING=""
[[ "${2:-}" == "--keep-going" || "${1:-}" == "--keep-going" ]] && KEEP_GOING="-k 0"
[[ "${TARGET}" == "--keep-going" ]] && TARGET=all

die() { echo "error: $*" >&2; exit 1; }
[[ -d "${SRC_ORIG}/.git" ]] || die "vendor/box64 missing; run scripts/bootstrap-box64.sh"

# --- 1. source copy ------------------------------------------------------------------
# Default: the pinned upstream commit (BOX64_COMMIT in bootstrap-box64.sh, exported with
# `git archive`, so commits on top of it in vendor/box64 don't matter) + patches/box64/*.patch.
# BOX64_FROM_TREE=1: copy the vendor/box64 working tree as is (branch winios/jit-split,
# for development; patches are not applied, they are the branch's commits).
# Env: WINIOS_DUALMAP (default 1) builds box64ec with the W^X dual-mapped JIT and the
# TPIDRRO_EL0 TEB access (see docs/m2/box64ec-port.md); 0 builds the stock RWX DLL.
#      WINIOS_TEB_TSD_SLOT overrides the TSD slot from shared/winios_teb.h.
mkdir -p "${OUT}"
STAMP="${OUT}/.patch-stamp"
BASE_COMMIT="$(sed -n 's/^BOX64_COMMIT="\(.*\)"/\1/p' "${ROOT}/scripts/bootstrap-box64.sh")"
[[ -n "${BASE_COMMIT}" ]] || die "BOX64_COMMIT not found in scripts/bootstrap-box64.sh"
if [[ "${BOX64_FROM_TREE:-0}" == 1 ]]; then
  echo "== copying working tree of vendor/box64 ($(git -C "${SRC_ORIG}" rev-parse --short HEAD)) to ${SRC}"
  # no rm: rsync keeps mtimes so ninja rebuilds only what changed
  rsync -a --delete --exclude .git --exclude src/git_head.h "${SRC_ORIG}/" "${SRC}/"
  echo "tree" > "${STAMP}"
else
  git -C "${SRC_ORIG}" cat-file -e "${BASE_COMMIT}^{commit}" 2>/dev/null \
    || die "vendor/box64 lacks pinned commit ${BASE_COMMIT}; run scripts/bootstrap-box64.sh"
  want_stamp="${BASE_COMMIT} $(cat "${PATCHES}"/*.patch 2>/dev/null | shasum | cut -c1-12)"
  if [[ ! -f "${STAMP}" || "$(cat "${STAMP}")" != "${want_stamp}" ]]; then
    echo "== preparing ${BASE_COMMIT:0:12} + patches in ${SRC}"
    rm -rf "${SRC}"; mkdir -p "${SRC}"
    git -C "${SRC_ORIG}" archive "${BASE_COMMIT}" | tar -x -C "${SRC}"
    shopt -s nullglob
    for p in "${PATCHES}"/*.patch; do
      echo "   applying $(basename "${p}")"
      patch -d "${SRC}" -p1 --forward --quiet < "${p}" || die "patch $(basename "${p}") failed"
    done
    shopt -u nullglob
    echo "${want_stamp}" > "${STAMP}"
  fi
fi

# --- 2. source lists, extracted from Box64's own CMakeLists.txt ----------------------
extract() { # regex-of-set-line -> comma separated absolute paths
  awk -v start="$1" '$0 ~ start {f=1; next} f && /^[[:space:]]*\)/ {exit} f' "${SRC}/CMakeLists.txt" \
    | grep -o '"[^"]*"' | tr -d '"' | sed "s|\${BOX64_ROOT}|${SRC}|" | paste -sd, -
}
INTERPRETER_STR="$(extract '^set[(]INTERPRETER$')"
DYNAREC_PASS_STR="$(extract '^[[:space:]]*set[(]DYNAREC_PASS$')"
# the parent CMakeLists appends the generic pass driver later (if(DYNAREC) block)
DYNAREC_PASS_STR="${DYNAREC_PASS_STR},${SRC}/src/dynarec/dynarec_native_pass.c"
[[ -n "${INTERPRETER_STR}" && -n "${DYNAREC_PASS_STR}" ]] || die "could not extract source lists"

# Box64 bakes the git hash into its version banner; the copy has no .git.
mkdir -p "${SRC}/src"
[[ -f "${SRC}/src/git_head.h" ]] || \
  echo "#define GITREV \"${BASE_COMMIT:0:8}+winios\"" > "${SRC}/src/git_head.h"

rc=0

# --- 3a. box64ec.dll (ARM64EC PE) ----------------------------------------------------
build_arm64ec() {
  [[ -x "${LLVM_MINGW}/bin/arm64ec-w64-mingw32-clang" ]] || die "llvm-mingw not installed (scripts/bootstrap-toolchain.sh)"
  local B="${OUT}/arm64ec" winios_args=()
  if [[ "${WINIOS_DUALMAP:-1}" == 1 ]]; then
    # WiniOS build: dual-mapped JIT (__wine_winios_jit_alloc) and NtCurrentTeb() through
    # TPIDRRO_EL0 + TSD slot (wine/winios/include/winnt.h wraps llvm-mingw's winnt.h).
    local slot="${WINIOS_TEB_TSD_SLOT:-$(sed -n 's/^#define WINIOS_TEB_TSD_SLOT[[:space:]]\{1,\}\([0-9][0-9]*\).*/\1/p' "${ROOT}/shared/winios_teb.h" | head -1)}"
    [[ -n "${slot}" ]] || die "cannot read WINIOS_TEB_TSD_SLOT from shared/winios_teb.h (set WINIOS_TEB_TSD_SLOT)"
    [[ "${slot}" == 0 ]] && echo "   warning: WINIOS_TEB_TSD_SLOT is 0 (placeholder in shared/winios_teb.h)"
    winios_args=(-DWINIOS=ON -DWINIOS_SHARED_DIR="${ROOT}/shared" -DWINIOS_TEB_TSD_SLOT="${slot}")
    # KUSER_SHARED_DATA redirect (guest 0x7ffe0000 -> Wine's WINIOS_USD_ADDRESS). The address
    # is read from Wine's header so the two can't drift; WINIOS_USD_ADDRESS=0x... overrides it,
    # WINIOS_USD_REDIRECT=0 builds without the redirect.
    local usd_desc="no KUSER redirect"
    if [[ "${WINIOS_USD_REDIRECT:-1}" == 1 ]]; then
      local wine_h="${ROOT}/vendor/wine/include/wine/winios.h"
      local usd="${WINIOS_USD_ADDRESS:-$(sed -n 's/^#define WINIOS_USD_ADDRESS[[:space:]]\{1,\}\(0[xX][0-9a-fA-F]\{1,\}\).*/\1/p' "${wine_h}" 2>/dev/null | head -1)}"
      [[ -n "${usd}" ]] || die "cannot read WINIOS_USD_ADDRESS from ${wine_h} (set WINIOS_USD_ADDRESS=0x...)"
      winios_args+=(-DWINIOS_USD_REDIRECT=ON -DWINIOS_USD_ADDRESS="${usd}")
      usd_desc="KUSER 0x7ffe0000 -> ${usd}"
    else
      winios_args+=(-DWINIOS_USD_REDIRECT=OFF)
    fi
    echo "== box64ec.dll (WiniOS: dual-mapped JIT, TEB slot ${slot}, ${usd_desc}) -> ${B}"
  else
    B="${OUT}/arm64ec-stock"
    winios_args=(-DWINIOS=OFF)
    echo "== box64ec.dll (stock: RWX JIT, x18 TEB) -> ${B}"
  fi
  if [[ -n "${BOX64_OPT:-}" || "${BOX64_LTO:-0}" == 1 ]]; then
    local opt="${BOX64_OPT:--O2 -g -DNDEBUG}"
    if [[ "${BOX64_LTO:-0}" == 1 ]]; then
      # -u "#sincos": the interpreter's sincos() call is only visible to lld after LTO code
      # generation, too late for it to pull the ARM64EC symbol out of libmingwex.
      opt="${opt} -flto=thin"
      winios_args+=("-DCMAKE_SHARED_LINKER_FLAGS=-flto=thin -Wl,-u,#sincos")
    fi
    winios_args+=("-DCMAKE_C_FLAGS_RELWITHDEBINFO=${opt}" "-DCMAKE_C_FLAGS_RELEASE=${opt}")
    echo "   C flags: ${opt}"
  fi
  PATH="${LLVM_MINGW}/bin:${PATH}" cmake -S "${SRC}/wine/box64ec" -B "${B}" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="${SRC}/wine/toolchain_mingw_arm64ec.cmake" \
    -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" "${winios_args[@]}" \
    -DINTERPRETER_STR="${INTERPRETER_STR}" \
    -DDYNAREC_PASS_STR="${DYNAREC_PASS_STR}" >"${B}.configure.log" 2>&1 \
    || { echo "   configure failed, see ${B}.configure.log"; return 1; }
  PATH="${LLVM_MINGW}/bin:${PATH}" ninja -C "${B}" -j "${JOBS}" ${KEEP_GOING} >"${B}.build.log" 2>&1
  local r=$?
  grep -E "error:|FAILED:" "${B}.build.log" | sort | uniq -c | sort -rn | head -20
  [[ $r -eq 0 ]] && ls -l "${B}/box64ec.dll"
  return $r
}

# --- 3b. libbox64core.a (arm64-apple-ios) -------------------------------------------
build_ios_core() {
  local B="${OUT}/ios-core"
  echo "== libbox64core.a (iOS) -> ${B}"
  cmake -S "${ROOT}/scripts/cmake/box64-ios-core" -B "${B}" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="${ROOT}/scripts/cmake/ios.toolchain.cmake" \
    -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" \
    -DBOX64_ROOT="${SRC}" \
    -DINTERPRETER_STR="${INTERPRETER_STR}" \
    -DDYNAREC_PASS_STR="${DYNAREC_PASS_STR}" >"${B}.configure.log" 2>&1 \
    || { echo "   configure failed, see ${B}.configure.log"; return 1; }
  ninja -C "${B}" -j "${JOBS}" ${KEEP_GOING} >"${B}.build.log" 2>&1
  local r=$?
  echo "   failed objects: $(grep -c '^FAILED:' "${B}.build.log")"
  [[ $r -eq 0 ]] && ls -l "${B}/libbox64core.a"
  return $r
}

case "${TARGET}" in
  arm64ec)  build_arm64ec || rc=1 ;;
  ios-core) build_ios_core || rc=1 ;;
  all)      build_arm64ec || rc=1; build_ios_core || rc=1 ;;
  *) die "unknown target ${TARGET}" ;;
esac
exit ${rc}
