#!/usr/bin/env bash
# Build the M3 GUI test programs with vendor/llvm-mingw. Output: build/ next to this script.
#   wingui-x86_64.exe   runs through box64ec on the device
#   wingui-aarch64.exe  native; also runs on the Mac host Wine (tests/pe-gui/host-test.sh)
#   msgbox-aarch64.exe  tests/pe-hello's MessageBox program, native
#   wingui-aarch64-64k.exe  wingui with 64 KB section alignment, like Wine's own modules: its
#                       code can be shipped as signed pages, so it runs on the device with no
#                       debugger (docs/m3/signed-dlls.md); the 4 KB ones need priming
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${HERE}/../.." && pwd)"
TC="${ROOT}/vendor/llvm-mingw/bin"
OUT="${HERE}/build"
[[ -x "${TC}/clang" ]] || { echo "run scripts/bootstrap-toolchain.sh first" >&2; exit 1; }
mkdir -p "${OUT}"
for arch in x86_64 aarch64; do
  "${TC}/${arch}-w64-mingw32-clang" -O2 -Wall -mwindows -o "${OUT}/wingui-${arch}.exe" "${HERE}/wingui.c"
done
"${TC}/aarch64-w64-mingw32-clang" -O2 -Wall -mwindows -Wl,--section-alignment,0x10000 \
  -o "${OUT}/wingui-aarch64-64k.exe" "${HERE}/wingui.c"
"${TC}/aarch64-w64-mingw32-clang" -O2 -Wall -mwindows -o "${OUT}/msgbox-aarch64.exe" "${ROOT}/tests/pe-hello/hello-gui.c"
ls -l "${OUT}"
