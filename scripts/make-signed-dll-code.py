#!/usr/bin/env python3
"""Pack the executable sections of Wine's PE modules into signed Mach-O code dylibs.

WiniOS can't make its own pages executable on iOS, but pages of a signed Mach-O in the
app bundle can be vm_remap()ed to any address and run with no debugger
(docs/spikes/M2-signed-code-results.md). This tool takes PE files (Wine's ARM64 /
ARM64X / ARM64EC builtins, box64ec.dll, test programs) and writes

    <out>/winedllcode-<n>.so    Mach-O dylibs; __TEXT,__widllcode holds the 16 KB pages
    <out>/winedllcode.idx       index: PE file hash -> dylib, page ranges (binary)
    <out>/winedllcode.txt       the same for humans, plus everything that was skipped

The app (App/Runtime/wi_signed.c) answers ntdll's signed_image_find / signed_image_map
host hooks from the index. Design, formats and analysis: docs/m3/signed-dlls.md.

A host page (16 KB) of an image is packed only if
  - every byte of it belongs to executable, non-writable sections (or their padding),
    never to the headers or a data section, and
  - its contents are known at build time: no base relocation or ARM64X fixup touches it,
    or they are applied here for one fixed base (--fixed-base=arena) and per view.
Everything else stays with the debugger-primed path in ntdll.

Usage:
  make-signed-dll-code.py --out DIR [options] PE_FILE_OR_DIR...
    --platform ios|macos     what to link the dylibs for (default ios)
    --min-os VERSION         deployment target (default 27.0 for ios, 14.0 for macos)
    --max-dylib-mb N         split the code into dylibs of at most N MB (default 64)
    --fixed-base arena|skip  images with base relocations in code pages: give them a
                             fixed base in the arena and pre-apply (default), or skip
    --arena-base ADDR        first fixed base (default 0x7800000000)
    --only LIST              comma-separated file names to pack (default: all found)
    --no-link                write the .bin/.S/.idx but don't run clang
    --no-dedup               don't share identical page runs between images
    --report FILE            JSON report (sizes, skipped pages, reasons)
    -q                       only print the summary
"""
import argparse
import hashlib
import json
import os
import struct
import subprocess
import sys

HOST_PAGE = 0x4000          # iOS / macOS arm64 MMU page
PAGE = 0x1000               # Windows page
FILL_SIZE = 0x10000         # size of a fill block (pages of one byte value; block 0 = zeros)
MAX_RANGES = 8              # WINIOS_SIGNED_MAX_RANGES in wine/winios_host.h
INDEX_MAGIC = b"WIDLLCOD"
INDEX_VERSION = 1

# index entry flags (wi_signed.c) / hook view flags
F_VIEW_NATIVE = 0x1         # valid when the image is mapped without ARM64X fixups
F_VIEW_EC = 0x2             # valid when ARM64X fixups are applied (x86-64 / ARM64EC process)
F_ALL_CODE = 0x4            # every executable host page of the image is covered
# range flags
R_NO_NATIVE = 0x1           # only x86-64 code (export thunks): needs no host execute permission

IMAGE_FILE_MACHINE_AMD64 = 0x8664
IMAGE_FILE_MACHINE_ARM64 = 0xAA64
SCN_EXECUTE, SCN_WRITE, SCN_SHARED = 0x20000000, 0x80000000, 0x10000000

# loaded first, so they end up in dylib 0
CORE_ORDER = """ntdll.dll kernel32.dll kernelbase.dll ucrtbase.dll msvcrt.dll xtajit64.dll box64ec.dll
win32u.dll user32.dll gdi32.dll advapi32.dll sechost.dll rpcrt4.dll combase.dll ole32.dll oleaut32.dll
shell32.dll shlwapi.dll shcore.dll comctl32.dll imm32.dll uxtheme.dll version.dll winmm.dll ws2_32.dll
bcrypt.dll crypt32.dll setupapi.dll comdlg32.dll gdiplus.dll dwrite.dll msvcp140.dll vcruntime140.dll
wineuikit.drv explorer.exe rpcss.exe services.exe conhost.exe start.exe""".split()


def round_up(value, mask):
    return (value + mask) & ~mask


class NotPE(Exception):
    pass


class Image:
    """A PE file and the image Wine's loader makes of it (dlls/ntdll/unix/virtual.c
    map_image_into_view_impl, server/mapping.c get_image_params)."""

    def __init__(self, path):
        self.path = path
        self.name = os.path.basename(path).lower()
        with open(path, "rb") as f:
            self.data = d = f.read()
        if len(d) < 0x40 or d[:2] != b"MZ":
            raise NotPE("no MZ header")
        nt = struct.unpack_from("<I", d, 0x3C)[0]
        if nt + 24 > len(d) or d[nt:nt + 4] != b"PE\0\0":
            raise NotPE("no PE header")
        self.nt = nt
        (self.machine, nsec, _, _, _, opt_size, self.characteristics) = struct.unpack_from("<HHIIIHH", d, nt + 4)
        self.opt = opt = nt + 24
        if struct.unpack_from("<H", d, opt)[0] != 0x20B:
            raise NotPE("not PE32+")
        self.image_base = struct.unpack_from("<Q", d, opt + 24)[0]
        self.section_align, self.file_align = struct.unpack_from("<II", d, opt + 32)
        size_of_image, size_of_headers = struct.unpack_from("<II", d, opt + 56)
        self.sec_table = opt + opt_size
        self.sections = []
        for i in range(nsec):
            name, vs, va, rs, rp, _, _, _, _, ch = struct.unpack_from("<8sIIIIIIHHI", d, self.sec_table + 40 * i)
            self.sections.append(dict(name=name.rstrip(b"\0").decode("latin1"), vsize=vs, va=va, rsize=rs, rptr=rp, ch=ch))
        self.sha256 = hashlib.sha256(d).digest()
        self.align_mask = max(self.section_align - 1, PAGE - 1)
        self.flat = bool(self.section_align & (PAGE - 1))       # IMAGE_FLAGS_ImageMappedFlat
        self.map_size = round_up(size_of_image, self.align_mask)
        self.header_size = min(max(size_of_headers, self.sec_table + 40 * nsec), len(d))
        self.header_map_size = min([self.map_size] + [s["va"] for s in self.sections])
        for s in self.sections:
            s["map_size"] = round_up(s["vsize"] if s["vsize"] else s["rsize"], self.align_mask)
            s["file_start"] = s["rptr"] & ~0x1FF
            s["file_size"] = min(round_up(s["rsize"] + (s["rptr"] & 0x1FF), 0x1FF), s["map_size"])
            if s["va"] > self.map_size or s["va"] + s["map_size"] > self.map_size:
                raise NotPE("section %s outside the image" % s["name"])

    # ---- header fields of a (possibly patched) image buffer ----
    @staticmethod
    def _dirs(buf, opt):
        count = min(struct.unpack_from("<I", buf, opt + 108)[0], 16)
        return [struct.unpack_from("<II", buf, opt + 112 + 8 * i) for i in range(count)]

    def _dir(self, buf, index):
        dirs = self._dirs(buf, self.opt)
        if index >= len(dirs):
            return None
        va, size = dirs[index]
        if not va or not size or va >= self.map_size or size > self.map_size - va:
            return None
        return va, size

    def build(self):
        """The image as mapped at its preferred base, before fixups and relocations."""
        d = self.data
        img = bytearray(self.map_size)
        # header: the file is mapped over [0, header_map_size) (whole host pages), then the rest
        # of the header is read; everything up to the section alignment after it is cleared
        mapped = min(self.header_map_size & ~(HOST_PAGE - 1), len(d))
        n = max(mapped, self.header_size)
        img[:n] = d[:n]
        header_end = round_up(self.header_size, self.align_mask)
        img[self.header_size:header_end] = bytes(header_end - self.header_size)
        for s in self.sections:
            if (s["ch"] & SCN_SHARED) and (s["ch"] & SCN_WRITE):
                continue    # mapped from a separate shared file
            if not s["rptr"] or not s["file_size"]:
                continue
            chunk = d[s["file_start"]:s["file_start"] + s["file_size"]]
            img[s["va"]:s["va"] + len(chunk)] = chunk
            if len(chunk) < s["file_size"]:      # truncated file: Wine fails the load; keep zeros
                raise NotPE("section %s is truncated" % s["name"])
            if s["file_size"] & self.align_mask:
                end = min(round_up(s["file_size"], self.align_mask), s["map_size"])
                img[s["va"] + s["file_size"]:s["va"] + end] = bytes(end - s["file_size"])
        return img

    def chpe(self, buf):
        """(metadata rva, code map [(start, length, type)]) or None. Types: 0 arm64, 1 arm64ec, 2 x64."""
        cfg = self._dir(buf, 10)
        if not cfg:
            return None
        va, size = cfg
        size = min(size, struct.unpack_from("<I", buf, va)[0])
        if size <= 0xC8:
            return None
        ptr = struct.unpack_from("<Q", buf, va + 0xC8)[0]
        if not ptr:
            return None
        meta = ptr - self.image_base
        if meta < 0 or meta + 12 > self.map_size:
            return None
        _, code_map, count = struct.unpack_from("<III", buf, meta)
        ranges = []
        if code_map and code_map + 8 * count <= self.map_size:
            for i in range(count):
                start, length = struct.unpack_from("<II", buf, code_map + 8 * i)
                ranges.append((start & ~3, length, start & 3))
        return meta, ranges

    def arm64x_fixups(self, buf):
        """ARM64X dynamic relocations as [(rva, kind, size, value)] (update_arm64x_mapping)."""
        cfg = self._dir(buf, 10)
        if not cfg:
            return []
        va, size = cfg
        size = min(size, struct.unpack_from("<I", buf, va)[0])
        if size <= 0xE4:
            return []
        offset, sec = struct.unpack_from("<IH", buf, va + 0xE0)
        if not sec or sec > len(self.sections) or offset >= self.sections[sec - 1]["vsize"]:
            return []
        table = self.sections[sec - 1]["va"] + offset
        version, total = struct.unpack_from("<II", buf, table)
        ptr, end, out = table + 8, table + 8 + total, []
        while ptr < end:
            if version == 1:
                symbol, block_size = struct.unpack_from("<QI", buf, ptr)
                body, nxt = ptr + 12, ptr + 12 + block_size
            elif version == 2:
                header_size, block_size, symbol = struct.unpack_from("<IIQ", buf, ptr)
                body, nxt = ptr + header_size, ptr + header_size + block_size
            else:
                raise NotPE("dynamic relocation table version %u" % version)
            if symbol == 6:     # IMAGE_DYNAMIC_RELOCATION_ARM64X
                rel, rel_end = body, body + block_size
                while rel < rel_end - 8:
                    page, size_of_block = struct.unpack_from("<II", buf, rel)
                    if not size_of_block:
                        break
                    p, block_end = rel + 8, rel + size_of_block
                    while p < block_end:
                        word = struct.unpack_from("<H", buf, p)[0]
                        if not word:
                            break
                        p += 2
                        off, kind, arg = word & 0xFFF, (word >> 12) & 3, word >> 14
                        if kind == 0:
                            out.append((page + off, "zero", 1 << arg, None))
                        elif kind == 1:
                            out.append((page + off, "value", 1 << arg, bytes(buf[p:p + (1 << arg)])))
                            p += 1 << arg
                        elif kind == 2:
                            val = struct.unpack_from("<H", buf, p)[0] * (8 if arg & 2 else 4)
                            p += 2
                            out.append((page + off, "delta", 4, -val if arg & 1 else val))
                    rel = block_end
                break
            ptr = nxt
        return out

    @staticmethod
    def apply_fixups(buf, fixups):
        for rva, kind, size, value in fixups:
            if kind == "zero":
                buf[rva:rva + size] = bytes(size)
            elif kind == "value":
                buf[rva:rva + size] = value
            else:
                cur = struct.unpack_from("<i", buf, rva)[0]
                struct.pack_into("<I", buf, rva, (cur + value) & 0xFFFFFFFF)

    def base_relocs(self, buf):
        """[(rva, type)] of the base relocation directory of buf (process_relocation_block)."""
        if self.characteristics & 1:    # IMAGE_FILE_RELOCS_STRIPPED
            return []
        reloc = self._dir(buf, 5)
        if not reloc:
            return []
        ptr, end, out = reloc[0], reloc[0] + reloc[1], []
        while ptr < end - 8:
            page, size_of_block = struct.unpack_from("<II", buf, ptr)
            if not size_of_block or page >= self.map_size:
                break
            for i in range((size_of_block - 8) // 2):
                word = struct.unpack_from("<H", buf, ptr + 8 + 2 * i)[0]
                if word >> 12:
                    out.append((page + (word & 0xFFF), word >> 12))
            ptr += size_of_block
        return out

    RELOC_WIDTH = {1: 2, 2: 2, 3: 4, 10: 8}

    @classmethod
    def apply_relocs(cls, buf, relocs, delta):
        for rva, kind in relocs:
            if kind == 10:
                struct.pack_into("<Q", buf, rva, (struct.unpack_from("<Q", buf, rva)[0] + delta) & (2**64 - 1))
            elif kind == 3:
                struct.pack_into("<I", buf, rva, (struct.unpack_from("<I", buf, rva)[0] + delta) & 0xFFFFFFFF)
            elif kind == 2:
                struct.pack_into("<H", buf, rva, (struct.unpack_from("<H", buf, rva)[0] + delta) & 0xFFFF)
            elif kind == 1:
                struct.pack_into("<H", buf, rva, (struct.unpack_from("<H", buf, rva)[0] + (delta >> 16)) & 0xFFFF)
            else:
                raise NotPE("unsupported base relocation type %u" % kind)

    def exec_pages(self):
        """(wanted, clean): host page numbers ntdll wants executable (winios_prime_image), and
        those of them that hold nothing but executable, non-writable section contents."""
        view_end = round_up(self.map_size, HOST_PAGE - 1)
        wanted, dirty = set(), set()

        def pages(start, end):
            return range(start // HOST_PAGE, min(round_up(end, HOST_PAGE - 1), view_end) // HOST_PAGE)

        for s in self.sections:
            if not s["map_size"] or s["va"] >= self.map_size:
                continue
            span = pages(s["va"], s["va"] + s["map_size"])
            shared = (s["ch"] & SCN_SHARED) and (s["ch"] & SCN_WRITE)
            if (s["ch"] & SCN_EXECUTE) and not shared:
                wanted.update(span)
                if s["ch"] & SCN_WRITE:
                    dirty.update(span)
            else:
                dirty.update(span)
        dirty.update(pages(0, max(round_up(self.header_size, self.align_mask), self.header_map_size, 1)))
        return wanted, wanted - dirty


def touched_pages(items, widths):
    out = set()
    for rva, width in ((i[0], widths(i)) for i in items):
        out.update(range(rva // HOST_PAGE, (rva + width - 1) // HOST_PAGE + 1))
    return out


def analyze(img, fixed_base):
    """Decide what to pack. Returns (variants, info); a variant is
    dict(flags, base, pages={page number: bytes})."""
    info = dict(name=img.name, path=img.path, file_size=len(img.data), sha256=img.sha256.hex(),
                machine=img.machine, image_base=img.image_base, section_align=img.section_align,
                skipped=None, notes=[])
    if img.machine not in (IMAGE_FILE_MACHINE_ARM64, IMAGE_FILE_MACHINE_AMD64):
        info["skipped"] = "machine %#x" % img.machine
        return [], info
    if img.flat:
        info["skipped"] = "section alignment %#x: mapped flat" % img.section_align
        return [], info
    native = img.build()
    chpe = img.chpe(native)
    if img.machine == IMAGE_FILE_MACHINE_AMD64 and not chpe:
        info["skipped"] = "x86-64 image without ARM64EC code: emulated, needs no executable pages"
        return [], info
    wanted, clean = img.exec_pages()
    info["exec_pages"], info["mixed_pages"] = len(wanted), len(wanted - clean)
    info["exec_section_aligned"] = sum(s["map_size"] for s in img.sections if s["ch"] & SCN_EXECUTE)
    if not wanted:
        info["skipped"] = "no executable section"
        return [], info
    if wanted - clean:
        info["notes"].append("%u of %u executable host pages share the page with headers, data or "
                             "writable code: left to priming" % (len(wanted - clean), len(wanted)))

    # the two views: native (no fixups) and EC (ARM64X fixups applied), each with its relocations
    fixups = img.arm64x_fixups(native) if img.machine == IMAGE_FILE_MACHINE_ARM64 else []
    views = [(F_VIEW_NATIVE, native)]
    if img.machine == IMAGE_FILE_MACHINE_AMD64:
        views = [(F_VIEW_NATIVE | F_VIEW_EC, native)]   # ARM64EC-only image: no fixups in any process
    elif fixups:
        ec = bytearray(native)
        img.apply_fixups(ec, fixups)
        views.append((F_VIEW_EC, ec))
    elif chpe:
        views = [(F_VIEW_NATIVE | F_VIEW_EC, native)]
    info["arm64x_fixups"] = len(fixups)
    info["arm64x_fixups_in_code"] = len(touched_pages(fixups, lambda f: f[2]) & wanted)

    variants = []
    for flags, buf in views:
        relocs = img.base_relocs(buf)
        reloc_pages = touched_pages(relocs, lambda r: Image.RELOC_WIDTH.get(r[1], 8))
        hit = reloc_pages & clean
        info.setdefault("relocs", len(relocs))
        info.setdefault("relocs_in_code", sum(1 for r in relocs if r[0] // HOST_PAGE in wanted))
        base, pages = 0, clean
        if hit:
            if fixed_base is None:
                pages = clean - hit
                info["notes"].append("%u code pages hold base relocations: left to priming" % len(hit))
            else:
                base = fixed_base
                buf = bytearray(buf)
                try:
                    img.apply_relocs(buf, relocs, base - img.image_base)
                except NotPE as e:
                    info["notes"].append("%s: relocated pages left to priming" % e)
                    base, pages = 0, clean - hit
        variants.append(dict(flags=flags, base=base,
                             pages={p: bytes(buf[p * HOST_PAGE:(p + 1) * HOST_PAGE]) for p in pages}))

    # one variant for both views when they don't differ
    if len(variants) == 2 and variants[0]["base"] == variants[1]["base"] and variants[0]["pages"] == variants[1]["pages"]:
        variants = [dict(variants[0], flags=F_VIEW_NATIVE | F_VIEW_EC)]
    elif len(variants) == 2:
        info["notes"].append("code pages differ between the native and the EC view: two variants")
    for v in variants:
        if set(v["pages"]) == wanted:
            v["flags"] |= F_ALL_CODE
    variants = [v for v in variants if v["pages"]]
    if not variants:
        info["skipped"] = "no host page can be made immutable"

    # which pages hold only x86-64 code (export thunks, syscall thunks): no host execute needed
    no_native = set()
    if chpe:
        covered = {}
        for start, length, kind in chpe[1]:
            for p in range(start // HOST_PAGE, (start + max(length, 1) - 1) // HOST_PAGE + 1):
                covered.setdefault(p, set()).add(kind)
        no_native = {p for p, kinds in covered.items() if kinds == {2}}
        # pages of executable sections past the code map hold no code at all
    info["x64_only_pages"] = len(no_native & wanted)
    for v in variants:
        v["no_native"] = no_native
    return variants, info


def make_ranges(variant):
    """Group the pages into ranges: a run of data pages followed by a run of fill pages (pages of
    one repeated byte: lld pads code with 0xCC up to the file alignment, which is 64 KB in Wine's
    modules; BSS-like tails are zero). Fill pages are mapped from a shared block of the dylib."""
    pages, no_native = variant["pages"], variant["no_native"]
    ranges, cur = [], None
    for p in sorted(pages):
        page = pages[p]
        fill = page[0] if page == page[:1] * HOST_PAGE else None
        flag = R_NO_NATIVE if (fill is not None or p in no_native) else 0
        if cur and cur["end"] == p and fill is not None and (not cur["fills"] or cur["fill"] == fill):
            cur["fill"] = fill
            cur["fills"] += 1
        elif cur and cur["end"] == p and fill is None and cur["data"] and not cur["fills"] and cur["flags"] == flag:
            cur["data"].append(page)
        else:
            cur = dict(start=p, data=[] if fill is not None else [page], fill=fill or 0,
                       fills=int(fill is not None), flags=flag)
            ranges.append(cur)
        cur["end"] = p + 1
    return [dict(rva=r["start"] * HOST_PAGE, data=b"".join(r["data"]), fill=r["fill"],
                 map_size=(r["end"] - r["start"]) * HOST_PAGE, flags=r["flags"]) for r in ranges]


def find_pe_files(paths):
    out = []
    for p in paths:
        if os.path.isdir(p):
            out += [os.path.join(p, f) for f in sorted(os.listdir(p)) if os.path.isfile(os.path.join(p, f))]
        else:
            out.append(p)
    return out


def link_dylib(args, asm, out):
    if args.platform == "ios":
        sdk = subprocess.check_output(["xcrun", "--sdk", "iphoneos", "--show-sdk-path"], text=True).strip()
        cc = ["xcrun", "--sdk", "iphoneos", "clang", "-target", "arm64-apple-ios" + args.min_os, "-isysroot", sdk]
    else:
        cc = ["xcrun", "clang", "-target", "arm64-apple-macos" + args.min_os]
    # -Wl,-no_branch_islands: the section is data to the linker; nothing branches into it.
    # No code of its own, no initializers: dyld only has to map (and the kernel to validate) it.
    cmd = cc + ["-dynamiclib", "-install_name", "@rpath/" + os.path.basename(out),
                "-Wl,-no_branch_islands", "-o", out, asm]
    subprocess.check_call(cmd, cwd=os.path.dirname(asm))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("inputs", nargs="+")
    ap.add_argument("--out", required=True)
    ap.add_argument("--platform", choices=("ios", "macos"), default="ios")
    ap.add_argument("--min-os")
    ap.add_argument("--max-dylib-mb", type=int, default=64)
    ap.add_argument("--fixed-base", choices=("arena", "skip"), default="arena")
    ap.add_argument("--arena-base", type=lambda s: int(s, 0), default=0x7800000000)
    ap.add_argument("--only")
    ap.add_argument("--no-link", action="store_true")
    ap.add_argument("--no-dedup", action="store_true")
    ap.add_argument("--report")
    ap.add_argument("-q", action="store_true")
    args = ap.parse_args()
    if not args.min_os:
        args.min_os = "27.0" if args.platform == "ios" else "14.0"
    only = set(n.lower() for n in args.only.split(",")) if args.only else None
    args.out = os.path.abspath(args.out)
    os.makedirs(args.out, exist_ok=True)
    for f in os.listdir(args.out):
        if f.startswith("winedllcode"):
            os.unlink(os.path.join(args.out, f))

    # ---- analyze ----
    images, infos, seen = [], [], {}
    arena = args.arena_base
    files = find_pe_files(args.inputs)

    def order(path):
        name = os.path.basename(path).lower()
        return (CORE_ORDER.index(name) if name in CORE_ORDER else len(CORE_ORDER), name)

    for path in sorted(files, key=order):
        name = os.path.basename(path).lower()
        if only is not None and name not in only:
            continue
        try:
            img = Image(path)
        except NotPE as e:
            infos.append(dict(name=name, path=path, skipped="not a usable PE file: %s" % e, notes=[]))
            continue
        if img.sha256 in seen:
            infos.append(dict(name=name, path=path, skipped="same file as %s" % seen[img.sha256], notes=[]))
            continue
        seen[img.sha256] = name
        try:
            variants, info = analyze(img, None)
            if args.fixed_base == "arena" and any("hold base relocations" in n for n in info["notes"]):
                # arena slots: 64 KB aligned, image size rounded up to 1 MB plus a 1 MB gap
                variants, info = analyze(img, arena)
                info["fixed_base"] = arena
                arena += round_up(img.map_size, 0xFFFFF) + 0x100000
        except (NotPE, struct.error) as e:
            infos.append(dict(name=name, path=path, skipped="can't model the image: %s" % e, notes=[]))
            continue
        info["variants"] = []
        infos.append(info)
        for v in variants:
            ranges = make_ranges(v)
            if len(ranges) > MAX_RANGES:
                info["skipped"] = "%u page ranges (max %u)" % (len(ranges), MAX_RANGES)
                break
            images.append(dict(img=img, info=info, flags=v["flags"], base=v["base"], ranges=ranges))
        del img.data    # keep memory bounded

    # ---- pack into dylibs ----
    cap = args.max_dylib_mb << 20
    dylibs = []     # dict(blob=bytearray, dedup={})

    def new_dylib():
        dylibs.append(dict(blob=bytearray(FILL_SIZE), dedup={}, fills={0: 0}, images=0))

    dedup_saved = 0
    for image in images:
        need = sum(len(r["data"]) for r in image["ranges"])
        if not dylibs or (len(dylibs[-1]["blob"]) + need > cap and dylibs[-1]["images"]):
            new_dylib()
        dy = dylibs[-1]
        image["dylib"] = len(dylibs) - 1
        dy["images"] += 1
        for r in image["ranges"]:
            r["fill_offset"] = 0
            if len(r["data"]) < r["map_size"]:
                if r["fill"] not in dy["fills"]:
                    dy["fills"][r["fill"]] = len(dy["blob"])
                    dy["blob"] += bytes([r["fill"]]) * FILL_SIZE
                r["fill_offset"] = dy["fills"][r["fill"]]
            if not r["data"]:
                r["offset"] = 0
                continue
            key = hashlib.sha256(r["data"]).digest()
            if not args.no_dedup and key in dy["dedup"]:
                r["offset"] = dy["dedup"][key]
                dedup_saved += len(r["data"])
                continue
            r["offset"] = dy["dedup"][key] = len(dy["blob"])
            dy["blob"] += r["data"]

    # ---- index ----
    strings = bytearray(b"\0")
    entries, ranges_bin = [], bytearray()
    range_count = 0
    for image in sorted(images, key=lambda i: (i["info"]["file_size"], i["img"].sha256, i["flags"])):
        img, info = image["img"], image["info"]
        name_off = len(strings)
        strings += img.name.encode() + b"\0"
        entries.append(struct.pack("<32sQQIIIIII", img.sha256, info["file_size"], image["base"], img.map_size,
                                   image["flags"], image["dylib"], range_count, len(image["ranges"]), name_off))
        for r in image["ranges"]:
            ranges_bin += struct.pack("<IIIIQQ", r["rva"], len(r["data"]), r["map_size"], r["flags"],
                                      r["offset"], r["fill_offset"])
        range_count += len(image["ranges"])
        info["variants"].append(dict(flags=image["flags"], base=image["base"], dylib=image["dylib"],
                                     ranges=[dict(rva=r["rva"], data_size=len(r["data"]), map_size=r["map_size"],
                                                  flags=r["flags"], offset=r["offset"],
                                                  fill_offset=r["fill_offset"]) for r in image["ranges"]]))
    dylib_bin = bytearray()
    for n, dy in enumerate(dylibs):
        dy["file"] = "winedllcode-%u.so" % n
        dy["build_id"] = hashlib.sha256(bytes(dy["blob"])).digest()[:16]
        dylib_bin += struct.pack("<64s16sQQ", dy["file"].encode(), dy["build_id"], len(dy["blob"]), 0)
    header = struct.pack("<8sIIIIIIIIIII3I", INDEX_MAGIC, INDEX_VERSION, 64, HOST_PAGE, FILL_SIZE,
                         len(dylibs), 96, len(entries), 72, range_count, 32, len(strings), 0, 0, 0)
    assert len(header) == 64 and all(len(e) == 72 for e in entries)
    with open(os.path.join(args.out, "winedllcode.idx"), "wb") as f:
        f.write(header + dylib_bin + b"".join(entries) + ranges_bin + strings)

    # ---- dylibs ----
    for n, dy in enumerate(dylibs):
        stem = os.path.join(args.out, "winedllcode-%u" % n)
        with open(stem + ".bin", "wb") as f:
            f.write(dy["blob"])
        with open(stem + ".S", "w") as f:
            f.write("""// Generated by scripts/make-signed-dll-code.py: code pages of Wine's PE modules.
// 16 KB-aligned so that every page of a PE section is one signed page of this Mach-O.
.section __TEXT,__widllcode,regular,pure_instructions
.p2align 14
.globl _wi_signed_code
_wi_signed_code:
.incbin "%s"
.globl _wi_signed_code_end
_wi_signed_code_end:
.section __TEXT,__const
.p2align 4
.globl _wi_signed_build_id
_wi_signed_build_id:
.byte %s
.globl _wi_signed_code_size
_wi_signed_code_size:
.quad %u
""" % (os.path.basename(stem) + ".bin", ",".join(str(b) for b in dy["build_id"]), len(dy["blob"])))
        if not args.no_link:
            link_dylib(args, stem + ".S", stem + ".so")
            os.unlink(stem + ".bin")
            os.unlink(stem + ".S")

    # ---- report ----
    packed = [i for i in infos if i.get("variants")]
    skipped = [i for i in infos if i.get("skipped")]
    code = sum(len(dy["blob"]) for dy in dylibs)
    mapped = sum(r["map_size"] for i in images for r in i["ranges"])
    summary = dict(platform=args.platform, files=len(infos), packed=len(packed), entries=len(entries),
                   dylibs=[dict(file=dy["file"], code_bytes=len(dy["blob"]), images=dy["images"],
                                build_id=dy["build_id"].hex()) for dy in dylibs],
                   code_bytes=code, mapped_bytes=mapped, dedup_saved_bytes=dedup_saved,
                   all_code=sum(1 for i in images if i["flags"] & F_ALL_CODE),
                   fixed_base=sum(1 for i in images if i["base"]),
                   two_variants=sum(1 for i in packed if len(i["variants"]) > 1),
                   mixed_page_images=sum(1 for i in packed if i.get("mixed_pages")),
                   relocs_in_code_images=sum(1 for i in infos if i.get("relocs_in_code")),
                   fixups_in_code_images=sum(1 for i in infos if i.get("arm64x_fixups_in_code")),
                   exec_section_aligned_bytes=sum(i.get("exec_section_aligned", 0) for i in packed),
                   x64_only_pages=sum(i.get("x64_only_pages", 0) for i in packed),
                   skipped=len(skipped))
    with open(os.path.join(args.out, "winedllcode.txt"), "w") as f:
        f.write("# scripts/make-signed-dll-code.py: %u images in %u dylib(s), %.1f MB of code pages\n" %
                (len(entries), len(dylibs), code / 1048576))
        for dy in summary["dylibs"]:
            f.write("dylib %s  %u bytes  %u images  build id %s\n" % (dy["file"], dy["code_bytes"], dy["images"], dy["build_id"]))
        for i in infos:
            if i.get("skipped") and not i.get("variants"):
                f.write("skip  %-28s %s\n" % (i["name"], i["skipped"]))
                continue
            for v in i["variants"]:
                views = "+".join(n for b, n in ((F_VIEW_NATIVE, "native"), (F_VIEW_EC, "ec")) if v["flags"] & b)
                f.write("image %-28s %s  views %s%s  base %s  dylib %u  %s\n" % (
                    i["name"], i["sha256"][:16], views, "  all-code" if v["flags"] & F_ALL_CODE else "  PARTIAL",
                    "%#x" % v["base"] if v["base"] else "any", v["dylib"],
                    " ".join("%#x+%#x/%#x@%#x%s" % (r["rva"], r["data_size"], r["map_size"], r["offset"],
                                                   "x" if r["flags"] & R_NO_NATIVE else "") for r in v["ranges"])))
            for n in i["notes"]:
                f.write("      note: %s\n" % n)
    if args.report:
        with open(args.report, "w") as f:
            json.dump(dict(summary=summary, images=infos), f, indent=1, default=str)
    if not args.q:
        for i in infos:
            for n in i.get("notes", []):
                print("%s: %s" % (i["name"], n))
            if i.get("skipped") and "no executable section" not in i["skipped"] and "same file" not in i["skipped"]:
                print("%s: skipped: %s" % (i["name"], i["skipped"]))
    print("signed code: %u images (%u all-code, %u fixed-base, %u with two view variants) from %u files, "
          "%u skipped; %.1f MB in %u dylib(s) (%.1f MB mapped; %.1f MB would be primed; dedup saved %.1f MB) -> %s" %
          (len(entries), summary["all_code"], summary["fixed_base"], summary["two_variants"], len(infos),
           len(skipped), code / 1048576, len(dylibs), mapped / 1048576,
           summary["exec_section_aligned_bytes"] / 1048576, dedup_saved / 1048576, args.out))
    return 0


if __name__ == "__main__":
    sys.exit(main())
