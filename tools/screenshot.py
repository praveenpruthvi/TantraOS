#!/usr/bin/env python3
"""Take a screenshot from a QEMU started with GUI=shot. usage: screenshot.py <mon.sock> <out.png>"""
import socket, sys, time, zlib, struct, os, tempfile
sock, out = sys.argv[1], sys.argv[2]
ppm = os.path.join(os.path.dirname(os.path.abspath(out)), "shot.ppm")
qppm = ppm.replace(os.getcwd(), "/work", 1) if os.environ.get("IN_DOCKER_WORK") else ppm  # path as QEMU sees it
c = socket.socket(socket.AF_UNIX); c.connect(sock); time.sleep(0.5); c.recv(65536)
c.send(f"screendump {qppm}\n".encode()); time.sleep(1.5); c.close()
d = open(ppm, "rb").read()
parts = d.split(None, 4); w, h = int(parts[1]), int(parts[2]); px = d[len(d) - w*h*3:]
raw = b"".join(b"\0" + px[y*w*3:(y+1)*w*3] for y in range(h))
chunk = lambda t, b: struct.pack(">I", len(b)) + t + b + struct.pack(">I", zlib.crc32(t + b))
open(out, "wb").write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))
print("saved", out, w, h)
