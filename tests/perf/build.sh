#!/usr/bin/env bash
# Build the performance test programs with vendor/llvm-mingw. Output: build/ next to this script.
#   perf-x86_64.exe         CPU / runtime micro-benchmarks; runs through box64ec (dynarec or interpreter)
#   perf-aarch64.exe        the same natively: the baseline (needs a debugger on the device, 4 KB sections)
#   perf-aarch64-64k.exe    native with 64 KB section alignment, like Wine's own modules: its code can
#                           be shipped as signed pages, so it is the one that runs with no debugger
#   perf-arm64ec.exe        native ARM64EC (the ABI Wine's DLLs use in an x86-64 process)
#   perfgui-<arch>.exe      GDI / window message throughput, same variants (no arm64ec)
# Same flags as tests/pe-hello and tests/pe-gui: -O2 -Wall. x86_64 is the compiler's baseline
# x86-64 (SSE2 only, no -mavx / -march): what ordinary Windows programs are built for.
# Docs: docs/perf/benchmarks.md
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${HERE}/../.." && pwd)"
TC="${ROOT}/vendor/llvm-mingw/bin"
OUT="${HERE}/build"
[[ -x "${TC}/clang" ]] || { echo "run scripts/bootstrap-toolchain.sh first" >&2; exit 1; }
mkdir -p "${OUT}"
CFLAGS=(-O2 -Wall)
ALIGN64K=(-Wl,--section-alignment,0x10000)

for arch in x86_64 aarch64 arm64ec; do
  "${TC}/${arch}-w64-mingw32-clang" "${CFLAGS[@]}" -o "${OUT}/perf-${arch}.exe" "${HERE}/perf.c" -lntdll
done
"${TC}/aarch64-w64-mingw32-clang" "${CFLAGS[@]}" "${ALIGN64K[@]}" -o "${OUT}/perf-aarch64-64k.exe" "${HERE}/perf.c" -lntdll

for arch in x86_64 aarch64; do
  "${TC}/${arch}-w64-mingw32-clang" "${CFLAGS[@]}" -mwindows -o "${OUT}/perfgui-${arch}.exe" "${HERE}/perfgui.c"
done
"${TC}/aarch64-w64-mingw32-clang" "${CFLAGS[@]}" -mwindows "${ALIGN64K[@]}" -o "${OUT}/perfgui-aarch64-64k.exe" "${HERE}/perfgui.c"

# size, machine, section alignment and imported DLLs of each exe
for f in "${OUT}"/*.exe; do
  printf '%-26s %7d bytes  %s  align %s  imports: %s\n' "$(basename "$f")" "$(stat -f %z "$f")" \
    "$("${TC}/llvm-readobj" --file-headers "$f" | sed -n 's/^ *Machine: IMAGE_FILE_MACHINE_\([A-Z0-9]*\).*/\1/p')" \
    "$("${TC}/llvm-readobj" --file-headers "$f" | sed -n 's/^ *SectionAlignment: //p')" \
    "$("${TC}/llvm-readobj" --coff-imports "$f" | sed -n 's/^ *Name: //p' | sed 's/api-ms-win-crt-\(.*\)-l1-1-0.dll/crt-\1/' | sort -u | paste -sd' ' -)"
done
