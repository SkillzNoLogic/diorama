#!/usr/bin/env bash
# Build winefix.c and viewformats.c (D3D11 render targets with views of other formats) with vendor/llvm-mingw. Output: build/ next to this script.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TC="$(cd "${HERE}/../.." && pwd)/vendor/llvm-mingw/bin"
mkdir -p "${HERE}/build"
for arch in x86_64 aarch64; do
  "${TC}/${arch}-w64-mingw32-clang" -O2 -Wall -static -o "${HERE}/build/winefix-${arch}.exe" "${HERE}/winefix.c" -luser32 -lntdll
  "${TC}/${arch}-w64-mingw32-clang" -O2 -Wall -static -o "${HERE}/build/viewformats-${arch}.exe" "${HERE}/viewformats.c" -ld3d11 -ldxgi -ld3dcompiler -luser32 -ldxguid -luuid
done
