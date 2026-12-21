#!/usr/bin/env bash
# Mac test bed for 32-bit Windows programs (docs/m4/wow64.md §4): the host Wine of
# scripts/build-prefix-template.sh (macOS arm64, 16 KB pages, TEB in TSD slot 6, KUSER at
# 0x7fffe0000) plus the i386 PE side, from the worktree vendor/wine-wow64-host
# (branch winios/wow64-host) into build/wine-host-wow64.
# An arm64 macOS process has the same 4 GB page zero as the iOS app, so what fails here for
# 32-bit code fails on the phone too.
#
# Usage: scripts/build-wine-host-wow64.sh [-jN] [make targets...]
# Env:   WINE_SRC, WINE_OUT (absolute paths) override the worktree and build dir.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SRC="${WINE_SRC:-${ROOT}/vendor/wine-wow64-host}"
OUT="${WINE_OUT:-${ROOT}/build/wine-host-wow64}"
TOOLS="${ROOT}/vendor/wine-build-tools"
MINGW="${ROOT}/vendor/llvm-mingw"
JOBS="-j4"; TARGETS=()
for a in "$@"; do case "$a" in -j*) JOBS="$a" ;; *) TARGETS+=("$a") ;; esac; done
export PATH="/opt/homebrew/opt/bison/bin:${MINGW}/bin:/opt/homebrew/bin:${PATH}"
mkdir -p "${OUT}"; cd "${OUT}"
if [[ ! -f Makefile || "${SRC}/configure" -nt Makefile ]]; then
  # __WINIOS__ for the aarch64/arm64ec sides only (TEB in the TSD slot); i386 code is guest code.
  "${SRC}/configure" \
    --with-wine-tools="${TOOLS}" \
    --enable-archs=i386,aarch64,arm64ec --with-mingw=llvm-mingw --disable-tests \
    --without-x --without-freetype --without-fontconfig --without-gnutls \
    --without-gstreamer --without-cups --without-sane --without-gphoto \
    --without-krb5 --without-netapi --without-opencl --without-pcap \
    --without-pcsclite --without-sdl --without-usb --without-v4l2 \
    --without-vulkan --without-wayland --without-capi --without-dbus \
    --without-inotify --without-pulse --without-alsa --without-oss \
    --without-udev --without-opengl --without-ffmpeg --without-coreaudio \
    CFLAGS="-O2 -g -D__WINIOS__" aarch64_CFLAGS="-g -O2 -D__WINIOS__" arm64ec_CFLAGS="-g -O2 -D__WINIOS__" \
    > configure.log 2>&1 || { tail -20 configure.log; echo "error: configure failed" >&2; exit 1; }
fi
make ${JOBS} ${TARGETS[@]+"${TARGETS[@]}"} > build.log 2>&1 || { grep -E ' error:|Error [0-9]' build.log | head -20; echo "error: make failed (${OUT}/build.log)" >&2; exit 1; }
echo "ok: ${OUT}"
