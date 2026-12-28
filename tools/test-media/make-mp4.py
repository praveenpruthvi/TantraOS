#!/usr/bin/env python3
"""Writes clip-h264.mp4: 3 s of H.264 with a silent AAC track, without an encoder.

Every picture is made of I_PCM macroblocks (raw pixels), which any H.264
decoder must play. A bright bar moves over a dark picture.
"""
import os
import struct

MB, FPS, SECONDS, RATE = 4, 10, 3, 44100     # 4x4 macroblocks = 64x64 pixels
AAC_SILENCE = bytes.fromhex("00c800802380")  # one AAC-LC mono frame, 1024 samples


class Bits:
    def __init__(self):
        self.s = ""

    def u(self, v, n):
        self.s += format(v, "0%db" % n)

    def ue(self, v):
        b = format(v + 1, "b")
        self.s += "0" * (len(b) - 1) + b

    def align(self):
        self.s += "0" * (-len(self.s) % 8)

    def raw(self, data):
        self.s += "".join(format(b, "08b") for b in data)

    def end(self):
        self.s += "1"
        self.align()
        return int(self.s, 2).to_bytes(len(self.s) // 8, "big")


def nal(head, rbsp):
    """Escapes 00 00 0x sequences."""
    out, zeros = bytearray([head]), 0
    for b in rbsp:
        if zeros >= 2 and b <= 3:
            out.append(3)
            zeros = 0
        out.append(b)
        zeros = zeros + 1 if b == 0 else 0
    return bytes(out)


def sps():
    b = Bits()
    for v in (66, 0xC0, 30):                 # constrained baseline, level 3.0
        b.u(v, 8)
    for v in (0, 0, 2, 1):                   # ids, frame_num bits, picture order type, references
        b.ue(v)
    b.u(0, 1)
    b.ue(MB - 1)
    b.ue(MB - 1)
    for v in (1, 1, 0, 0):                   # frames only, direct 8x8, no cropping, no VUI
        b.u(v, 1)
    return nal(0x67, b.end())


def pps():
    b = Bits()
    b.ue(0), b.ue(0), b.u(0, 2)
    b.ue(0), b.ue(0), b.ue(0), b.u(0, 3)
    b.ue(0), b.ue(0), b.ue(0), b.u(0b100, 3)  # the slice says how to deblock
    return nal(0x68, b.end())


def picture(n):
    b = Bits()
    b.ue(0), b.ue(7), b.ue(0), b.u(0, 4), b.ue(n % 2), b.u(0, 2), b.ue(0), b.ue(1)
    bar = n * 2 % (MB * 16)
    for my in range(MB):
        for mx in range(MB):
            b.ue(25)                         # I_PCM
            b.align()
            row = bytes(220 if bar <= mx * 16 + x < bar + 16 else 60 for x in range(16))
            b.raw(row * 16 + bytes([128] * 128))
    return nal(0x65, b.end())


def box(kind, *parts):
    data = b"".join(parts)
    return struct.pack(">I", 8 + len(data)) + kind + data


def full(kind, *parts, flags=0):
    return box(kind, struct.pack(">I", flags), *parts)


def u32(*v):
    return struct.pack(">%dI" % len(v), *v)


MATRIX = u32(0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000)


def track(tid, handler, header, entry, scale, sizes, step, chunks, per_chunk):
    """chunks: file offsets; per_chunk: samples in each."""
    length = len(sizes) * step
    video = handler == b"vide"
    side = MB * 16 << 16 if video else 0
    stsc, last = [], None
    for i, n in enumerate(per_chunk):
        if n != last:
            stsc += [i + 1, n, 1]
            last = n
    return box(b"trak",
               full(b"tkhd", u32(0, 0, tid, 0, length * 1000 // scale, 0, 0, 0, 0 if video else 0x01000000),
                    MATRIX, u32(side, side), flags=3),
               box(b"mdia", full(b"mdhd", u32(0, 0, scale, length), struct.pack(">HH", 0x55C4, 0)),
                   full(b"hdlr", u32(0), handler, u32(0, 0, 0), b"\0"),
                   box(b"minf", header, box(b"dinf", full(b"dref", u32(1), full(b"url ", flags=1))),
                       box(b"stbl", full(b"stsd", u32(1), entry), full(b"stts", u32(1, len(sizes), step)),
                           full(b"stsc", u32(len(stsc) // 3, *stsc)), full(b"stsz", u32(0, len(sizes), *sizes)),
                           full(b"stco", u32(len(chunks), *chunks))))))


def main():
    s, p = sps(), pps()
    pictures = [struct.pack(">I", len(d)) + d for d in map(picture, range(FPS * SECONDS))]
    sounds = [AAC_SILENCE] * (RATE * SECONDS // 1024)
    avcc = box(b"avcC", bytes([1]), s[1:4], bytes([0xFF, 0xE1]), struct.pack(">H", len(s)), s,
               bytes([1]), struct.pack(">H", len(p)), p)
    avc1 = box(b"avc1", bytes(6), struct.pack(">H", 1), bytes(16), struct.pack(">HH", MB * 16, MB * 16),
               u32(0x480000, 0x480000, 0), struct.pack(">H", 1), bytes(32), struct.pack(">Hh", 24, -1), avcc)
    asc = bytes.fromhex("1208")              # AAC-LC, 44.1 kHz, mono
    dsi = bytes([5, len(asc)]) + asc
    dcd = bytes([4, 13 + len(dsi), 0x40, 0x15]) + bytes(3) + u32(64000, 64000) + dsi
    es = bytes([3, 3 + len(dcd) + 3, 0, 1, 0]) + dcd + bytes([6, 1, 2])
    mp4a = box(b"mp4a", bytes(6), struct.pack(">H", 1), bytes(8), struct.pack(">HHHH", 1, 16, 0, 0),
               u32(RATE << 16), full(b"esds", es))

    # half a second of pictures, then of sound, and so on
    groups = SECONDS * 2
    cut = lambda items: [items[len(items) * i // groups:len(items) * (i + 1) // groups] for i in range(groups)]
    vg, ag = cut(pictures), cut(sounds)
    ftyp = box(b"ftyp", b"isom", u32(512), b"isomiso2avc1mp41")

    def moov(base):
        vo, ao, at = [], [], base
        for v, a in zip(vg, ag):
            vo.append(at)
            at += sum(map(len, v))
            ao.append(at)
            at += sum(map(len, a))
        return box(b"moov", full(b"mvhd", u32(0, 0, 1000, SECONDS * 1000, 0x10000, 0x01000000, 0, 0), MATRIX,
                                 bytes(24), u32(3)),
                   track(1, b"vide", full(b"vmhd", bytes(8), flags=1), avc1, FPS * 100, list(map(len, pictures)), 100,
                         vo, list(map(len, vg))),
                   track(2, b"soun", full(b"smhd", bytes(4)), mp4a, RATE, list(map(len, sounds)), 1024,
                         ao, list(map(len, ag))))

    head = moov(0)
    data = b"".join(b"".join(v) + b"".join(a) for v, a in zip(vg, ag))
    with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "clip-h264.mp4"), "wb") as f:
        f.write(ftyp + moov(len(ftyp) + len(head) + 8) + box(b"mdat", data))


if __name__ == "__main__":
    main()
