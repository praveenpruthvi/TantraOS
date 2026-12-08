#!/usr/bin/env python3
"""Tap the screen of a QEMU started with GUI=shot (uses the QMP socket).
usage: tap.py <qmp.sock> <x> <y> [screen_w screen_h]   (pixels; default 540x1080)"""
import json, socket, sys, time
sock, x, y = sys.argv[1], float(sys.argv[2]), float(sys.argv[3])
w, h = (float(sys.argv[4]), float(sys.argv[5])) if len(sys.argv) > 5 else (540.0, 1080.0)
c = socket.socket(socket.AF_UNIX); c.connect(sock); f = c.makefile("rw")
def cmd(o):
    f.write(json.dumps(o) + "\n"); f.flush()
    while True:
        r = json.loads(f.readline())
        if "return" in r or "error" in r:
            return r
f.readline()  # greeting
cmd({"execute": "qmp_capabilities"})
ev = lambda *e: cmd({"execute": "input-send-event", "arguments": {"events": list(e)}})
ev({"type": "abs", "data": {"axis": "x", "value": int(x * 32767 / (w - 1))}},
   {"type": "abs", "data": {"axis": "y", "value": int(y * 32767 / (h - 1))}})
time.sleep(0.1)
ev({"type": "btn", "data": {"down": True, "button": "left"}}); time.sleep(0.15)
print(ev({"type": "btn", "data": {"down": False, "button": "left"}}))
