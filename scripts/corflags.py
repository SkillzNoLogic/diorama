#!/usr/bin/env python3
"""Show or change the CLR header flags of .NET assemblies (what Microsoft's CorFlags.exe does).

    scripts/corflags.py FILE...                      one line per file: machine, PE32/PE32+, kind, flags
    scripts/corflags.py --clear-32bit FILE...        clear 32BITREQUIRED and 32BITPREFERRED in place

Only the 4-byte Flags field of the CLI header (ECMA-335 II.25.3.3) changes. Refused for a file
that is not IL-only (mixed-mode code really is 32-bit), that is strong-name signed (the flag is
covered by the signature: .NET Framework would reject the file, Mono does not check; pass
--allow-signed to accept that), or that is PE32+ already. The PE checksum is left as it is
(Windows checks it only for drivers). Used by scripts/prepare-celeste64.sh (docs/m4/celeste64.md).
"""
import struct
import sys

ILONLY, REQ32, SIGNED, PREF32 = 0x1, 0x2, 0x8, 0x20000
MACHINES = {0x14C: "i386", 0x8664: "x86-64", 0xAA64: "arm64", 0xA641: "arm64ec", 0x1C4: "armnt"}


def parse(data):
    if data[:2] != b"MZ":
        raise ValueError("no MZ header")
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe:pe + 4] != b"PE\0\0":
        raise ValueError("no PE header")
    machine, nsec = struct.unpack_from("<HH", data, pe + 4)
    opt_size, chars = struct.unpack_from("<HH", data, pe + 20)
    opt = pe + 24
    magic = struct.unpack_from("<H", data, opt)[0]
    plus = magic == 0x20B
    ndirs = struct.unpack_from("<I", data, opt + (108 if plus else 92))[0]
    dirs = opt + (112 if plus else 96)
    info = {"machine": MACHINES.get(machine, hex(machine)), "pe32plus": plus,
            "dll": bool(chars & 0x2000), "subsystem": struct.unpack_from("<H", data, opt + 68)[0],
            "clr": None}
    if ndirs <= 14:
        return info
    rva, size = struct.unpack_from("<II", data, dirs + 14 * 8)
    if not rva:
        return info
    secs = opt + opt_size
    for i in range(nsec):
        va_size, va, raw_size, raw = struct.unpack_from("<IIII", data, secs + 40 * i + 8)
        if va <= rva < va + max(va_size, raw_size):
            off = raw + rva - va
            cb, major, minor = struct.unpack_from("<IHH", data, off)
            flags = struct.unpack_from("<I", data, off + 16)[0]
            sn_rva, sn_size = struct.unpack_from("<II", data, off + 32)
            info["clr"] = {"flags_offset": off + 16, "flags": flags, "runtime": f"{major}.{minor}",
                           "strongname_size": sn_size if sn_rva else 0}
            return info
    raise ValueError("CLI header outside every section")


def describe(info):
    kind = "native"
    flags = ""
    if info["clr"]:
        f = info["clr"]["flags"]
        names = [n for b, n in ((ILONLY, "ILONLY"), (REQ32, "32BITREQUIRED"), (SIGNED, "STRONGNAMESIGNED"),
                                (PREF32, "32BITPREFERRED")) if f & b]
        flags = f" flags 0x{f:x} ({' | '.join(names) or 'none'})"
        if info["clr"]["strongname_size"]:
            flags += f", strong-name blob {info['clr']['strongname_size']} bytes"
        if not f & ILONLY:
            kind = ".NET mixed-mode"
        elif info["pe32plus"]:
            kind = ".NET 64-bit"
        elif f & REQ32:
            kind = ".NET x86 only" if not f & PREF32 else ".NET AnyCPU, prefers 32-bit"
        else:
            kind = ".NET AnyCPU"
    return f"{info['machine']} {'PE32+' if info['pe32plus'] else 'PE32'} {'DLL' if info['dll'] else 'EXE'} {kind}{flags}"


def main(argv):
    clear = "--clear-32bit" in argv
    allow_signed = "--allow-signed" in argv
    files = [a for a in argv if not a.startswith("--")]
    if not files:
        print(__doc__.strip(), file=sys.stderr)
        return 2
    status = 0
    for path in files:
        with open(path, "rb") as fh:
            data = bytearray(fh.read())
        try:
            info = parse(data)
        except (ValueError, struct.error) as e:
            print(f"{path}: not a PE file ({e})")
            status = 1
            continue
        if not clear:
            print(f"{path}: {describe(info)}")
            continue
        clr = info["clr"]
        if not clr:
            print(f"{path}: not .NET, unchanged", file=sys.stderr)
            status = 1
            continue
        f = clr["flags"]
        if not f & ILONLY or info["pe32plus"] or ((f & SIGNED or clr["strongname_size"]) and not allow_signed):
            print(f"{path}: refused ({describe(info)})", file=sys.stderr)
            status = 1
            continue
        new = f & ~(REQ32 | PREF32)
        if new == f:
            print(f"{path}: already AnyCPU, unchanged")
            continue
        struct.pack_into("<I", data, clr["flags_offset"], new)
        with open(path, "r+b") as fh:
            fh.seek(clr["flags_offset"])
            fh.write(data[clr["flags_offset"]:clr["flags_offset"] + 4])
        print(f"{path}: flags 0x{f:x} -> 0x{new:x}")
    return status


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
