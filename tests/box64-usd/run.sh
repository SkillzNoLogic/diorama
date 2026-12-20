#!/usr/bin/env bash
# Host test (macOS arm64) of box64ec's KUSER_SHARED_DATA redirect (WINIOS_USD_REDIRECT):
# the helpers in src/include/winios_usd.h, Box64's real interpreter operand decoding
# (src/emu/x64run_private.c: GetEd/GetEb/GetEx/GetEA) and the real dynarec address
# generation (geted() from src/dynarec/arm64/dynarec_arm64_helper.c, pass 3): the ARM64
# code it emits is executed and must produce the relocated address.
# A fake KUSER_SHARED_DATA page is mapped read-only at WINIOS_USD_ADDRESS; 0x7ffe0000 is
# inside the Mac's 4 GB __PAGEZERO, so an unredirected access faults as on iOS.
# Runs once per address: Wine's current WINIOS_USD_ADDRESS (vendor/wine/include/wine/winios.h)
# and 0x3007ffe0000 (another delta wider than 32 bits), or the addresses given as arguments.
# (The earlier 0x7fffe0000 is already taken in a macOS process, as it was on iOS.)
# Usage: tests/box64-usd/run.sh [0xADDR ...]   (source: vendor/box64 working tree)
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${HERE}/../.." && pwd)"
B="${BOX64_SRC:-${ROOT}/vendor/box64}"
OUT="${ROOT}/build/box64-usd-test"
mkdir -p "${OUT}"
addrs=("$@")
if [[ ${#addrs[@]} -eq 0 ]]; then
  wine_addr="$(sed -n 's/^#define WINIOS_USD_ADDRESS[[:space:]]\{1,\}\(0[xX][0-9a-fA-F]\{1,\}\).*/\1/p' "${ROOT}/vendor/wine/include/wine/winios.h" | head -1)"
  addrs=(${wine_addr:+"${wine_addr}"} 0x3007ffe0000)
fi
rc=0
for a in "${addrs[@]}"; do
  echo "== WINIOS_USD_ADDRESS=${a}"
  o="${OUT}/${a}"; mkdir -p "${o}"
  CFLAGS=(-O1 -g -D_XOPEN_SOURCE=700 -D_DARWIN_C_SOURCE -DARM64 -DWINIOS_USD_REDIRECT
    "-DWINIOS_USD_ADDRESS=${a}ull" -D__NR_brk=17 -w
    -include "${ROOT}/scripts/cmake/box64-ios-core/compat/darwin_compat.h"
    -I"${ROOT}/scripts/cmake/box64-ios-core/compat" -I"${B}/src/include" -I"${B}/src" -I"${B}/src/emu" -I"${B}/src/dynarec")
  clang -c "${CFLAGS[@]}" "${B}/src/emu/x64run_private.c" -o "${o}/x64run_private.o"
  clang -c "${CFLAGS[@]}" -DDYNAREC -DSTEP=3 "${B}/src/dynarec/arm64/dynarec_arm64_helper.c" -o "${o}/helper3.o"
  clang -c -O1 -w "${B}/src/dynarec/arm64/arm64_immenc.c" -o "${o}/immenc.o"
  clang -c -O1 -w "${HERE}/stubs.c" -o "${o}/stubs.o"
  clang "${CFLAGS[@]}" -DDYNAREC -DSTEP=3 -Wall "${HERE}/usd_test.c" "${o}"/{x64run_private,helper3,immenc,stubs}.o -o "${o}/usd_test"
  "${o}/usd_test" || rc=1
done
exit ${rc}
