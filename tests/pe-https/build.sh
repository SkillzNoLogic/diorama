#!/usr/bin/env bash
# Build the HTTPS / schannel test (docs/m5/tls.md) with vendor/llvm-mingw:
# build/https-{aarch64,x86_64,arm64ec}.exe
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${HERE}/../.." && pwd)"
TC="${ROOT}/vendor/llvm-mingw/bin"
OUT="${HERE}/build"
mkdir -p "${OUT}"
for arch in aarch64 x86_64 arm64ec; do
  "${TC}/${arch}-w64-mingw32-clang" -O2 -Wall -o "${OUT}/https-${arch}.exe" "${HERE}/https.c" "${HERE}/https-wininet.c" \
    -lwinhttp -lwininet -lsecur32 -lcrypt32 -lws2_32
done
ls -la "${OUT}"/*.exe
