#!/usr/bin/env bash
# Host tests of vendor/wine/dlls/ntdll/unix/winios.c and winios_store.c (macOS arm64, 16 KB pages).
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
W="${ROOT}/vendor/wine"
CFG="${ROOT}/build/wine-inproc-host/include"   # any host-configured config.h
OUT="${ROOT}/build/ntdll-winios-test"
[[ -f "${CFG}/config.h" ]] || { echo "error: need a host configure in build/wine-inproc-host (tests/inproc-server/build.sh host)" >&2; exit 1; }
mkdir -p "${OUT}"
cc -O1 -g -Wall -Wno-unused-function -DWINE_UNIX_LIB -D__WINESRC__ \
   -I"${CFG}" -I"${W}/include" -I"${W}/dlls/ntdll" -I"${W}/dlls/ntdll/unix" \
   -c "${W}/dlls/ntdll/unix/winios.c" -o "${OUT}/winios.o"
cc -O1 -g -Wall -Wno-unused-function -DWINE_UNIX_LIB -D__WINESRC__ \
   -I"${CFG}" -I"${W}/include" -I"${W}/dlls/ntdll" -I"${W}/dlls/ntdll/unix" \
   -c "${W}/dlls/ntdll/unix/winios_store.c" -o "${OUT}/winios_store.o"
cc -O1 -g -Wall -I"${W}/include" "${ROOT}/tests/ntdll-winios/test.c" "${OUT}/winios.o" -o "${OUT}/test"
cc -O1 -g -Wall "${ROOT}/tests/ntdll-winios/store_test.c" "${OUT}/winios_store.o" -o "${OUT}/store_test"
"${OUT}/test"
"${OUT}/store_test"
