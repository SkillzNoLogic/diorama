#!/usr/bin/env bash
# Build the M3 GUI test programs with vendor/llvm-mingw. Output: build/ next to this script.
#   wingui-x86_64.exe   runs through box64ec on the device
#   wingui-aarch64.exe  native; also runs on the Mac host Wine (tests/pe-gui/host-test.sh)
#   msgbox-aarch64.exe  tests/pe-hello's MessageBox program, native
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
"${TC}/aarch64-w64-mingw32-clang" -O2 -Wall -mwindows -o "${OUT}/msgbox-aarch64.exe" "${ROOT}/tests/pe-hello/hello-gui.c"
ls -l "${OUT}"
