#!/usr/bin/env python3
"""Writes the crafted archives for tests/app-flow (see main.swift) into the given folder."""
import os
import struct
import sys
import zipfile
import zlib

out = sys.argv[1]
os.makedirs(out, exist_ok=True)


def path(name):
    return os.path.join(out, name)


# 1. Plain: stored + deflated + empty file + empty folder + nested, Unicode name.
with zipfile.ZipFile(path("plain.zip"), "w") as z:
    z.writestr(zipfile.ZipInfo("readme.txt"), b"hello\r\n", compress_type=zipfile.ZIP_STORED)
    z.writestr("data/big.bin", bytes(range(256)) * 4096, compress_type=zipfile.ZIP_DEFLATED)
    z.writestr("data/zeros.bin", b"\0" * (3 << 20), compress_type=zipfile.ZIP_DEFLATED)
    z.writestr("empty.txt", b"")
    z.writestr(zipfile.ZipInfo("emptydir/"), b"")
    z.writestr("caf\u00e9/\u65e5\u672c.txt", "unicode".encode())

# 2. One top-level folder (to be stripped).
with zipfile.ZipFile(path("toplevel.zip"), "w", zipfile.ZIP_DEFLATED) as z:
    z.writestr(zipfile.ZipInfo("app-1.0/"), b"")
    z.writestr("app-1.0/app.txt", b"app")
    z.writestr("app-1.0/sub/more.txt", b"more")

# 3. Hostile names: must not escape, must not abort the import.
with zipfile.ZipFile(path("hostile.zip"), "w", zipfile.ZIP_DEFLATED) as z:
    z.writestr("good.txt", b"good")
    z.writestr("../escape.txt", b"bad")
    z.writestr("a/../../escape2.txt", b"bad")
    z.writestr("/absolute.txt", b"abs")
    z.writestr("C:/drive.txt", b"drive")
    z.writestr("dir\\back\\slash.txt", b"backslash")
    z.writestr("bad:name?.txt", b"chars")
    z.writestr("trail./x.txt", b"trailing dot folder")
    z.writestr("CON.txt", b"device name")
    link = zipfile.ZipInfo("link")
    link.create_system = 3
    link.external_attr = (0o120777 << 16)
    z.writestr(link, b"/etc/passwd")

# 4. ZIP64 records for small files.
with zipfile.ZipFile(path("zip64.zip"), "w", zipfile.ZIP_DEFLATED, allowZip64=True) as z:
    with z.open("first.txt", "w", force_zip64=True) as f:
        f.write(b"zip64 one")
    with z.open("dir/second.bin", "w", force_zip64=True) as f:
        f.write(b"\x01\x02\x03" * 50000)

# 5. Data descriptors (sizes after the data), as streaming writers produce.
class NoSeek:
    def __init__(self, f):
        self.f = f
    def write(self, b):
        return self.f.write(b)
    def flush(self):
        self.f.flush()
with open(path("streamed.zip"), "wb") as raw:
    with zipfile.ZipFile(NoSeek(raw), "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("s/one.txt", b"streamed one " * 1000)
        z.writestr("two.txt", b"streamed two")

# 6. Damaged: a flipped byte in the compressed data of a stored file -> CRC error.
with zipfile.ZipFile(path("ok-for-damage.zip"), "w", zipfile.ZIP_STORED) as z:
    z.writestr("fine.txt", b"fine")
    z.writestr("payload.bin", b"0123456789" * 1000)
data = bytearray(open(path("ok-for-damage.zip"), "rb").read())
at = data.find(b"0123456789" * 3) + 500
data[at] ^= 0xFF
open(path("badcrc.zip"), "wb").write(data)
os.remove(path("ok-for-damage.zip"))

# 7. Cut off in the middle.
whole = open(path("plain.zip"), "rb").read()
open(path("truncated.zip"), "wb").write(whole[: len(whole) // 2])

# 8. Claims to be smaller than it is (declared size 10, real 100000): must stop, not fill the disk.
raw = b"A" * 100000
comp = zlib.compressobj(9, zlib.DEFLATED, -15)
cdata = comp.compress(raw) + comp.flush()
name = b"liar.bin"
crc = zlib.crc32(raw)
local = struct.pack("<IHHHHHIIIHH", 0x04034B50, 20, 0, 8, 0, 0, crc, len(cdata), 10, len(name), 0) + name
central = struct.pack("<IHHHHHHIIIHHHHHII", 0x02014B50, 20, 20, 0, 8, 0, 0, crc, len(cdata), 10, len(name), 0, 0, 0, 0, 0, 0) + name
eocd = struct.pack("<IHHHHIIH", 0x06054B50, 0, 0, 1, 1, len(central), len(local) + len(cdata), 0)
open(path("liar.zip"), "wb").write(local + cdata + central + eocd)

# 9. Encrypted flag set.
with zipfile.ZipFile(path("enc-src.zip"), "w", zipfile.ZIP_STORED) as z:
    z.writestr("secret.txt", b"secret")
data = bytearray(open(path("enc-src.zip"), "rb").read())
lo = data.find(b"PK\x03\x04")
data[lo + 6] |= 1
ce = data.find(b"PK\x01\x02")
data[ce + 8] |= 1
open(path("encrypted.zip"), "wb").write(data)
os.remove(path("enc-src.zip"))

# 10. Not a zip at all; an archive with a comment; an empty archive.
open(path("notzip.zip"), "wb").write(b"this is not a zip file, just text\n" * 10)
with zipfile.ZipFile(path("comment.zip"), "w") as z:
    z.writestr("c.txt", b"comment")
    z.comment = b"an archive comment " * 20
with zipfile.ZipFile(path("empty.zip"), "w") as z:
    pass
print("crafted zips:", ", ".join(sorted(os.listdir(out))))
