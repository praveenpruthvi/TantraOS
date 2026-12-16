#!/usr/bin/env python3
"""Unpack Android's super partition (dynamic partitions) from stock firmware, read only.

  tools/android-super.py list    super.img             # partitions and their extents
  tools/android-super.py extract super.img OUTDIR [NAME ...]

super.img may be an Android sparse image (as in Samsung's AP archive, after
`lz4 -d`) or a raw one. Each logical partition (system, vendor, product, ...)
is written to OUTDIR/NAME.img as a raw filesystem image, which `debugfs` (ext4)
or `fsck.erofs --extract` (EROFS) can read without mounting. Only the first
metadata slot is read; partitions of the "_b" slot are skipped when empty.
"""
import os
import struct
import sys

SECTOR = 512
SPARSE_MAGIC = 0xED26FF3A
GEOMETRY_MAGIC = 0x616C4467
HEADER_MAGIC = 0x414C5030
GEOMETRY_OFFSET = 4096          # LP_PARTITION_RESERVED_BYTES
LP_TARGET_TYPE_LINEAR = 0


class Sparse:
    """Random access to an Android sparse image without expanding it."""

    def __init__(self, f):
        self.f = f
        hdr = f.read(28)
        (magic, _maj, _min, fhs, chs, self.blk, total_blks, chunks, _crc) = struct.unpack("<IHHHHIIII", hdr)
        assert magic == SPARSE_MAGIC
        f.seek(fhs)
        self.map = []           # (first block, blocks, kind, file offset or fill bytes)
        blk = 0
        for _ in range(chunks):
            ctype, _r, csz, tsz = struct.unpack("<HHII", f.read(chs)[:12])
            pos = f.tell()
            if ctype == 0xCAC1:
                self.map.append((blk, csz, "raw", pos))
            elif ctype == 0xCAC2:
                self.map.append((blk, csz, "fill", f.read(4)))
            elif ctype == 0xCAC3:
                self.map.append((blk, csz, "hole", None))
            f.seek(pos + tsz - chs)
            if ctype != 0xCAC4:
                blk += csz
        self.size = total_blks * self.blk

    def read(self, off, n):
        out = bytearray()
        for first, count, kind, val in self.map:
            start, end = first * self.blk, (first + count) * self.blk
            if end <= off or start >= off + n:
                continue
            a, b = max(off, start), min(off + n, end)
            if kind == "raw":
                self.f.seek(val + a - start)
                out += self.f.read(b - a)
            elif kind == "fill":
                out += (val * ((b - a) // 4 + 1))[: b - a]
            else:
                out += bytes(b - a)
        return bytes(out)


class Raw:
    def __init__(self, f):
        self.f = f
        f.seek(0, 2)
        self.size = f.tell()

    def read(self, off, n):
        self.f.seek(off)
        return self.f.read(n)


def open_image(path):
    f = open(path, "rb")
    magic = struct.unpack("<I", f.read(4))[0]
    f.seek(0)
    return Sparse(f) if magic == SPARSE_MAGIC else Raw(f)


def read_metadata(img):
    geo = img.read(GEOMETRY_OFFSET, 4096)
    magic, _struct_size = struct.unpack_from("<II", geo)
    if magic != GEOMETRY_MAGIC:
        sys.exit("no dynamic-partition geometry at 4096: not a super image")
    max_size, slot_count, block_size = struct.unpack_from("<III", geo, 40)
    meta_off = GEOMETRY_OFFSET + 2 * 4096          # primary geometry, backup geometry
    hdr = img.read(meta_off, 256)
    magic, major, minor, hsize = struct.unpack_from("<IHHI", hdr)
    if magic != HEADER_MAGIC:
        sys.exit("bad metadata header")
    tables_size = struct.unpack_from("<I", hdr, 44)[0]
    descs = struct.unpack_from("<12I", hdr, 80)    # partitions, extents, groups, block devices
    tables = img.read(meta_off + hsize, tables_size)

    def table(i):
        off, num, size = descs[3 * i: 3 * i + 3]
        return [tables[off + k * size: off + (k + 1) * size] for k in range(num)]

    extents = [struct.unpack_from("<QIQI", e) for e in table(1)]
    parts = []
    for p in table(0):
        name = p[:36].rstrip(b"\0").decode()
        _attrs, first, count, _group = struct.unpack_from("<IIII", p, 36)
        exts = [(n, data) for n, ttype, data, _src in extents[first:first + count] if ttype == LP_TARGET_TYPE_LINEAR]
        parts.append((name, exts))
    return "%d.%d" % (major, minor), slot_count, parts


def main():
    if len(sys.argv) < 3 or sys.argv[1] not in ("list", "extract"):
        sys.exit(__doc__)
    img = open_image(sys.argv[2])
    version, slots, parts = read_metadata(img)
    if sys.argv[1] == "list":
        print("super: %d bytes, metadata %s, %d slot(s)" % (img.size, version, slots))
        for name, exts in parts:
            size = sum(n for n, _ in exts) * SECTOR
            print("  %-16s %10d bytes  %s" % (name, size, ", ".join("sector %d +%d" % (d, n) for n, d in exts) or "empty"))
        return
    outdir = sys.argv[3]
    want = set(sys.argv[4:])
    os.makedirs(outdir, exist_ok=True)
    for name, exts in parts:
        if (want and name not in want) or not exts:
            continue
        dest = os.path.join(outdir, name + ".img")
        with open(dest, "wb") as out:
            for n, data in exts:
                left, off = n * SECTOR, data * SECTOR
                while left:
                    chunk = min(left, 64 << 20)
                    out.write(img.read(off, chunk))
                    off += chunk
                    left -= chunk
        print("%s: %d bytes" % (dest, os.path.getsize(dest)))


if __name__ == "__main__":
    main()
