#!/usr/bin/env python3
"""Inspect Samsung stock firmware for a device port (read only, nothing is flashed).

  tools/samsung-fw.py AP_T515XX....tar.md5 out/fw-sm-t515/

Extracts the small images from the AP (and BL, if given) archive: boot,
recovery, dtb, dtbo, vbmeta. Decompresses them (lz4), prints the boot image
header (tools/bootimg.py), splits device tree containers (Android dt_table, or
device trees simply placed one after another), decompiles every device tree
with dtc and summarises what a mainline port needs: model and board ids, the
memory map, reserved memory (the boot framebuffer is one of these), display
resolution and the kernel command line. Everything goes to the output
directory, with the summary in summary.txt.

Runs in the build container (`make shell`), which has dtc and lz4 under
out/host/bin once the image has been built.
"""
import os
import re
import shutil
import struct
import subprocess
import sys
import tarfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HOST_BIN = os.path.join(ROOT, "out", "host", "bin")
WANT = re.compile(r"^(boot|recovery|dtb|dt|dtbo|vbmeta|vbmeta_samsung)\.img(\.lz4)?$")
FDT_MAGIC = b"\xd0\x0d\xfe\xed"
DT_TABLE_MAGIC = 0xD7B7AB1E

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import importlib.util  # noqa: E402
_spec = importlib.util.spec_from_file_location("bootimg", os.path.join(os.path.dirname(__file__), "bootimg.py"))
bootimg = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(bootimg)

out_lines = []


def say(s=""):
    print(s)
    out_lines.append(s)


def tool(name):
    p = os.path.join(HOST_BIN, name)
    if os.path.exists(p):
        return p
    p = shutil.which(name)
    if not p:
        sys.exit("%s not found: build the image first (make build) so out/host/bin has it" % name)
    return p


def extract(archive, outdir):
    got = []
    with tarfile.open(archive) as t:
        for m in t.getmembers():
            base = os.path.basename(m.name)
            if not m.isfile() or not WANT.match(base):
                continue
            dest = os.path.join(outdir, base)
            with t.extractfile(m) as src, open(dest, "wb") as dst:
                shutil.copyfileobj(src, dst)
            if dest.endswith(".lz4"):
                subprocess.run([tool("lz4"), "-d", "-f", "-q", dest, dest[:-4]], check=True)
                os.remove(dest)
                dest = dest[:-4]
            got.append(dest)
    return got


def split_dt(data):
    """[(label, fdt bytes)] from an Android dt_table, or from FDTs placed back to back."""
    if len(data) >= 32 and struct.unpack_from(">I", data, 0)[0] == DT_TABLE_MAGIC:
        _, total, hsize, esize, count, eoff, page, ver = struct.unpack_from(">8I", data, 0)
        res = []
        for i in range(count):
            size, off, ident, rev, c0, c1, c2, c3 = struct.unpack_from(">8I", data, eoff + i * esize)
            res.append(("entry %d id 0x%x rev 0x%x" % (i, ident, rev), data[off:off + size]))
        return "Android dt_table v%d, %d entries" % (ver, count), res
    res, off = [], data.find(FDT_MAGIC)
    while off >= 0:
        size = struct.unpack_from(">I", data, off + 4)[0]
        res.append(("at offset 0x%x" % off, data[off:off + size]))
        off = data.find(FDT_MAGIC, off + max(size, 4))
    return "%d device tree(s) back to back" % len(res), res


def node_blocks(dts, pattern):
    """(path-ish name, text) of nodes whose name matches pattern, one level of body."""
    out = []
    for m in re.finditer(r"^(\s*)([\w,.@+-]*(?:%s)[\w,.@+-]*) \{\n(.*?)^\1\};" % pattern, dts, re.M | re.S | re.I):
        out.append((m.group(2), m.group(3)))
    return out


def prop(text, name):
    m = re.search(r"^\s*%s = (.*?);$" % re.escape(name), text, re.M)
    return m.group(1) if m else None


def summarise_dts(dts):
    for p in ("model", "compatible", "model_info-chip", "model_info-platform", "board_id", "board_rev"):
        v = prop(dts, p)
        if v:
            say("    %-16s %s" % (p, v[:160]))
    for name, body in node_blocks(dts, r"memory"):
        if not name.startswith("memory"):
            continue
        say("    memory %-9s reg = %s" % (name, prop(body, "reg")))
    for name, body in node_blocks(dts, r"reserved-memory"):
        for m in re.finditer(r"^\t*([\w,.@+-]+) \{\n(.*?)^\t*\};", body, re.M | re.S):
            reg = prop(m.group(2), "reg")
            size = prop(m.group(2), "size")
            mark = "   <-- framebuffer?" if re.search(r"fb|frame|decon|disp|dpu", m.group(1), re.I) else ""
            say("    reserved %-28s %s%s" % (m.group(1), "reg = " + reg if reg else "size = %s" % size, mark))
    for name, body in node_blocks(dts, r"framebuffer|fb_handover|decon|dpu"):
        reg = prop(body, "reg")
        if reg or "resolution" in body:
            say("    node %-30s reg = %s" % (name, reg))
    for name, body in node_blocks(dts, r"gpio[_-]keys"):
        for m in re.finditer(r"^\t*([\w,.@+-]+) \{\n(.*?)^\t*\};", body, re.M | re.S):
            say("    key %-14s gpios = %s, code = %s" % (m.group(1), prop(m.group(2), "gpios"),
                                                       prop(m.group(2), "linux,code")))
    for key in ("resolution", "xres", "yres", "mode", "timing,refresh", "size"):
        for m in re.finditer(r"^\s*(%s) = (.*?);$" % re.escape(key), dts, re.M):
            if key in ("mode", "size") and "<" not in m.group(2):
                continue
            if key == "size":
                continue
            say("    display %-14s %s" % (m.group(1), m.group(2)))
    v = prop(dts, "bootargs")
    if v:
        say("    bootargs         %s" % v[:200])


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    *archives, outdir = sys.argv[1:]
    os.makedirs(outdir, exist_ok=True)
    images = []
    for a in archives:
        say("== %s" % os.path.basename(a))
        images += extract(a, outdir)
    for img in sorted(images):
        data = open(img, "rb").read()
        base = os.path.basename(img)
        say("\n== %s (%d bytes)" % (base, len(data)))
        if data[:8] == bootimg.MAGIC:
            import contextlib
            import io
            buf = io.StringIO()
            with contextlib.redirect_stdout(buf):
                bootimg.cmd_info(type("A", (), {"image": img})())
            for line in buf.getvalue().splitlines():
                say("  " + line)
            h = bootimg.parse(data)
            if h.get("dtb"):
                dtb_path = img + ".dtb-section"
                open(dtb_path, "wb").write(h["dtb"])
                data, base = h["dtb"], base + " dtb section"
            elif h["kernel"][:2] == b"\x1f\x8b" and FDT_MAGIC in h["kernel"][-4 << 20:]:
                say("  device tree appended to the kernel")
                data = h["kernel"]
            else:
                continue
        if data[:4] == b"AVB0":
            say("  AVB vbmeta (flags at 120: %d)" % struct.unpack_from(">I", data, 120)[0])
            continue
        kind, dts_list = split_dt(data)
        if not dts_list:
            say("  no device trees found")
            continue
        say("  %s" % kind)
        for i, (label, fdt) in enumerate(dts_list):
            stem = os.path.join(outdir, "%s.%d" % (os.path.basename(img), i))
            open(stem + ".dtb", "wb").write(fdt)
            r = subprocess.run([tool("dtc"), "-q", "-I", "dtb", "-O", "dts", "-o", stem + ".dts", stem + ".dtb"])
            say("  [%d] %s, %d bytes -> %s.dts" % (i, label, len(fdt), os.path.basename(stem)))
            if r.returncode == 0:
                summarise_dts(open(stem + ".dts").read())
    open(os.path.join(outdir, "summary.txt"), "w").write("\n".join(out_lines) + "\n")
    print("\nsummary: %s" % os.path.join(outdir, "summary.txt"))


if __name__ == "__main__":
    main()
