"""mp4au.py IN.mp4 OUT.au: H.264 frames as [u32 little-endian size][Annex B data]..., SPS/PPS first"""
import struct, sys
d = open(sys.argv[1], "rb").read()
def boxes(a, b):
    while a + 8 <= b:
        n, t = struct.unpack(">I4s", d[a:a+8]); h = 8
        if n == 1: n = struct.unpack(">Q", d[a+8:a+16])[0]; h = 16
        if n == 0: n = b - a
        yield t.decode("latin1"), a + h, a + n
        a += n
def find(a, b, *path):
    for t, s, e in boxes(a, b):
        if t == path[0]:
            r = (s, e) if len(path) == 1 else find(s, e, *path[1:])
            if r: return r
for t, s, e in boxes(*find(0, len(d), "moov")):
    if t == "trak" and (stbl := find(s, e, "mdia", "minf", "stbl")) and b"avc1" in d[slice(*find(*stbl, "stsd"))]: break
else: sys.exit("no H.264 track")
s, e = find(*stbl, "stsd"); i = d.index(b"avc1", s); w, h = struct.unpack(">HH", d[i+28:i+32])
c = d.index(b"avcC", s) + 4; ls = (d[c+4] & 3) + 1; p = c + 5; head = b""
for mask in (31, 255):
    n = d[p] & mask; p += 1
    for _ in range(n):
        l = struct.unpack(">H", d[p:p+2])[0]; head += b"\0\0\0\1" + d[p+2:p+2+l]; p += 2 + l
s, e = find(*stbl, "stsz"); fixed, n = struct.unpack(">II", d[s+4:s+12])
sizes = [fixed] * n if fixed else struct.unpack(">%dI" % n, d[s+12:s+12+4*n])
s, e = find(*stbl, "stco"); n, = struct.unpack(">I", d[s+4:s+8]); off = struct.unpack(">%dI" % n, d[s+8:s+8+4*n])
s, e = find(*stbl, "stsc"); n, = struct.unpack(">I", d[s+4:s+8]); sc = [struct.unpack(">III", d[s+8+12*k:s+20+12*k]) for k in range(n)]
out = [head]; k = 0
for ci, o in enumerate(off, 1):
    per = [x[1] for x in sc if x[0] <= ci][-1]
    for _ in range(per):
        a = o; end = o + sizes[k]; au = b""
        while a < end:
            l = int.from_bytes(d[a:a+ls], "big"); au += b"\0\0\0\1" + d[a+ls:a+ls+l]; a += ls + l
        out.append(au); o = end; k += 1
open(sys.argv[2], "wb").write(b"".join(struct.pack("<I", len(x)) + x for x in out))
print(w, h, "frames", k, "biggest", max(map(len, out)), "profile/level", head[5], head[7])
