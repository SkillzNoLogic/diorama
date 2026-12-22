#!/usr/bin/env bash
# Host-side check of the display driver's compositor, surface conversion and input path,
# and of the app's display host (App/Runtime/wi_display.c). Runs on the Mac, no Wine and no
# phone involved: see stubs.c. PNG snapshots go to docs/m3/ (or $1).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${HERE}/../../.." && pwd)"
W="${ROOT}/vendor/wine"
B="${ROOT}/build/wine-ios"          # for include/config.h and generated headers
OUT="${ROOT}/build/host-compositor-test"
PNG="${1:-${ROOT}/docs/m3}"
[[ -f "${B}/include/config.h" ]] || { echo "build Wine first (scripts/build-wine-ios.sh)" >&2; exit 1; }
mkdir -p "${OUT}" "${PNG}"
CC="xcrun clang -target arm64-apple-macos14 -g -O1"
WINE_FLAGS="-std=gnu23 -I${W}/dlls/wineuikit.drv -I${B}/include -I${W}/include -D__WINESRC__ -DWINE_UNIX_LIB -D__WINIOS__ -fvisibility=hidden -fno-strict-aliasing -fPIC -Wall -Wno-unused-parameter"
for f in window init input vulkan; do ${CC} ${WINE_FLAGS} -c -o "${OUT}/${f}.o" "${W}/dlls/wineuikit.drv/${f}.c"; done
${CC} ${WINE_FLAGS} -c -o "${OUT}/stubs.o" "${HERE}/stubs.c"
${CC} -dynamiclib -o "${OUT}/wineuikit.so" "${OUT}"/{window,init,input,vulkan,stubs}.o
for k in 1 2; do      # two processes, each with its own copy of a driver (fake_driver.c)
  mkdir -p "${OUT}/p${k}"
  ${CC} -Wall -dynamiclib -I"${ROOT}/App/Runtime" -install_name "@rpath/p${k}/wineuikit.so" -o "${OUT}/p${k}/wineuikit.so" "${HERE}/fake_driver.c"
done
${CC} -Wall -fobjc-arc -I"${ROOT}/App/Runtime" -o "${OUT}/compositor-test" "${HERE}/main.c" "${HERE}/two.c" \
  "${ROOT}"/App/Runtime/{wi_display.c,wi_input.c,wi_vulkan.m} -framework CoreGraphics -framework CoreFoundation \
  -framework ImageIO -framework Foundation -framework QuartzCore -framework Metal
"${OUT}/compositor-test" "${OUT}" "${PNG}"
