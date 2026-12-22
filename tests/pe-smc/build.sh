#!/usr/bin/env bash
# Build the changed-code test with vendor/llvm-mingw. Output: build/smc-x86_64.exe (x64: runs through box64ec).
# Docs: docs/m5/exception-loop.md section 12
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TC="$(cd "${HERE}/../.." && pwd)/vendor/llvm-mingw/bin"
[[ -x "${TC}/clang" ]] || { echo "run scripts/bootstrap-toolchain.sh first" >&2; exit 1; }
mkdir -p "${HERE}/build"
"${TC}/x86_64-w64-mingw32-clang" -O2 -Wall -o "${HERE}/build/smc-x86_64.exe" "${HERE}/smc.c"
ls -l "${HERE}/build/smc-x86_64.exe"
