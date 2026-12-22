#!/usr/bin/env bash
# Build the in-process wineserver as a static library and (for the host) run the test harness.
#
#   tests/inproc-server/build.sh host   # macOS arm64: build lib + harness, run harness
#   tests/inproc-server/build.sh ios    # arm64-apple-ios27.0: compile + link the lib only
#
# The library is built straight from vendor/wine-server-wt/server/*.c with
# -DWINESERVER_LIBRARY (no main()), then pre-linked with `ld -r` so that only the
# wineserver_* API stays global: the server's generic names (current, fatal_error,
# debug_level, main_loop, ...) can't clash with the app or other static libraries.
#
# config.h comes from a configured Wine build dir:
#   host: build/wine-inproc-host (configured by this script if missing)
#   ios:  build/wine-ios-probe   (the iOS cross-configure from docs/m2/wine-port-map.md §6),
#         override with IOS_BUILD_DIR=...
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
WT="${WINE_SRC:-${ROOT}/vendor/wine-server-wt}"
TARGET="${1:-host}"
OUT="${ROOT}/build/inproc-server-test/${TARGET}"
export PATH="/opt/homebrew/opt/bison/bin:${PATH}"

case "${TARGET}" in
  host)
    BUILD="${ROOT}/build/wine-inproc-host"
    CC=(xcrun --sdk macosx clang -arch arm64)
    if [[ ! -f "${BUILD}/include/config.h" ]]; then
      mkdir -p "${BUILD}"
      (cd "${BUILD}" && "${WT}/configure" --enable-archs=none --disable-tests \
          --with-wine-tools="${ROOT}/vendor/wine-build-tools" \
          --without-x --without-freetype --without-fontconfig --without-gnutls --without-gstreamer \
          --without-cups --without-sane --without-gphoto --without-krb5 --without-netapi \
          --without-opencl --without-pcap --without-pcsclite --without-sdl --without-usb \
          --without-v4l2 --without-vulkan --without-wayland --without-capi --without-dbus \
          --without-inotify --without-coreaudio --without-pulse --without-alsa --without-oss \
          --without-udev --without-xinerama --without-opengl --without-ffmpeg > configure.log 2>&1)
    fi
    ;;
  ios)
    BUILD="${IOS_BUILD_DIR:-${ROOT}/build/wine-ios-probe}"
    SDK="$(xcrun --sdk iphoneos --show-sdk-path)"
    CC=(xcrun --sdk iphoneos clang -target arm64-apple-ios27.0 -isysroot "${SDK}")
    [[ -f "${BUILD}/include/config.h" ]] || { echo "error: ${BUILD}/include/config.h missing (iOS configure)" >&2; exit 1; }
    ;;
  *) echo "usage: $0 host|ios" >&2; exit 2 ;;
esac

rm -rf "${OUT}"
mkdir -p "${OUT}/obj"

CFLAGS=(-std=gnu23 -I"${WT}/server" -I"${BUILD}/include" -I"${WT}/include"
        -D__WINESRC__ -DWINE_UNIX_LIB -DWINESERVER_LIBRARY
        -Wall -Werror=implicit-function-declaration -fvisibility=hidden -fno-strict-aliasing
        -fno-stack-protector -fno-common -g -O2)

# server sources, as listed in server/Makefile.in
SOURCES=$(awk '/^SOURCES/{f=1;next} f&&/^$/{f=0} f' "${WT}/server/Makefile.in" | tr -d '\\\t ' | grep '\.c$')

echo "== compiling $(echo "${SOURCES}" | wc -l | tr -d ' ') server files for ${TARGET}"
pids=()
nfail=0
for src in ${SOURCES}; do
  obj="${OUT}/obj/${src%.c}.o"
  extra=(-DWINE_INPROC_UNUSED)
  [[ "${src}" == unicode.c ]] && extra=(-DBINDIR='"/usr/local/bin"' -DDATADIR='"/usr/local/share"')
  "${CC[@]}" "${CFLAGS[@]}" ${extra[@]+"${extra[@]}"} -c "${WT}/server/${src}" -o "${obj}" 2> "${obj%.o}.log" &
  pids+=($!)
  if (( ${#pids[@]} >= 4 )); then wait "${pids[0]}" || nfail=$((nfail+1)); pids=("${pids[@]:1}"); fi
done
for p in "${pids[@]}"; do wait "$p" || nfail=$((nfail+1)); done
cat "${OUT}"/obj/*.log
(( nfail == 0 )) || { echo "error: ${nfail} file(s) failed to compile" >&2; exit 1; }

# pre-link, keeping only the public API global
cat > "${OUT}/exports.txt" <<EOF
_wineserver_thread_start
_wineserver_thread_stop
_wineserver_inproc_new_client
_wineserver_inproc_kill_all
_wineserver_inproc_setenv
_wineserver_inproc_mach_port
EOF
"${CC[@]}" -r -nostdlib -Wl,-exported_symbols_list,"${OUT}/exports.txt" "${OUT}"/obj/*.o -o "${OUT}/wineserver_inproc.o"
rm -f "${OUT}/libwineserver_inproc.a"
xcrun ar rcs "${OUT}/libwineserver_inproc.a" "${OUT}/wineserver_inproc.o"
echo "== ${OUT}/libwineserver_inproc.a; global symbols:"
xcrun nm -gU "${OUT}/libwineserver_inproc.a" | grep -v ':$' | sed 's/^/   /'

# the lib must link on its own into an executable (all undefined refs resolved by libSystem)
cat > "${OUT}/linkcheck.c" <<'EOF'
#include "wineserver_inproc.h"
int main(void) { int fd; return wineserver_thread_start( &fd, "/nonexistent", 0 ); }
EOF
"${CC[@]}" -I"${WT}/server" "${OUT}/linkcheck.c" "${OUT}/libwineserver_inproc.a" -o "${OUT}/linkcheck"
echo "== link check ok (${TARGET})"

if [[ "${TARGET}" == host ]]; then
  "${CC[@]}" -std=gnu23 -I"${WT}/server" -I"${BUILD}/include" -I"${WT}/include" -D__WINESRC__ -DWINE_UNIX_LIB \
      -Wall -g -O1 "${ROOT}/tests/inproc-server/harness.c" "${OUT}/libwineserver_inproc.a" -o "${OUT}/harness"
  echo "== running harness"
  "${OUT}/harness" "${WT}/nls" "$(mktemp -d "${TMPDIR:-/tmp}/inproc-prefix.XXXXXX")"
fi
