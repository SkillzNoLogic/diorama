#!/usr/bin/env bash
# Build PE test binaries with vendor/llvm-mingw and verify their PE headers.
# Output goes to build/ next to this script.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${HERE}/../.." && pwd)"
TC="${ROOT}/vendor/llvm-mingw/bin"
OUT="${HERE}/build"
[[ -x "${TC}/clang" ]] || { echo "run scripts/bootstrap-toolchain.sh first" >&2; exit 1; }
mkdir -p "${OUT}"

for arch in x86_64 aarch64 arm64ec; do
  "${TC}/${arch}-w64-mingw32-clang" -O2 -Wall -o "${OUT}/hello-${arch}.exe" "${HERE}/hello.c"
done
"${TC}/x86_64-w64-mingw32-clang" -O2 -Wall -mwindows -o "${OUT}/hello-gui-x86_64.exe" "${HERE}/hello-gui.c"

# Print machine, subsystem and CHPE (hybrid metadata) presence for each exe.
python3 -I - "${OUT}"/*.exe <<'PY'
import struct, sys
MACH = {0x8664: "AMD64", 0xAA64: "ARM64", 0xA641: "ARM64EC", 0xA64E: "ARM64X", 0x14c: "I386"}
SUBSYS = {2: "GUI", 3: "CONSOLE"}
for p in sys.argv[1:]:
    d = open(p, "rb").read()
    pe = struct.unpack_from("<I", d, 0x3c)[0]
    assert d[pe:pe+4] == b"PE\0\0", p
    mach, nsec, _, _, _, optsz, _ = struct.unpack_from("<HHIIIHH", d, pe + 4)
    opt = pe + 24
    magic = struct.unpack_from("<H", d, opt)[0]
    sub = struct.unpack_from("<H", d, opt + 68)[0]
    ddir = opt + (112 if magic == 0x20b else 96)
    # Load config dir = index 10
    lc_rva, lc_size = struct.unpack_from("<II", d, ddir + 10 * 8)
    chpe = 0
    if lc_rva:
        secs = pe + 24 + optsz
        for i in range(nsec):
            _, vsz, va, rsz, raw = struct.unpack_from("<8sIIII", d, secs + 40 * i)
            if va <= lc_rva < va + max(vsz, rsz):
                off = lc_rva - va + raw
                lsz = struct.unpack_from("<I", d, off)[0]
                if lsz >= 0xC8 + 8:  # CHPEMetadataPointer at 0xC8 in 64-bit load config
                    chpe = struct.unpack_from("<Q", d, off + 0xC8)[0]
                break
    name = p.rsplit("/", 1)[-1]
    print(f"{name:26s} machine=0x{mach:04X} ({MACH.get(mach, '?')}) subsystem={SUBSYS.get(sub, sub)} "
          f"CHPEMetadata={'0x%x' % chpe if chpe else 'none'}")
PY
file "${OUT}"/*.exe
