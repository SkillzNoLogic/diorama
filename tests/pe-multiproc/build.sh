#!/usr/bin/env bash
# Builds tests/pe-multiproc/multiproc.c into build/: multiproc-x86_64.exe (through box64ec; also for
# runs without a debugger) and multiproc-aarch64.exe (64 KB sections as Wine's DLLs; not signed,
# so it needs JIT on the phone).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${HERE}/../.." && pwd)"
mkdir -p "${HERE}/build"
for arch in x86_64 aarch64; do
  EXTRA=(); [[ ${arch} == aarch64 ]] && EXTRA=(-Wl,--section-alignment,0x10000)
  "${ROOT}/vendor/llvm-mingw/bin/${arch}-w64-mingw32-clang" -O2 -Wall -I"${ROOT}/vendor/MoltenVK/include" ${EXTRA[@]+"${EXTRA[@]}"} \
    -o "${HERE}/build/multiproc-${arch}.exe" "${HERE}/multiproc.c" -luser32 -lgdi32 -lole32
done
