#!/usr/bin/env bash
# Build Wine's native host tools (winebuild, widl, wrc, winegcc, wmc, make_xftmpl,
# sfnt2fon, makedep, ...) for macOS into vendor/wine-build-tools.
# Any cross build of Wine (PE side via llvm-mingw, Unix side for arm64-apple-ios)
# then uses: configure --with-wine-tools=<repo>/vendor/wine-build-tools
#
# Only the tools are built ("make __tooldeps__"), not Wine itself, so no PE
# cross compiler or optional libraries are needed.
# Usage: scripts/build-wine-tools.sh [--clean] [-jN]
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SRC="${ROOT}/vendor/wine"
OUT="${ROOT}/vendor/wine-build-tools"
JOBS="-j4"

for a in "$@"; do
  case "$a" in
    --clean) rm -rf "${OUT}" ;;
    -j*) JOBS="$a" ;;
    *) echo "usage: $0 [--clean] [-jN]" >&2; exit 2 ;;
  esac
done

[[ -f "${SRC}/configure" ]] || { echo "error: ${SRC} missing; run scripts/bootstrap-wine.sh" >&2; exit 1; }

# Wine needs bison >= 3.0; macOS ships 2.3 in /usr/bin.
export PATH="/opt/homebrew/opt/bison/bin:/opt/homebrew/opt/flex/bin:/opt/homebrew/bin:${PATH}"
bison_ver="$(bison --version | head -1 | awk '{print $NF}')"
[[ "${bison_ver%%.*}" -ge 3 ]] || { echo "error: bison >= 3 required (found ${bison_ver})" >&2; exit 1; }

mkdir -p "${OUT}"
cd "${OUT}"

if [[ ! -f Makefile || "${SRC}/configure" -nt Makefile ]]; then
  # --enable-archs=none: no PE cross compiler needed for the tools.
  # Everything optional is disabled; the tools only need libc.
  "${SRC}/configure" \
    --enable-archs=none \
    --disable-tests \
    --without-x --without-freetype --without-fontconfig --without-gnutls \
    --without-gstreamer --without-cups --without-sane --without-gphoto \
    --without-krb5 --without-netapi --without-opencl --without-pcap \
    --without-pcsclite --without-sdl --without-usb --without-v4l2 \
    --without-vulkan --without-wayland --without-capi \
    --without-dbus --without-inotify --without-coreaudio --without-pulse \
    --without-alsa --without-oss --without-udev --without-xinerama \
    --without-opengl --without-ffmpeg \
    2>&1 | tee configure.log | tail -20
fi

make ${JOBS} __tooldeps__ 2>&1 | tee build.log | tail -20
[[ "${PIPESTATUS[0]}" -eq 0 ]] || { echo "error: make __tooldeps__ failed (see ${OUT}/build.log)" >&2; exit 1; }

# wrc (via --with-wine-tools) looks for <tools>/nls/locale.nls and c_*.nls; in an
# out-of-tree tools build they only exist in the source tree, so link them in.
mkdir -p nls
for f in "${SRC}"/nls/*.nls; do ln -sf "$f" "nls/$(basename "$f")"; done

# makedep is needed too and is built by configure; sanity-check the outputs.
missing=0
for t in tools/makedep tools/winebuild/winebuild tools/widl/widl tools/wrc/wrc \
         tools/winegcc/winegcc tools/wmc/wmc tools/make_xftmpl tools/sfnt2fon/sfnt2fon; do
  if [[ -x "$t" ]]; then echo "ok   $t"; else echo "MISS $t"; missing=1; fi
done
exit "${missing}"
