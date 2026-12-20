#!/usr/bin/env bash
# Host test (macOS arm64) of Box64's dual-mapped (W^X) dynarec memory: Box64's real
# allocator (src/custommem.c, BOX64_JIT_DUALMAP) and real CreateJmpNext over chunks
# mapped twice with mach_vm_remap: an r-x view (never writable) and an rw- alias
# (never executable), as __wine_winios_jit_alloc provides on iOS. A store through the
# wrong view crashes the test, exactly as it would on the device.
# Usage: tests/box64-jitmem/run.sh   (source: vendor/box64 working tree)
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${HERE}/../.." && pwd)"
B="${BOX64_SRC:-${ROOT}/vendor/box64}"
OUT="${ROOT}/build/box64-jitmem-test"
mkdir -p "${OUT}"
CFLAGS=(-O1 -g -DARM64 -DDYNAREC -DBOX64EC -DBOX64_JIT_DUALMAP -D__NR_brk=17 -w
  -include "${ROOT}/scripts/cmake/box64-ios-core/compat/darwin_compat.h"
  -I"${ROOT}/scripts/cmake/box64-ios-core/compat" -I"${B}/src/include" -I"${B}/src" -I"${B}/src/dynarec" -I"${B}/wine/box64ec")
objs=()
for f in src/custommem.c src/tools/rbtree.c src/dynarec/arm64/dynarec_arm64_jmpnext.c; do
  o="${OUT}/$(basename "${f%.c}").o"
  clang -c "${CFLAGS[@]}" "${B}/${f}" -o "${o}"
  objs+=("${o}")
done
clang "${CFLAGS[@]}" -Wall "${HERE}/jitmem_test.c" "${objs[@]}" -o "${OUT}/jitmem_test"
"${OUT}/jitmem_test" "$@"
