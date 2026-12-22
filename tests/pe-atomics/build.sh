#!/usr/bin/env bash
# Build the misaligned-atomics test with vendor/llvm-mingw. Output: build/ next to this script.
#   atomics-x86_64.exe   the real test: x64 code, so its locked instructions run through box64ec and
#                        its Win32 calls reach Wine's native ARM64EC ntdll (as Steam's x64 code does)
#   atomics-arm64ec.exe  the same as native ARM64EC code (the compiler's own atomics: alignment faults
#                        here are expected and also happen on Windows on ARM; the Win32 tests are valid)
#   probe-aarch64.exe    which ARM64 primitive is atomic at which offset inside 16 bytes (probe.c); native
#                        code with 64 KB sections, so a staged copy also runs without a debugger
# Same flags as tests/pe-hello: -O2 -Wall. Docs: docs/m5/misaligned-atomics.md
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${HERE}/../.." && pwd)"
TC="${ROOT}/vendor/llvm-mingw/bin"
OUT="${HERE}/build"
[[ -x "${TC}/clang" ]] || { echo "run scripts/bootstrap-toolchain.sh first" >&2; exit 1; }
mkdir -p "${OUT}"
"${TC}/x86_64-w64-mingw32-clang" -O2 -Wall -mcx16 -o "${OUT}/atomics-x86_64.exe" "${HERE}/atomics.c" -lsynchronization
"${TC}/arm64ec-w64-mingw32-clang" -O2 -Wall -o "${OUT}/atomics-arm64ec.exe" "${HERE}/atomics.c" -lsynchronization
"${TC}/aarch64-w64-mingw32-clang" -O2 -Wall -march=armv8-a+lse+rcpc -Wl,--section-alignment,0x10000 -o "${OUT}/probe-aarch64.exe" "${HERE}/probe.c"
for f in "${OUT}"/*.exe; do
  printf '%-22s %7d bytes  %s  imports: %s\n' "$(basename "$f")" "$(stat -f %z "$f")" \
    "$("${TC}/llvm-readobj" --file-headers "$f" | sed -n 's/^ *Machine: IMAGE_FILE_MACHINE_\([A-Z0-9]*\).*/\1/p')" \
    "$("${TC}/llvm-readobj" --coff-imports "$f" | sed -n 's/^ *Name: //p' | sort -u | paste -sd' ' -)"
done
