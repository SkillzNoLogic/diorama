#!/usr/bin/env bash
# Build the exception-path / system-font test with vendor/llvm-mingw. Output: build/ next to this script.
#   exceptions-x86_64.exe   x64 code: runs through box64ec, its Win32 calls reach Wine's ARM64EC DLLs
#   exceptions-arm64ec.exe  the same as native ARM64EC code (reference)
# Docs: docs/m5/exception-loop.md
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${HERE}/../.." && pwd)"
TC="${ROOT}/vendor/llvm-mingw/bin"
OUT="${HERE}/build"
[[ -x "${TC}/clang" ]] || { echo "run scripts/bootstrap-toolchain.sh first" >&2; exit 1; }
mkdir -p "${OUT}"
for arch in x86_64 arm64ec; do
  "${TC}/${arch}-w64-mingw32-clang++" -O2 -Wall -static -o "${OUT}/exceptions-${arch}.exe" \
    "${HERE}/exceptions.cpp" -ldwrite -lgdi32 -luser32 -liphlpapi -lws2_32
done
for f in "${OUT}"/*.exe; do
  printf '%-24s %8d bytes  %s\n' "$(basename "$f")" "$(stat -f %z "$f")" \
    "$("${TC}/llvm-readobj" --file-headers "$f" | sed -n 's/^ *Machine: IMAGE_FILE_MACHINE_\([A-Z0-9]*\).*/\1/p')"
done
