#!/usr/bin/env bash
# Build tests/pe-crash/crash.c for x86-64 and ARM64 (64 KB sections: runs with no debugger).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TC="${HERE}/../../vendor/llvm-mingw/bin"
mkdir -p "${HERE}/build"
"${TC}/x86_64-w64-mingw32-clang" -O1 -Wall -o "${HERE}/build/crash-x86_64.exe" "${HERE}/crash.c" -luser32
"${TC}/aarch64-w64-mingw32-clang" -O1 -Wall -Wl,--section-alignment,0x10000 -o "${HERE}/build/crash-aarch64-64k.exe" "${HERE}/crash.c" -luser32
# mapimg.c: Notepad++'s plugin architecture check, step by step
"${TC}/x86_64-w64-mingw32-clang" -O1 -Wall -municode -o "${HERE}/build/mapimg-x86_64.exe" "${HERE}/mapimg.c"
"${TC}/aarch64-w64-mingw32-clang" -O1 -Wall -municode -Wl,--section-alignment,0x10000 -o "${HERE}/build/mapimg-aarch64-64k.exe" "${HERE}/mapimg.c"
ls -la "${HERE}/build"
