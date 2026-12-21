#!/usr/bin/env bash
# Build the M4 input test program with vendor/llvm-mingw. Output: build/ next to this script.
#   inputcheck-x86_64.exe   runs through box64ec on the device
#   inputcheck-aarch64.exe  native; also runs on the Mac host Wine (tests/pe-input/host/run-wine.sh)
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${HERE}/../.." && pwd)"
TC="${ROOT}/vendor/llvm-mingw/bin"
OUT="${HERE}/build"
[[ -x "${TC}/clang" ]] || { echo "run scripts/bootstrap-toolchain.sh first" >&2; exit 1; }
mkdir -p "${OUT}"
for arch in x86_64 aarch64; do
  "${TC}/${arch}-w64-mingw32-clang" -O2 -Wall -mwindows -o "${OUT}/inputcheck-${arch}.exe" "${HERE}/inputcheck.c"
done
ls -l "${OUT}"
