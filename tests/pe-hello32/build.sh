#!/usr/bin/env bash
# Build the 32-bit x86 test program with vendor/llvm-mingw (i686). Output: build/hello32.exe
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${HERE}/../.." && pwd)"
TC="${ROOT}/vendor/llvm-mingw/bin"
mkdir -p "${HERE}/build"
"${TC}/i686-w64-mingw32-clang" -O2 -Wall -o "${HERE}/build/hello32.exe" "${HERE}/hello32.c"
python3 -I - "${HERE}/build/hello32.exe" <<'PY'
import struct, sys
d = open(sys.argv[1], "rb").read(); pe = struct.unpack_from("<I", d, 0x3c)[0]
mach = struct.unpack_from("<H", d, pe + 4)[0]; magic = struct.unpack_from("<H", d, pe + 24)[0]
base = struct.unpack_from("<I", d, pe + 24 + 28)[0]
print(f"{sys.argv[1]}: machine 0x{mach:x} ({'I386' if mach == 0x14c else '?'}), PE32{'+' if magic == 0x20b else ''}, image base 0x{base:x}")
assert mach == 0x14c and magic == 0x10b
PY
