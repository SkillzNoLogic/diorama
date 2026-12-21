#!/usr/bin/env bash
# Builds the graphics test programs (docs/m4/graphics.md) with vendor/llvm-mingw into build/:
#   vkinfo, vktri, d3d11tri, d3d9tri, texstream  as  <name>-x86_64.exe (through box64ec on the device) and
#   <name>-aarch64.exe (native; 64 KB section alignment like Wine's DLLs, so their code can be
#   shipped as signed pages and runs with no debugger, docs/m3/signed-dlls.md).
#   --mac: also build/vkinfo-mac, a native macOS vkinfo against MoltenVK for macOS
#          (scripts/bootstrap-moltenvk.sh --macos), to compare with what the phone reports.
# Shaders: shaders/*.vert|frag -> *.inc with glslc (only if glslc is installed and the .inc is older).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${HERE}/../.." && pwd)"
TC="${ROOT}/vendor/llvm-mingw/bin"
MVK="${ROOT}/vendor/MoltenVK"
OUT="${HERE}/build"
[[ -x "${TC}/clang" ]] || { echo "run scripts/bootstrap-toolchain.sh first" >&2; exit 1; }
[[ -d "${MVK}/include/vulkan" ]] || "${ROOT}/scripts/bootstrap-moltenvk.sh"
mkdir -p "${OUT}"
if command -v glslc >/dev/null; then
  for s in "${HERE}"/shaders/*.vert "${HERE}"/shaders/*.frag; do
    [[ "${s}.inc" -nt "${s}" ]] || glslc -O -mfmt=num -o "${s}.inc" "${s}"
  done
fi
CFLAGS=(-O2 -Wall -I"${MVK}/include" -I"${HERE}")
for arch in x86_64 aarch64; do
  EXTRA=()
  [[ ${arch} == aarch64 ]] && EXTRA=(-Wl,--section-alignment,0x10000)
  "${TC}/${arch}-w64-mingw32-clang" "${CFLAGS[@]}" -mconsole ${EXTRA[@]+"${EXTRA[@]}"} -o "${OUT}/vkinfo-${arch}.exe" "${HERE}/vkinfo.c"
  "${TC}/${arch}-w64-mingw32-clang" "${CFLAGS[@]}" -mwindows ${EXTRA[@]+"${EXTRA[@]}"} -o "${OUT}/vktri-${arch}.exe" "${HERE}/vktri.c"
  "${TC}/${arch}-w64-mingw32-clang" "${CFLAGS[@]}" -mwindows ${EXTRA[@]+"${EXTRA[@]}"} -o "${OUT}/d3d11tri-${arch}.exe" "${HERE}/d3d11tri.c" \
    -ld3d11 -ldxgi -ld3dcompiler_47 -luuid
  "${TC}/${arch}-w64-mingw32-clang" "${CFLAGS[@]}" -mwindows ${EXTRA[@]+"${EXTRA[@]}"} -o "${OUT}/d3d9tri-${arch}.exe" "${HERE}/d3d9tri.c" -ld3d9
  "${TC}/${arch}-w64-mingw32-clang" "${CFLAGS[@]}" -mwindows ${EXTRA[@]+"${EXTRA[@]}"} -o "${OUT}/texstream-${arch}.exe" "${HERE}/texstream.c" \
    -ld3d11 -ldxgi -ld3d9 -ld3dcompiler_47 -luuid
done
if [[ "${1:-}" == --mac ]]; then
  [[ -f "${MVK}/macos/libMoltenVK.dylib" ]] || "${ROOT}/scripts/bootstrap-moltenvk.sh" --macos
  xcrun clang -O1 -Wall -I"${MVK}/include" -o "${OUT}/vkinfo-mac" "${HERE}/vkinfo.c"
fi
ls -l "${OUT}" | awk 'NR > 1 {print $5, $9}'
