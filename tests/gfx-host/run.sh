#!/usr/bin/env bash
# Mac test of the app's Metal layer host (App/Runtime/wi_vulkan.m) with MoltenVK for macOS
# (scripts/bootstrap-moltenvk.sh --macos). See metal_host_test.m. docs/m4/graphics.md.
#   tests/gfx-host/run.sh            frames, pause, resize
#   (always also runs with WINIOS_VK_READBACK=30: the debug read-back's checksum is checked)
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${HERE}/../.." && pwd)"
MVK="${ROOT}/vendor/MoltenVK"
OUT="${ROOT}/build/DD-graphics/gfx-host"
[[ -f "${MVK}/macos/libMoltenVK.dylib" ]] || "${ROOT}/scripts/bootstrap-moltenvk.sh" --macos
mkdir -p "${OUT}"
xcrun clang -fobjc-arc -O1 -g -Wall -I"${ROOT}/App/Runtime" -I"${MVK}/include" \
  -framework Foundation -framework QuartzCore -framework Metal -framework AppKit \
  -o "${OUT}/metal_host_test" "${HERE}/metal_host_test.m" "${ROOT}/App/Runtime/wi_vulkan.m"
rc=0
echo "== plain"; "${OUT}/metal_host_test" "${MVK}/macos/libMoltenVK.dylib" || rc=1
echo "== WINIOS_VK_READBACK=30"; WINIOS_VK_READBACK=30 "${OUT}/metal_host_test" "${MVK}/macos/libMoltenVK.dylib" || rc=1
exit $rc
