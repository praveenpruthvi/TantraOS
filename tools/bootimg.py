#!/usr/bin/env python3
"""Read and write Android boot images (header versions 0-2; info also for 3-4).

Phones that boot through an Android bootloader (Samsung S-Boot, Qualcomm ABL,
...) load the kernel, an optional ramdisk and, from header version 2, a device
tree from such an image. For a port, the safe way to build one is to copy every
load address and field from the device's stock boot image and replace only the
contents:

  tools/bootimg.py info stock-boot.img
  tools/bootimg.py unpack stock-boot.img outdir/
  tools/bootimg.py vbmeta-disabled -o vbmeta.img
  tools/bootimg.py pack --like stock-boot.img --kernel Image.gz --dtb board.dtb \\
                        --ramdisk initramfs.cpio.gz --cmdline "console=tty0" -o boot.img

`--like` takes header version, page size, base addresses, OS version and the
board name from the stock image; explicit options override them.
"""
import argparse
import hashlib
import os
import struct
import sys

MAGIC = b"ANDROID!"
SEANDROID = b"SEANDROIDENFORCE"  # Samsung's footer; S-Boot warns without it on some models

# v0-v2 header: fixed part, then v1 and v2 extensions
V0 = struct.Struct("<8s10I16s512s32s1024s")
V1_EXT = struct.Struct("<IQI")
V2_EXT = struct.Struct("<IQ")
V3 = struct.Struct("<8s4I4I I1536s")


def os_version_str(v):
    if not v:
        return "unset"
    ver, lvl = v >> 11, v & 0x7FF
    return "Android %d.%d.%d, patch level %04d-%02d" % (
        ver >> 14, (ver >> 7) & 0x7F, ver & 0x7F, (lvl >> 4) + 2000, lvl & 0xF)


def os_version_val(version, patch):
    a, b, c = (int(x) for x in (version.split(".") + ["0", "0"])[:3])
    y, m = (int(x) for x in patch.split("-")[:2])
    return ((a << 14 | b << 7 | c) << 11) | ((y - 2000) << 4 | m)


def pad(n, page):
    return (page - n % page) % page


def parse(data):
    if data[:8] != MAGIC:
        sys.exit("not an Android boot image (no ANDROID! magic)")
    hv = struct.unpack_from("<I", data, 40)[0]
    h = {"header_version": hv}
    if hv >= 3:
        f = V3.unpack_from(data, 0)
        h.update(kernel_size=f[1], ramdisk_size=f[2], os_version=f[3], header_size=f[4], page_size=4096,
                 cmdline=f[10].rstrip(b"\0").decode(errors="replace"))
        page, off = 4096, 4096
        h["kernel"] = data[off:off + h["kernel_size"]]
        off += h["kernel_size"] + pad(h["kernel_size"], page)
        h["ramdisk"] = data[off:off + h["ramdisk_size"]]
        h["second"] = h["dtbo"] = h["dtb"] = b""
        return h
    f = V0.unpack_from(data, 0)
    (_, ks, ka, rs, ra, ss, sa, ta, page, _, osv, name, cmd, ident, extra) = f
    h.update(kernel_size=ks, kernel_addr=ka, ramdisk_size=rs, ramdisk_addr=ra, second_size=ss, second_addr=sa,
             tags_addr=ta, page_size=page, os_version=osv, name=name.rstrip(b"\0").decode(errors="replace"),
             cmdline=(cmd.rstrip(b"\0") + extra.rstrip(b"\0")).decode(errors="replace"), id=ident.hex())
    off = V0.size
    dtbo_size = dtb_size = 0
    if hv >= 1:
        dtbo_size, h["dtbo_offset"], h["header_size"] = V1_EXT.unpack_from(data, off)
        off += V1_EXT.size
    if hv >= 2:
        dtb_size, h["dtb_addr"] = V2_EXT.unpack_from(data, off)
    h["dtbo_size"], h["dtb_size"] = dtbo_size, dtb_size
    off = page
    for part, size in (("kernel", ks), ("ramdisk", rs), ("second", ss), ("dtbo", dtbo_size), ("dtb", dtb_size)):
        h[part] = data[off:off + size]
        off += size + pad(size, page)
    h["image_end"] = off
    h["samsung_footer"] = SEANDROID in data[off:off + 64]
    return h


def guess_base(h):
    """The usual base: kernel_addr - 0x8000 (mkbootimg's default kernel offset)."""
    return h["kernel_addr"] - 0x8000


def cmd_info(args):
    data = open(args.image, "rb").read()
    h = parse(data)
    print("header version  %d, page size %d" % (h["header_version"], h["page_size"]))
    print("os version      %s" % os_version_str(h["os_version"]))
    if h["header_version"] < 3:
        print("board name      %r" % h["name"])
        print("kernel          %9d bytes at 0x%08x (base 0x%08x + 0x%x)" % (
            h["kernel_size"], h["kernel_addr"], guess_base(h), h["kernel_addr"] - guess_base(h)))
        print("ramdisk         %9d bytes at 0x%08x" % (h["ramdisk_size"], h["ramdisk_addr"]))
        print("second          %9d bytes at 0x%08x" % (h["second_size"], h["second_addr"]))
        print("tags            at 0x%08x" % h["tags_addr"])
        if h["header_version"] >= 1:
            print("recovery dtbo   %9d bytes" % h["dtbo_size"])
        if h["header_version"] >= 2:
            print("dtb             %9d bytes at 0x%08x" % (h["dtb_size"], h["dtb_addr"]))
        print("samsung footer  %s" % ("yes" if h["samsung_footer"] else "no"))
    else:
        print("kernel          %9d bytes" % h["kernel_size"])
        print("ramdisk         %9d bytes" % h["ramdisk_size"])
    print("cmdline         %s" % h["cmdline"])
    k = h["kernel"]
    kind = ("gzip" if k[:2] == b"\x1f\x8b" else "lz4" if k[:4] == b"\x02\x21\x4c\x18" else
            "arm64 Image" if k[56:60] == b"ARM\x64" else
            "arm zImage" if k[0x24:0x28] == b"\x18\x28\x6f\x01" else "unknown")
    print("kernel format   %s" % kind)
    if h.get("dtb_size") == 0 and kind == "gzip":
        print("note            no dtb section: the device tree is appended to the kernel, or read "
              "from a separate dtb partition")


def cmd_unpack(args):
    h = parse(open(args.image, "rb").read())
    os.makedirs(args.outdir, exist_ok=True)
    for part in ("kernel", "ramdisk", "second", "dtbo", "dtb"):
        if h.get(part):
            open(os.path.join(args.outdir, part), "wb").write(h[part])
            print("%-8s %9d bytes" % (part, len(h[part])))
    open(os.path.join(args.outdir, "cmdline"), "w").write(h["cmdline"] + "\n")


def cmd_pack(args):
    like = parse(open(args.like, "rb").read()) if args.like else {}
    hv = args.header_version if args.header_version is not None else like.get("header_version", 0)
    if hv > 2:
        sys.exit("packing header version %d is not supported (0-2 only)" % hv)
    page = args.pagesize or like.get("page_size", 2048)
    if args.base is not None:
        base = args.base
        ka = base + args.kernel_offset
        ra = base + args.ramdisk_offset
        sa = base + args.second_offset
        ta = base + args.tags_offset
        da = base + args.dtb_offset
    elif like:
        ka, ra, sa, ta = like["kernel_addr"], like["ramdisk_addr"], like["second_addr"], like["tags_addr"]
        da = like.get("dtb_addr", 0)
    else:
        sys.exit("give --base or --like")
    if args.os_version:
        osv = os_version_val(args.os_version, args.os_patch_level or "2026-01")
    else:
        osv = like.get("os_version", 0)
    name = (args.board if args.board is not None else like.get("name", "")).encode()
    cmdline = (args.cmdline if args.cmdline is not None else like.get("cmdline", "")).encode()
    if len(cmdline) > 512 + 1024 - 1:
        sys.exit("command line too long")

    rd = lambda p: open(p, "rb").read() if p else b""
    kernel, ramdisk, second, dtb = rd(args.kernel), rd(args.ramdisk), rd(args.second), rd(args.dtb)
    dtbo = rd(args.dtbo)
    if dtbo and hv < 1:
        sys.exit("--dtbo (recovery dtbo) needs header version 1 or later")
    if dtb and hv < 2:
        sys.exit("--dtb needs header version 2; with 0 or 1 append the dtb to the kernel instead "
                 "(cat Image.gz board.dtb > kernel)")

    sha = hashlib.sha1()
    for blob in (kernel, ramdisk, second) + ((dtbo,) if hv >= 1 else ()) + ((dtb,) if hv >= 2 else ()):
        sha.update(blob)
        sha.update(struct.pack("<I", len(blob)))
    ident = sha.digest().ljust(32, b"\0")

    hdr = V0.pack(MAGIC, len(kernel), ka, len(ramdisk), ra, len(second), sa, ta, page, hv, osv,
                  name[:15], cmdline[:511], ident, cmdline[511:])
    if hv >= 1:
        # recovery_dtbo_offset: where it starts in the image, after kernel, ramdisk and second
        dtbo_off = 0
        if dtbo:
            dtbo_off = page + sum(len(b) + pad(len(b), page) for b in (kernel, ramdisk, second))
        hdr += V1_EXT.pack(len(dtbo), dtbo_off, V0.size + V1_EXT.size + (V2_EXT.size if hv >= 2 else 0))
    if hv >= 2:
        hdr += V2_EXT.pack(len(dtb), da)
    out = hdr + b"\0" * pad(len(hdr), page)
    for blob in (kernel, ramdisk, second) + ((dtbo,) if hv >= 1 else ()) + ((dtb,) if hv >= 2 else ()):
        out += blob + b"\0" * pad(len(blob), page)
    if args.samsung_footer or (args.samsung_footer is None and like.get("samsung_footer")):
        out += SEANDROID
    open(args.output, "wb").write(out)
    print("%s: header v%d, page %d, %d bytes (kernel %d, ramdisk %d, recovery dtbo %d, dtb %d)"
          % (args.output, hv, page, len(out), len(kernel), len(ramdisk), len(dtbo), len(dtb)))


def cmd_vbmeta_disabled(args):
    """An empty AVB vbmeta image with verification turned off (flags 2), as
    `avbtool make_vbmeta_image --flags 2 --padding_size 4096` makes. An unlocked
    bootloader then boots images that are not signed by the vendor."""
    hdr = struct.pack(">4sII QQ I QQ QQ QQ QQ QQ Q II 48s 80s", b"AVB0", 1, 0, 0, 0, 0,
                      0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, b"tantraos bootimg.py", b"")
    assert len(hdr) == 256
    open(args.output, "wb").write(hdr.ljust(4096, b"\0"))
    print("%s: vbmeta, verification disabled (flags 2), 4096 bytes" % args.output)


def cmd_dt_table(args):
    """Wrap device trees in an Android dt_table (DTB section of a header v2 boot
    image on MediaTek and some other bootloaders), one entry per file, id, rev
    and custom fields 0, as the stock Galaxy M02 image has them."""
    blobs = [open(p, "rb").read() for p in args.dtb]
    for p, b in zip(args.dtb, blobs):
        if b[:4] != b"\xd0\x0d\xfe\xed":
            sys.exit("%s is not a flattened device tree" % p)
    hdr_size, entry_size = 32, 32
    off = hdr_size + entry_size * len(blobs)
    entries = b""
    for b in blobs:
        entries += struct.pack(">8I", len(b), off, 0, 0, 0, 0, 0, 0)
        off += len(b)
    total = off
    out = struct.pack(">8I", 0xD7B7AB1E, total, hdr_size, entry_size, len(blobs), hdr_size,
                      args.page_size, 0) + entries + b"".join(blobs)
    open(args.output, "wb").write(out)
    print("%s: dt_table, %d entr%s, %d bytes" % (args.output, len(blobs), "y" if len(blobs) == 1 else "ies", len(out)))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("info", help="print the header")
    p.add_argument("image")
    p.set_defaults(fn=cmd_info)
    p = sub.add_parser("unpack", help="write kernel, ramdisk, second, dtbo, dtb and cmdline to a directory")
    p.add_argument("image")
    p.add_argument("outdir")
    p.set_defaults(fn=cmd_unpack)
    p = sub.add_parser("pack", help="build an image")
    p.add_argument("--like", help="stock boot image to copy header fields from")
    p.add_argument("--kernel", required=True)
    p.add_argument("--ramdisk")
    p.add_argument("--second")
    p.add_argument("--dtb")
    p.add_argument("--dtbo", help="recovery dtbo (header v1 and later), e.g. from the stock recovery image")
    p.add_argument("--cmdline")
    p.add_argument("--board")
    p.add_argument("--header-version", type=int)
    p.add_argument("--pagesize", type=int)
    p.add_argument("--base", type=lambda s: int(s, 0))
    p.add_argument("--kernel-offset", type=lambda s: int(s, 0), default=0x8000)
    p.add_argument("--ramdisk-offset", type=lambda s: int(s, 0), default=0x1000000)
    p.add_argument("--second-offset", type=lambda s: int(s, 0), default=0xF00000)
    p.add_argument("--tags-offset", type=lambda s: int(s, 0), default=0x100)
    p.add_argument("--dtb-offset", type=lambda s: int(s, 0), default=0x1F00000)
    p.add_argument("--os-version", help="e.g. 11.0.0")
    p.add_argument("--os-patch-level", help="e.g. 2023-01")
    p.add_argument("--samsung-footer", action="store_true", default=None)
    p.add_argument("-o", "--output", required=True)
    p.set_defaults(fn=cmd_pack)
    p = sub.add_parser("dt-table", help="wrap device trees in an Android dt_table")
    p.add_argument("dtb", nargs="+")
    p.add_argument("--page-size", type=int, default=2048)
    p.add_argument("-o", "--output", required=True)
    p.set_defaults(fn=cmd_dt_table)
    p = sub.add_parser("vbmeta-disabled", help="write an empty vbmeta image with verification disabled")
    p.add_argument("-o", "--output", required=True)
    p.set_defaults(fn=cmd_vbmeta_disabled)
    args = ap.parse_args()
    args.fn(args)


if __name__ == "__main__":
    main()
