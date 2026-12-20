#!/usr/bin/env python3
"""Turn Wine builtin PE copies in a prefix into "Wine placeholder DLL" stubs.

Usage: mkplaceholder.py <dir> [<dir>...]      (rewrites files in place, prints a manifest)

wineboot copies every builtin PE file (marked "Wine builtin DLL" at offset 0x40) into
system32. At load time ntdll sees that marker and loads the builtin from Wine's own dll
directory anyway (LO_BUILTIN_NATIVE), so the copy is only a fallback. A placeholder
("Wine placeholder DLL") makes ntdll load the builtin with no fallback (LO_BUILTIN,
dlls/ntdll/unix/loader.c load_builtin()).

The stub keeps what code outside the loader looks at:
  * Machine, Characteristics, Subsystem, image/OS versions, ImageBase, SizeOfImage;
  * the .rsrc section at its original RVA (version info, icons, manifests), so
    GetFileVersionInfo() and LoadLibraryEx(AS_DATAFILE) still work;
  * the export directory name, when it differs from the file name (winsxs
    comctl32.dll exports as comctl32_v6.dll; the server passes that name to the
    builtin lookup), in a tiny .edata section.
It has no code (SizeOfCode = 0, no entry point, no executable section), so the server
reports ImageContainsCode = FALSE and ntdll's is_valid_binary() accepts it from any
process machine (ARM64 or ARM64EC/x64).

Files that are not Wine builtins (no marker) are left alone.
"""
import hashlib
import os
import struct
import sys

BUILTIN = b"Wine builtin DLL\0"
PLACEHOLDER = b"Wine placeholder DLL\0"
FILE_ALIGN = 0x200
IMAGE_SCN_CNT_INITIALIZED_DATA = 0x40
IMAGE_SCN_MEM_READ = 0x40000000


def align(v, a):
    return (v + a - 1) & ~(a - 1)


def rva_to_off(secs, rva):
    for name, vsz, va, rawsz, rawptr, ch in secs:
        if va <= rva < va + max(vsz, rawsz):
            return rawptr + rva - va
    return None


def export_name(data, secs, exp_rva):
    off = rva_to_off(secs, exp_rva)
    if off is None:
        return None
    name_rva = struct.unpack_from("<I", data, off + 12)[0]
    noff = rva_to_off(secs, name_rva)
    if noff is None:
        return None
    end = data.index(b"\0", noff)
    return data[noff:end].decode("ascii", "replace")


def convert(path):
    with open(path, "rb") as f:
        data = f.read()
    if len(data) < 0x100 or data[:2] != b"MZ" or data[0x40:0x40 + len(BUILTIN)] != BUILTIN:
        return None
    lfanew = struct.unpack_from("<I", data, 0x3c)[0]
    if data[lfanew:lfanew + 4] != b"PE\0\0":
        return None
    machine, nsec, _ts, _sym, _nsym, optsz, charact = struct.unpack_from("<HHIIIHH", data, lfanew + 4)
    opt = lfanew + 24
    if struct.unpack_from("<H", data, opt)[0] != 0x20b:
        return None  # only PE32+ (all our builtins are 64-bit)
    secs = []
    shoff = opt + optsz
    for i in range(nsec):
        s = shoff + 40 * i
        name = data[s:s + 8].rstrip(b"\0").decode("ascii", "replace")
        vsz, va, rawsz, rawptr = struct.unpack_from("<IIII", data, s + 8)
        ch = struct.unpack_from("<I", data, s + 36)[0]
        secs.append((name, vsz, va, rawsz, rawptr, ch))
    ndirs = struct.unpack_from("<I", data, opt + 108)[0]
    dirs = [struct.unpack_from("<II", data, opt + 112 + 8 * i) for i in range(ndirs)]
    exp_rva = dirs[0][0] if ndirs > 0 else 0
    keep_name = None
    if exp_rva:
        en = export_name(data, secs, exp_rva)
        if en and en.lower() != os.path.basename(path).lower():
            keep_name = en  # the server reads it to pick the builtin (e.g. comctl32_v6.dll)
    res_rva, res_size = dirs[2] if ndirs > 2 else (0, 0)
    rsrc = None
    if res_rva:
        for sec in secs:
            if sec[2] <= res_rva < sec[2] + max(sec[1], sec[3]):
                rsrc = sec
                break

    # --- build the stub ---
    new_lfanew = align(0x40 + len(PLACEHOLDER), 16)
    nsec_new = (1 if rsrc else 0) + (1 if keep_name else 0)
    hdr_size = new_lfanew + 24 + 240 + 40 * nsec_new
    size_of_headers = align(hdr_size, FILE_ALIGN)
    out = bytearray(size_of_headers)
    # DOS header, same fields as setupapi build_fake_dll()
    struct.pack_into("<HHHHH", out, 0, 0x5a4d, 0x40, 1, 0, new_lfanew // 16)
    struct.pack_into("<HH", out, 10, 0, 0xffff)
    struct.pack_into("<H", out, 16, 0xb8)
    struct.pack_into("<H", out, 24, new_lfanew)
    struct.pack_into("<I", out, 0x3c, new_lfanew)
    out[0x40:0x40 + len(PLACEHOLDER)] = PLACEHOLDER
    out[new_lfanew:new_lfanew + 4] = b"PE\0\0"
    struct.pack_into("<HHIIIHH", out, new_lfanew + 4, machine, nsec_new, 0, 0, 0, 240, charact)
    o = new_lfanew + 24
    src = data[opt:opt + 240]
    out[o:o + 240] = src.ljust(240, b"\0")
    # zero code/entry, sizes; keep ImageBase, alignment, versions, subsystem, SizeOfImage
    struct.pack_into("<III", out, o + 4, 0, 0, 0)            # SizeOfCode, SizeOfInitializedData, SizeOfUninitializedData
    struct.pack_into("<II", out, o + 16, 0, 0)               # AddressOfEntryPoint, BaseOfCode
    struct.pack_into("<I", out, o + 36, FILE_ALIGN)          # FileAlignment
    struct.pack_into("<I", out, o + 60, size_of_headers)     # SizeOfHeaders
    struct.pack_into("<I", out, o + 64, 0)                   # CheckSum
    struct.pack_into("<I", out, o + 108, 16)                 # NumberOfRvaAndSizes
    out[o + 112:o + 240] = bytes(128)                        # all data directories cleared...
    if rsrc:
        name, vsz, va, rawsz, rawptr, ch = rsrc
        blob = data[rawptr:rawptr + min(rawsz, max(vsz, 0) or rawsz)]
        struct.pack_into("<II", out, o + 112 + 8 * 2, res_rva, res_size)  # ...except RESOURCE
        struct.pack_into("<I", out, o + 8, align(len(blob), FILE_ALIGN))  # SizeOfInitializedData
        s = o + 240
        out[s:s + 8] = b".rsrc\0\0\0"
        struct.pack_into("<IIII", out, s + 8, vsz, va, align(len(blob), FILE_ALIGN), size_of_headers)
        struct.pack_into("<I", out, s + 36, IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ)
        out += blob
        out += bytes(align(len(out), FILE_ALIGN) - len(out))
    if keep_name:
        # minimal export directory holding only the name, in a new section after the image
        sect_align = struct.unpack_from("<I", out, o + 32)[0]
        size_of_image = struct.unpack_from("<I", out, o + 56)[0]
        va = align(size_of_image, sect_align)
        name_b = keep_name.encode("ascii") + b"\0"
        edata = bytearray(40) + name_b
        struct.pack_into("<I", edata, 12, va + 40)     # Name
        struct.pack_into("<I", edata, 16, 1)           # Base
        s = o + 240 + (40 if rsrc else 0)
        out[s:s + 8] = b".edata\0\0"
        struct.pack_into("<IIII", out, s + 8, len(edata), va, align(len(edata), FILE_ALIGN), len(out))
        struct.pack_into("<I", out, s + 36, IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ)
        struct.pack_into("<II", out, o + 112, va, len(edata))         # EXPORT directory
        struct.pack_into("<I", out, o + 56, align(va + len(edata), sect_align))  # SizeOfImage
        out += edata
        out += bytes(align(len(out), FILE_ALIGN) - len(out))
    with open(path, "wb") as f:
        f.write(out)
    return ("stub", hashlib.sha256(data).hexdigest()[:16], len(data), len(out))


def main():
    total_before = total_after = 0
    for top in sys.argv[1:]:
        for root, _dirs, files in os.walk(top):
            for fn in sorted(files):
                p = os.path.join(root, fn)
                if os.path.islink(p):
                    continue
                r = convert(p)
                rel = os.path.relpath(p, top)
                if r is None:
                    continue
                _, sha, before, after = r
                total_before += before
                total_after += after
                print(f"stub\t{rel}\t{before}\t{after}\tsha256:{sha}")
    print(f"# total\t{total_before}\t{total_after}", file=sys.stderr)


if __name__ == "__main__":
    main()
