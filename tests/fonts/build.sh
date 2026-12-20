#!/usr/bin/env bash
# Build fonttest.exe (tests/fonts/fonttest.c) with vendor/llvm-mingw for every PE
# architecture WiniOS runs. Output: tests/fonts/build/fonttest-<arch>.exe
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${HERE}/../.." && pwd)"
TC="${ROOT}/vendor/llvm-mingw/bin"
OUT="${HERE}/build"
[[ -x "${TC}/clang" ]] || { echo "run scripts/bootstrap-toolchain.sh first" >&2; exit 1; }
mkdir -p "${OUT}"
for arch in x86_64 aarch64 arm64ec; do
  # 64 KB section alignment like Wine's own modules: code and data never share a 16 KB
  # host page (docs/m2/first-device-run.md).
  "${TC}/${arch}-w64-mingw32-clang" -O2 -Wall -municode -Wl,--section-alignment,0x10000 \
    -o "${OUT}/fonttest-${arch}.exe" "${HERE}/fonttest.c" -lgdi32 -luser32
done
ls -l "${OUT}"/fonttest-*.exe | awk '{print $5, $9}'
