#!/usr/bin/env bash
# Cross-build Wine for iOS (WiniOS): Unix side as arm64-apple-ios27.0 Mach-O dylibs,
# PE side (aarch64 + arm64ec = ARM64X) with llvm-mingw.
#
# Prereqs: scripts/bootstrap-wine.sh, scripts/bootstrap-toolchain.sh,
#          scripts/build-wine-tools.sh, Xcode with an iPhoneOS SDK,
#          Homebrew bison >= 3 (/opt/homebrew/opt/bison) and autoconf 2.73.
#
# Branches in vendor/wine, each one on top of the previous (patches/wine/<series>/*.patch):
#   winios/ios-build     = wine-12.0-rc3 + patches/wine/ios-build       (iOS build fixes)
#   winios/m2-merge      = ios-build     + patches/wine/inproc-server   (in-process wineserver)
#   winios/m2-integrate  = m2-merge      + patches/wine/m2-integrate    (host hooks, exec memory,
#                                                                        JIT exports, KUSER move)
# The script builds whatever vendor/wine has checked out (normally winios/m2-integrate).
# --apply-patches on a fresh checkout (at wine-12.0-rc3) creates the missing branches from
# the patch series up to --series (default m2-integrate) and checks out the last one.
#
# Usage: scripts/build-wine-ios.sh [--clean] [--apply-patches] [--series=ios-build|m2-merge|m2-integrate]
#                                  [--configure-only] [-jN] [make targets...]
#   default targets: everything (make all). Output: build/wine-ios. Keep -j at 6 or below.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SRC="${ROOT}/vendor/wine"
TOOLS="${ROOT}/vendor/wine-build-tools"
MINGW="${ROOT}/vendor/llvm-mingw"
OUT="${ROOT}/build/wine-ios"
SERIES="m2-integrate"
JOBS="-j6"
CONFIGURE_ONLY=0
APPLY=0
TARGETS=()

for a in "$@"; do
  case "$a" in
    --clean) rm -rf "${OUT}" ;;
    --apply-patches) APPLY=1 ;;
    --series=*) SERIES="${a#--series=}" ;;
    --configure-only) CONFIGURE_ONLY=1 ;;
    -j*) JOBS="$a" ;;
    -h|--help) sed -n 2,23p "$0"; exit 0 ;;
    *) TARGETS+=("$a") ;;
  esac
done

export PATH="/opt/homebrew/opt/bison/bin:${MINGW}/bin:/opt/homebrew/bin:${PATH}"
[[ "$(bison --version | head -1 | awk '{print $NF}' | cut -d. -f1)" -ge 3 ]] || { echo "error: bison >= 3 required" >&2; exit 1; }
[[ -x "${TOOLS}/tools/winebuild/winebuild" ]] || { echo "error: run scripts/build-wine-tools.sh first" >&2; exit 1; }
[[ -x "${MINGW}/bin/aarch64-w64-mingw32-clang" ]] || { echo "error: run scripts/bootstrap-toolchain.sh first" >&2; exit 1; }

if [[ ${APPLY} -eq 1 ]]; then
  # branch:patch-dir pairs, in order; each branch starts from the previous one
  chain=("ios-build:ios-build" "m2-merge:inproc-server" "m2-integrate:m2-integrate")
  base="wine-12.0-rc3"
  for entry in "${chain[@]}"; do
    branch="winios/${entry%%:*}"; dir="${ROOT}/patches/wine/${entry#*:}"
    if git -C "${SRC}" rev-parse -q --verify "${branch}" >/dev/null; then
      echo "branch ${branch} already exists; not re-applying ${dir#${ROOT}/}"
    else
      git -C "${SRC}" checkout -q -b "${branch}" "${base}"
      git -C "${SRC}" am -q "${dir}"/*.patch
    fi
    base="${branch}"
    [[ "${entry%%:*}" == "${SERIES}" ]] && break
  done
  git -C "${SRC}" checkout -q "${base}"
fi
echo "building vendor/wine at $(git -C "${SRC}" rev-parse --abbrev-ref HEAD) ($(git -C "${SRC}" rev-parse --short HEAD))"

# configure is generated; regenerate it if configure.ac is newer (the patch series
# carries both, so this normally does nothing).
if [[ "${SRC}/configure.ac" -nt "${SRC}/configure" ]]; then
  (cd "${SRC}" && autoconf)
fi
grep -q -- '--enable-winios' "${SRC}/configure" || { echo "error: ${SRC}/configure lacks --enable-winios (patches not applied?)" >&2; exit 1; }

SDK="$(xcrun --sdk iphoneos --show-sdk-path)"
IOS_TARGET="arm64-apple-ios27.0"
IOSCC="$(xcrun --sdk iphoneos -f clang)"
IOSCXX="$(xcrun --sdk iphoneos -f clang++)"

mkdir -p "${OUT}"
cd "${OUT}"

if [[ ! -f Makefile || "${SRC}/configure" -nt Makefile ]]; then
  # --host=aarch64-apple-darwin (not -ios): configure keys all Darwin logic on darwin*.
  # --enable-winios then switches the macOS-only bits off (see configure.ac).
  "${SRC}/configure" \
    --host=aarch64-apple-darwin --build="$(uname -m | sed s/arm64/aarch64/)-apple-darwin$(uname -r)" \
    --enable-winios \
    --with-wine-tools="${TOOLS}" \
    --enable-archs=aarch64,arm64ec \
    --with-mingw=llvm-mingw \
    --disable-tests \
    --without-x --without-freetype --without-fontconfig --without-gnutls \
    --without-gstreamer --without-cups --without-sane --without-gphoto \
    --without-krb5 --without-netapi --without-opencl --without-pcap \
    --without-pcsclite --without-sdl --without-usb --without-v4l2 \
    --without-vulkan --without-wayland --without-capi --without-dbus \
    --without-inotify --without-pulse --without-alsa --without-oss \
    --without-udev --without-opengl --without-ffmpeg --without-coreaudio \
    CC="${IOSCC} -target ${IOS_TARGET} -isysroot ${SDK}" \
    CXX="${IOSCXX} -target ${IOS_TARGET} -isysroot ${SDK}" \
    CFLAGS="-O2 -g" \
    LDFLAGS="-target ${IOS_TARGET} -isysroot ${SDK}" \
    > configure.log 2>&1 || { tail -25 configure.log; echo "error: configure failed (see ${OUT}/configure.log)" >&2; exit 1; }
  grep -A30 '^configure: Finished' configure.log || true
fi

[[ ${CONFIGURE_ONLY} -eq 1 ]] && exit 0

rc=0
make ${JOBS} ${TARGETS[@]+"${TARGETS[@]}"} > build.log 2>&1 || rc=$?
if [[ ${rc} -ne 0 ]]; then
  grep -E 'error:|Error [0-9]' build.log | head -40
  echo "error: make failed (see ${OUT}/build.log)" >&2; exit 1
fi
echo "ok: build in ${OUT}"
