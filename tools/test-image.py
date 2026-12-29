#!/usr/bin/env python3
"""TantraOS image tests: boots out/images/tantraos-disk.img headless in QEMU and checks it.

Boot suite (serial console): system reached 'running', no failed units, /data is
F2FS and fills the disk, zram swap on, idle memory within budget, A/B slot confirmed.
UI suite (screenshots + QMP input): home screen drawn, a "coming soon" toast,
Terminal opens and closing it returns home.

Update suite (its own VM): U-Boot boots the slot RAUC names, an update installs
into the other slot and is confirmed after the restart, a tampered bundle is
refused, and a broken update falls back to the old slot by itself.

usage: tools/test-image.py [--size 64|128] [--only boot|ui|update|dev|web] [--keep]
Normally run through `make test` (inside the build container, which has QEMU).
Results go to out/test-results/: serial.log, *.png, summary.txt. Exit 0 = all passed.
"""
import argparse
import array
import base64
import functools
import hashlib
import http.server
import json
import math
import os
import re
import select
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RESULTS = os.path.join(ROOT, "out", "test-results")
ROOT_PW = os.environ.get("TANTRAOS_ROOT_PW", "tantraos")
SCREEN_W, SCREEN_H = 540, 1080

# Home screen geometry (tantraos-home lays out on a 360 dp canvas; 540 px wide = 1.5 px/dp)
# Size limits (M4): kernel Image and the erofs root must fit their partitions with headroom
KERNEL_MAX_MB = 15
ROOTFS_MAX_MB = 768   # rootfs_a/b partition size
BOOT_TIME_MAX_S = 30  # systemd-analyze "userspace" time under QEMU TCG emulation

TAP_CALENDAR = (83, 484)
TAP_GALLERY = (207, 484)
TAP_MUSIC = (332, 484)
TAP_WEATHER = (207, 631)
TAP_STORE = (332, 631)          # still a "coming soon" placeholder (the first one)
TAP_BROWSER = (333, 931)        # dock: Phone, Messages, Browser, Camera (above the navigation bar)
WEATHER_APP_ID = "org.tantraos.apps.Weather"
MUSIC_APP_ID = "org.tantraos.apps.Music"
BROWSER_APP_ID = "org.tantraos.apps.Browser"
TAP_CALCULATOR = (456, 484)
TAP_NOTES = (83, 631)
NOTES_APP_ID = "org.tantraos.apps.Notes"
CALENDAR_APP_ID = "org.tantraos.apps.Calendar"
GALLERY_APP_ID = "org.tantraos.apps.Gallery"
CALCULATOR_APP_ID = "org.gnome.Calculator"
NOTES_ROW1_TITLE = (34, 108, 134, 128)  # Notes list: the first note's title
HEADER_END = (517, 64)             # an app's header bar: the button at the right end (+)
HEADER_BACK = (25, 64)             # and the back button at the left
GALLERY_CELL1 = (67, 155)          # first grid cell (4 columns at 540 px)
GALLERY_VIEW = (200, 500, 340, 600)  # middle of the picture viewer
CALC_KEYS = {"7": (61, 901), "6": (269, 949), "x": (373, 949), "=": (478, 1021)}
CALC_RESULT = (480, 724, 524, 746)  # the history row: "7×6 = 42", the result at its right end
TAP_TERMINAL = (332, 337)
TAP_SETTINGS = (83, 337)
TAP_FILES = (207, 337)
TAP_CLOCK = (456, 337)
SETTINGS_APP_ID = "org.tantraos.apps.Settings"
CLOCK_APP_ID = "org.tantraos.apps.Clock"
FILES_APP_ID = "org.tantraos.apps.Files"
# Inside the apps (px; GTK draws at 1 px per px on this 540 px wide screen)
SET_WIFI_SWITCH = (475, 179)
SET_DND_KNOB = (452, 621, 462, 633)  # left part of the do-not-disturb switch track
SET_WIFI_ROW = (120, 179)            # the Wi-Fi row away from its switch: opens the networks page
SET_WIFI_FIRST = (200, 200)          # the first network on the Wi-Fi page
SET_WIFI_ADDRESS = (30, 200, 510, 600)  # the address rows of the connected network's page
SET_WIFI_KNOB = (452, 173, 462, 185)  # left part of the main page's Wi-Fi switch track
SET_VPN_ROW = (120, 399)             # Connections > VPN
SET_VPN_FIRST_SWITCH = (475, 196)    # the first VPN's switch on the VPN page
VPN = "busctl --system %s org.tantraos.Settings /org/tantraos/Settings org.tantraos.Vpn1 %s"
WIFI_AP_SSID, WIFI_AP_PASS = "TantraOS-Test", "tantraos-test-1"   # a test network, made in the VM
IWD = "busctl --system %s net.connman.iwd %s"
CLOCK_TAB_STOPWATCH = (270, 985)     # view switcher bar: Clock 167 | Stopwatch 270 | Timer 372
CLOCK_TAB_TIMER = (372, 985)
CLOCK_SW_START = (348, 256)          # Start/Pause; Lap/Reset is at (190, 256)
CLOCK_SW_DIGITS = (150, 145, 390, 200)
FILES_NEW_FOLDER = (517, 65)
APP_PSS_MAX_MB = 60  # per GTK 4 + libadwaita app (D2 spike: plain GTK 4 page 37 MB)
# The Browser's own process maps WebKitGTK (about 70 MB, used by no other app);
# its web processes are measured on their own in browser_checks.
APP_PSS_MAX = {"Browser": 160}
TOAST_BOX = (130, 748, 410, 793)     # where the "coming soon" pill is drawn (above the dock)
WALLPAPER_BOX = (20, 740, 520, 760)  # empty wallpaper strip between grid and dock
# App switcher (tantraos-home, 1.5 px per dp at 540x1080): first card is
# 15..173 dp wide, 88..256 dp high; its close button is at (151, 110) dp.
SW_CARD_BLANK = (40, 350, 240, 370)  # plain white part of the first card, below its text
SW_CARD_TAP = (90, 300)
SW_CARD_CLOSE = (226, 165)
SW_CLEAR_ALL = (270, 942)            # "Clear all" button (above the navigation bar)
TERMINAL_APP_ID = "org.freedesktop.weston.wayland-terminal"
# Lock screen PIN pad keys (dp centres x 84/180/276, y 350 + 80 per row) in px
PAD = {"1": (126, 525), "2": (270, 525), "3": (414, 525), "4": (126, 645), "5": (270, 645),
       "6": (414, 645), "7": (126, 765), "8": (270, 765), "9": (414, 765), "B": (126, 885),
       "0": (270, 885), "OK": (414, 885)}
TEST_PIN = "1234"
# Notifications (dp x 1.5): banner card 12..348 x 36..112, list cards from y 264, 76 high
BANNER_BLANK = (60, 58, 480, 68)     # top strip of the banner card
SHADE_CARD_BLANK = (60, 399, 480, 409)
SHADE_CARD_TAP = (270, 453)
SHADE_CLEAR_ALL = (270, 984)          # the panel's "Clear all" (the panel covers the navigation bar)
SHADE_CLOSE_TAP = (500, 1000)        # empty panel background, right of "Clear all"
SHADE_BG = (20, 900, 520, 920)       # list background below the cards
# Quick settings (top of the pull-down panel): 3 x 2 tiles from (12, 40) dp,
# 106.7 x 56 dp with 8 dp gaps, in the order below; brightness slider 12..348 x 172..212 dp.
QS_TILES = ["WiFi", "MobileData", "Bluetooth", "FlightMode", "RotationLock", "DoNotDisturb"]
QS_SLIDER = (18, 522, 288)           # x from, x to, y centre (px)
SETTINGS = "busctl --system %s org.tantraos.Settings /org/tantraos/Settings org.tantraos.QuickSettings1 %s"


def qs_tile(name):
    """(tap point, blank box in the tile's top-right corner) in px."""
    i = QS_TILES.index(name)
    x0, y0 = (12 + (i % 3) * (106.667 + 8)) * 1.5, (40 + (i // 3) * 64) * 1.5
    return ((int(x0 + 80), int(y0 + 42)),
            (int(x0 + 105), int(y0 + 9), int(x0 + 150), int(y0 + 30)))


def tile_on(img, name):
    r, g, b = img.mean(qs_tile(name)[1])
    return b > 180 and b - r > 100      # accent blue; off tiles are dark grey


LOCK_CARD_BOX = (40, 466, 500, 474)  # first notification on the lock screen
BUS = "unix:path=/run/tantraos-bus/bus"
LIST_CALL = ("busctl --address=%s call org.freedesktop.Notifications /org/tantraos/Notifications "
             "org.tantraos.NotificationList1 List" % BUS)
STATUS_BAR_H = 42                    # 28 dp status bar at 1.5 px per dp
NAV_BAR_H = 72                       # 48 dp navigation bar (Back, Home, Recent apps)
STATUS_TIME_BOX = (27, 12, 90, 33)   # clock text in the status bar
TERMINAL_BOX = (0, 60, 540, 600)     # top of an app, clear of the on-screen keyboard


class VM:
    """A TantraOS QEMU instance driven through serial (stdio), HMP and QMP sockets."""

    def __init__(self, size, run_dir, log_path, ram=2048):
        self.size, self.run_dir, self.ram = size, run_dir, ram
        self.log = open(log_path, "wb")
        self.buf = b""
        self.proc = None

    def start(self, prepare=None):
        shutil.rmtree(self.run_dir, ignore_errors=True)  # fresh disk and slot state
        os.makedirs(self.run_dir)
        if prepare:  # e.g. a modified disk.img (run-qemu.sh copies the image only if there is none)
            prepare(self.run_dir)
        env = dict(os.environ, GUI="shot", RUN_DIR=self.run_dir, RAM=str(self.ram))
        env.pop("VNC", None)
        self.proc = subprocess.Popen([os.path.join(ROOT, "tools", "run-qemu.sh"), str(self.size)],
                                     stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.STDOUT, env=env)
        os.set_blocking(self.proc.stdout.fileno(), False)

    def stop(self):
        if self.proc and self.proc.poll() is None:
            try:
                self.qmp("quit")
            except OSError:
                pass
            try:
                self.proc.wait(10)
            except subprocess.TimeoutExpired:
                self.proc.kill()
        self.log.close()

    # ---- serial console ----
    def _pump(self, timeout):
        r, _, _ = select.select([self.proc.stdout], [], [], timeout)
        if r:
            data = self.proc.stdout.read() or b""
            self.log.write(data)
            self.log.flush()
            self.buf += data
            if not data and self.proc.poll() is not None:
                raise RuntimeError("QEMU exited (code %s)" % self.proc.returncode)

    def expect(self, pattern, timeout):
        """Wait for regex `pattern` (bytes) in console output after the last match."""
        rx = re.compile(pattern)
        end = time.time() + timeout
        while True:
            m = rx.search(self.buf)
            if m:
                self.buf = self.buf[m.end():]
                return m
            if time.time() > end:
                raise TimeoutError("timed out waiting for %r" % pattern)
            self._pump(min(1.0, max(0.0, end - time.time())))

    def send(self, text):
        self.proc.stdin.write(text.encode())
        self.proc.stdin.flush()

    def login(self, timeout=300):
        self.expect(rb"login: ", timeout)
        time.sleep(1)  # getty prints its prompt before it is ready for input
        self.send("root\n")
        self.expect(rb"Password: ", 30)
        self.send(ROOT_PW + "\n")
        m = self.expect(rb"# |Login incorrect", 30)
        if m.group(0) != b"# ":
            raise RuntimeError("login failed for root (wrong TANTRAOS_ROOT_PW?)")
        # no echo (keeps output parsing simple), no kernel messages on the console
        self.send("stty -echo; dmesg -n 1; export SYSTEMD_PAGER=cat PAGER=cat SYSTEMD_COLORS=0\n")
        time.sleep(1)
        self.buf = b""

    def run(self, cmd, timeout=60):
        """Run a shell command on the console; returns (exit_code, output)."""
        tag = "T%d" % int(time.time() * 1000)
        self.send('echo "%s"B; %s; echo "%s"E $?\n' % (tag, cmd, tag))
        self.expect(re.escape(tag.encode()) + rb"B\r?\n", timeout)
        m = self.expect(rb"(?s)(.*?)" + re.escape(tag.encode()) + rb"E (\d+)\r?\n", timeout)  # the whole number
        out = m.group(1).decode(errors="replace").replace("\r", "").strip()
        return int(m.group(2)), out

    # ---- QMP / HMP ----
    def qmp(self, command, arguments=None):
        s = socket.socket(socket.AF_UNIX)
        s.connect(os.path.join(self.run_dir, "qmp.sock"))
        f = s.makefile("rw")
        f.readline()  # greeting

        def call(cmd, args=None):
            msg = {"execute": cmd}
            if args:
                msg["arguments"] = args
            f.write(json.dumps(msg) + "\n")
            f.flush()
            while True:
                line = f.readline()
                if not line:
                    return None
                r = json.loads(line)
                if "return" in r or "error" in r:
                    return r

        call("qmp_capabilities")
        r = call(command, arguments)
        s.close()
        if r and "error" in r:
            raise RuntimeError("QMP %s: %s" % (command, r["error"]))
        return r

    def screenshot(self, png_path):
        ppm = os.path.join(self.run_dir, "shot.ppm")
        if os.path.exists(ppm):
            os.remove(ppm)
        self.qmp("screendump", {"filename": ppm})
        for _ in range(50):
            if os.path.exists(ppm) and os.path.getsize(ppm) > 0:
                break
            time.sleep(0.1)
        img = Image.from_ppm(open(ppm, "rb").read())
        img.save_png(png_path)
        return img

    def tap(self, x, y):
        ev = lambda *e: self.qmp("input-send-event", {"events": list(e)})
        ev({"type": "abs", "data": {"axis": "x", "value": int(x * 32767 / (SCREEN_W - 1))}},
           {"type": "abs", "data": {"axis": "y", "value": int(y * 32767 / (SCREEN_H - 1))}})
        time.sleep(0.1)
        ev({"type": "btn", "data": {"down": True, "button": "left"}})
        time.sleep(0.15)
        ev({"type": "btn", "data": {"down": False, "button": "left"}})

    def wheel(self, x, y, clicks):
        """Scroll with the pointer at (x, y): clicks > 0 goes down the page."""
        ev = lambda *e: self.qmp("input-send-event", {"events": list(e)})
        ev(*self._abs(x, y))
        button = "wheel-down" if clicks > 0 else "wheel-up"
        for _ in range(abs(clicks)):
            for down in (True, False):
                ev({"type": "btn", "data": {"down": down, "button": button}})
            time.sleep(0.05)

    def _abs(self, x, y):
        return [{"type": "abs", "data": {"axis": "x", "value": int(x * 32767 / (SCREEN_W - 1))}},
                {"type": "abs", "data": {"axis": "y", "value": int(y * 32767 / (SCREEN_H - 1))}}]

    def drag(self, x0, y0, x1, y1, steps=12, hold=0.0):
        """Press at (x0, y0), drag to (x1, y1), wait `hold` seconds, release (mouse/tablet)."""
        ev = lambda e: self.qmp("input-send-event", {"events": e})
        ev(self._abs(x0, y0))
        time.sleep(0.1)
        ev([{"type": "btn", "data": {"down": True, "button": "left"}}])
        for i in range(1, steps + 1):
            time.sleep(0.03)
            ev(self._abs(x0 + (x1 - x0) * i / steps, y0 + (y1 - y0) * i / steps))
        if hold:
            time.sleep(hold)
        ev([{"type": "btn", "data": {"down": False, "button": "left"}}])

    def swipe(self, x, y0, y1, steps=12, hold=0.0):
        """Vertical drag at x; swipe-up-and-hold when `hold` is long enough."""
        self.drag(x, y0, x, y1, steps, hold)

    def chord(self, *qcodes):
        """Press keys together, e.g. chord("meta_l", "h")."""
        self.qmp("send-key", {"keys": [{"type": "qcode", "data": k} for k in qcodes]})

    def type_keys(self, text):
        names = {" ": "spc", "\n": "ret", "-": "minus", ".": "dot", "/": "slash", ":": "semicolon",
                 "?": "slash", "=": "equal"}
        for ch in text:
            keys = [names.get(ch, ch.lower())]
            if ch.isupper() or ch in ":?":
                keys.insert(0, "shift")
            self.qmp("send-key", {"keys": [{"type": "qcode", "data": k} for k in keys]})
            time.sleep(0.08)


class Image:
    """Minimal RGB image: parse QEMU's PPM, write PNG, average colours of regions."""

    def __init__(self, w, h, px):
        self.w, self.h, self.px = w, h, px

    @classmethod
    def from_ppm(cls, data):
        parts = data.split(None, 4)
        w, h = int(parts[1]), int(parts[2])
        return cls(w, h, data[len(data) - w * h * 3:])

    def save_png(self, path):
        raw = b"".join(b"\0" + self.px[y * self.w * 3:(y + 1) * self.w * 3] for y in range(self.h))
        chunk = lambda t, b: struct.pack(">I", len(b)) + t + b + struct.pack(">I", zlib.crc32(t + b))
        with open(path, "wb") as f:
            f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", self.w, self.h, 8, 2, 0, 0, 0))
                    + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))

    def mean(self, box=None):
        x0, y0, x1, y1 = box or (0, 0, self.w, self.h)
        tot, n = [0, 0, 0], 0
        for y in range(y0, y1, 2):
            row = y * self.w * 3
            for x in range(x0, x1, 2):
                i = row + x * 3
                tot[0] += self.px[i]; tot[1] += self.px[i + 1]; tot[2] += self.px[i + 2]
                n += 1
        return tuple(t / n for t in tot)

    def brightness(self, box=None):
        return sum(self.mean(box)) / 3

    def count(self, box, pred):
        """How many pixels in box (every second one, like mean) satisfy pred(r, g, b)."""
        x0, y0, x1, y1 = box
        n = 0
        for y in range(y0, y1, 2):
            row = y * self.w * 3
            for x in range(x0, x1, 2):
                i = row + x * 3
                n += pred(self.px[i], self.px[i + 1], self.px[i + 2])
        return n


class Results:
    def __init__(self):
        self.rows = []

    def check(self, name, ok, detail=""):
        self.rows.append((name, bool(ok), detail))
        print("%s  %-34s %s" % ("PASS" if ok else "FAIL", name, detail), flush=True)
        return ok

    @property
    def failed(self):
        return [r for r in self.rows if not r[1]]

    def write(self, path, header):
        with open(path, "w") as f:
            f.write(header + "\n\n")
            for name, ok, detail in self.rows:
                f.write("%s  %-34s %s\n" % ("PASS" if ok else "FAIL", name, detail))
            f.write("\n%d passed, %d failed\n" % (len(self.rows) - len(self.failed), len(self.failed)))


def image_suite(res):
    img = os.path.join(ROOT, "out", "images")
    k = os.path.getsize(os.path.join(img, "Image")) / 2**20
    r = os.path.getsize(os.path.join(img, "rootfs.erofs")) / 2**20
    res.check("kernel Image size", k <= KERNEL_MAX_MB, "%.1f MB (limit %d)" % (k, KERNEL_MAX_MB))
    res.check("rootfs size", r <= ROOTFS_MAX_MB, "%.1f MB (limit %d)" % (r, ROOTFS_MAX_MB))

    # M3.1: a release build locks root and starts no console login (checked on a copy)
    import tempfile
    with tempfile.TemporaryDirectory() as t:
        os.makedirs(os.path.join(t, "etc"))
        shutil.copy(os.path.join(ROOT, "out", "target", "etc", "shadow"), os.path.join(t, "etc", "shadow"))
        p = subprocess.run([os.path.join(ROOT, "buildroot", "board", "common-release-lockdown.sh"), t],
                           capture_output=True, text=True)
        root = open(os.path.join(t, "etc", "shadow")).readline().split(":")
        masked = all(os.path.realpath(os.path.join(t, "etc", "systemd", "system", u)) == "/dev/null"
                     for u in ("getty@.service", "serial-getty@.service", "console-getty.service"))
        res.check("release build: root locked, no console login", p.returncode == 0 and root[1] == "*" and masked,
                  "root %s, gettys masked=%s" % (root[1], masked))

    # every option asked for in the kernel fragments made it into the built kernel
    import glob
    cfgs = sorted(glob.glob(os.path.join(ROOT, "out", "build", "linux-[0-9]*", ".config")))
    if cfgs:
        frags = sorted(glob.glob(os.path.join(ROOT, "kernel", "config", "*.fragment")))
        frags.append(os.path.join(ROOT, "buildroot", "board", "qemu-arm64", "linux.fragment"))
        p = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "check-kernel-config.py"), cfgs[-1]] + frags,
                           capture_output=True, text=True)
        lines = p.stdout.strip().splitlines()
        res.check("kernel fragments applied", p.returncode == 0,
                  "; ".join(l.split(": ", 1)[-1] for l in lines[:-1]) or lines[-1])


def boot_suite(vm, res, size):
    t0 = time.time()
    vm.login()
    res.check("boot to login prompt", True, "%.0f s" % (time.time() - t0))

    rc, out = vm.run("systemctl is-system-running --wait", timeout=180)
    res.check("system state is running", out.strip() == "running", out.strip())

    rc, out = vm.run("systemctl --failed --no-legend --plain --no-pager | cut -d' ' -f1")
    res.check("no failed units", rc == 0 and not out.strip(), out.replace("\n", " ") or "none")

    rc, out = vm.run("findmnt -n -o FSTYPE,SIZE -b /data")
    fs, _, sz = out.partition(" ")
    gib = int(sz.strip() or 0) / 2**30
    res.check("/data is F2FS and fills disk", fs == "f2fs" and gib > size * 0.9,
              "%s %.1f GiB on a %d GiB disk" % (fs or "?", gib, size))

    rc, out = vm.run("swapon --noheadings --show=NAME,SIZE")
    res.check("zram swap active", "zram" in out, out.strip())

    # a font for the letters of each Indian script, and emoji
    chars = {"Devanagari": "915", "Bengali": "995", "Gurmukhi": "a15", "Gujarati": "a95", "Oriya": "b15",
             "Tamil": "b95", "Telugu": "c15", "Kannada": "c95", "Malayalam": "d15", "Ol Chiki": "1c5a",
             "Meetei Mayek": "abc0"}
    rc, out = vm.run("for c in %s; do fc-match -f '%%{family}|' sans-serif:charset=$c; done; fc-match -f '%%{family}|' :lang=ur; "
                     "fc-match -f '%%{family}' emoji"
                     % " ".join(chars.values()))
    fonts = out.strip().split("|")
    bad = [n for n, f in zip(chars, fonts) if n not in f]
    res.check("fonts for the Indian scripts and emoji", len(fonts) == len(chars) + 2 and not bad
              and "Nastaliq" in fonts[-2] and "Emoji" in fonts[-1],
              "missing: %s" % ", ".join(bad) if bad else "Urdu: %s, emoji: %s" % tuple(fonts[-2:]))

    rc, out = vm.run("cat /proc/pressure/memory | head -1")
    res.check("memory pressure (PSI) available", rc == 0 and out.startswith("some"), out.strip())

    rc, out = vm.run("sleep 10; tantraos-mem-budget")
    used = re.search(r"used=(\d+)MB", out)
    res.check("idle memory within budget", rc == 0, used.group(0) if used else out[:80])
    for line in out.splitlines():
        if line.startswith(("kernel:", "page cache:", "cgroups:", "  ")):
            print("      " + line.strip())

    # M3.2: the root filesystem is the slot's partition behind dm-verity
    # (/proc/mounts calls the root /dev/root, so compare device numbers)
    rc, out = vm.run("awk '$5 == \"/\" { print $3 }' /proc/self/mountinfo; cat /sys/block/dm-0/dm/name; "
                     "cat /sys/block/dm-0/dev; (cd /sys/block/dm-0/slaves && echo *); "
                     "grep -o 'verity 1 [^ ]*' /proc/cmdline")
    parts = out.split()
    res.check("root filesystem verified (dm-verity)",
              len(parts) >= 5 and parts[0] == parts[2] and parts[1] == "vroot" and parts[3] in ("vda3", "vda4"),
              " ".join(parts))

    # M3.3: encrypted user data, locked until the first unlock
    storage_suite(vm, res)
    # M3.6: kernel hardening, firewall, release contents
    hardening_suite(vm, res)
    # M3.1: the session runs as the phone's user
    user_suite(vm, res)
    # M3.4: apps run in a sandbox
    sandbox_suite(vm, res)

    # Memory profile: settings scaled to this RAM, applied everywhere they belong
    rc, out = vm.run("/usr/lib/systemd/system-generators/tantraos-memory-generator --print")
    prof = dict(l.split("=", 1) for l in out.split() if "=" in l)
    rc, got = vm.run("systemctl show -p MemoryLow --value system.slice; "
                     "systemctl show -p MemoryMin,MemoryLow --value tantraos-shell; "
                     "systemctl show -p Environment --value tantraos-shell; "
                     "systemctl show -p Environment --value tantraos-lmkd; "
                     "echo $(( $(cat /sys/block/zram0/disksize) >> 20 ))")
    try:
        mb = lambda v: int(v) >> 20
        g = got.split("\n")
        zram_want = min(int(prof["RAM_MB"]) * int(prof["ZRAM_PCT"]) // 100, int(prof["ZRAM_MAX_MB"]))
        ok = (mb(g[0]) == int(prof["SYSTEM_LOW_MB"]) and mb(g[1]) == int(prof["SHELL_MIN_MB"])
              and mb(g[2]) == int(prof["SHELL_LOW_MB"])
              and "TANTRAOS_BACKGROUND_SLOTS=%s" % prof["BACKGROUND_SLOTS"] in g[3]
              and "TANTRAOS_LMKD_LOW_PCT=%s" % prof["LMKD_LOW_PCT"] in g[4]
              and abs(int(g[5]) - zram_want) <= 1)
    except (KeyError, ValueError, IndexError):
        ok = False
    res.check("memory profile matches the RAM", ok,
              "class %s for %s MB: %s background apps, system.slice %s MB, zram %s MB"
              % (prof.get("CLASS"), prof.get("RAM_MB"), prof.get("BACKGROUND_SLOTS"),
                 prof.get("SYSTEM_LOW_MB"), got.split("\n")[-1] if got else "?"))

    rc, out = vm.run("systemctl show -p Result --value tantraos-boot-ok; tantraos-slot status | tr '\\n' ' '")
    res.check("A/B slot confirmed good", "success" in out and "ok_a=1" in out, " ".join(out.split()))

    rc, out = vm.run("systemctl is-active tantraos-shell")
    res.check("shell service active", out.strip() == "active", out.strip())

    # Reboot: logs and machine-id must survive, and boot time is measured on a normal
    # (not first) boot, without the one-time /data formatting.
    rc, mid1 = vm.run("cat /etc/machine-id")
    vm.send("systemctl reboot\n")
    vm.login()
    rc, mid2 = vm.run("cat /etc/machine-id")
    res.check("machine-id stable across reboot", mid1.strip() == mid2.strip() and len(mid2.strip()) == 32, mid2.strip())
    st = storage_status(vm)
    res.check("user data locked again after reboot", st == "locked", "storage %s" % st)
    rc, out = vm.run("journalctl -b -1 -q --no-pager -n 1 -o cat")
    res.check("previous boot's logs readable", rc == 0 and bool(out.strip()), out.strip()[:60] or "no entries")
    rc, out = vm.run("findmnt -n -o SOURCE,FSTYPE /var/log; du -sh /var/log/journal | cut -f1")
    res.check("journal persisted on /data", "[/system/log]" in out, " ".join(out.split()))

    # Kernel time from the kernel log (systemd-analyze's "kernel" figure is wrong after a
    # QEMU reboot: the virtual timer is not reset); userspace time from systemd.
    rc, out = vm.run("systemctl is-system-running --wait; dmesg | grep 'Run /sbin/init' | tail -1; "
                     "systemd-analyze time | head -1", timeout=180)
    k = re.search(r"\[\s*([\d.]+)\] Run /sbin/init", out)
    u = re.search(r"\+ (?:(\d+)min )?([\d.]+)(m?s) \(userspace\)", out)
    ksecs = float(k.group(1)) if k else float("nan")
    usecs = ((int(u.group(1) or 0) * 60 + float(u.group(2)) / (1000 if u.group(3) == "ms" else 1))
             if u else 1e9)
    res.check("userspace boot time", usecs <= BOOT_TIME_MAX_S,
              "kernel %.2fs to init, userspace %.1fs (QEMU TCG emulation)" % (ksecs, usecs))
    rc, out = vm.run("systemd-analyze blame --no-pager | head -10")
    with open(os.path.join(RESULTS, "boot-blame.txt"), "w") as f:
        f.write(out + "\n")


def lock_state(vm):
    """'locked' or 'unlocked' from tantraos-shell's log, '' if not logged yet."""
    rc, out = vm.run("grep -hoE 'tantraos-shell: (locked|unlocked)' /run/tantraos/weston.log | tail -n 1")
    return out.strip().split(": ")[-1] if rc == 0 and out.strip() else ""


def screen_state(vm):
    """'on' or 'off' from the shell's last screen line in weston.log ('on' before any)."""
    rc, out = vm.run("grep -hoE 'tantraos-shell: screen (on|off)' /run/tantraos/weston.log | tail -n 1")
    return "off" if out.strip().endswith("off") else "on"


def wait_for(fn, timeout=30, step=0.5):
    end = time.time() + timeout
    while True:
        v = fn()
        if v or time.time() > end:
            return v
        time.sleep(step)


def ui_suite(vm, res):
    # The phone starts locked: wait for the lock screen to be drawn.
    locked = False
    for _ in range(60):
        img = vm.screenshot(os.path.join(RESULTS, "00-lock.png"))
        if img.brightness(WALLPAPER_BOX) > 25 and lock_state(vm) == "locked":
            locked = True
            break
        time.sleep(2)
    res.check("starts locked", locked, "shell state %r" % lock_state(vm))
    vm.lock_card_baseline = img.brightness(LOCK_CARD_BOX)  # lock screen with no notifications

    # Nothing behind the lock screen can be reached.
    vm.tap(*TAP_TERMINAL)
    vm.chord("meta_l", "h")
    vm.chord("alt", "tab")
    time.sleep(2)
    vm.screenshot(os.path.join(RESULTS, "00-lock-after-input.png"))
    res.check("apps unreachable while locked", not terminal_pids(vm) and lock_state(vm) == "locked",
              "terminal pids=%s, state %r" % (terminal_pids(vm), lock_state(vm)))

    # No PIN set: swipe up unlocks.
    vm.swipe(SCREEN_W / 2, 900, 400)
    ok = wait_for(lambda: lock_state(vm) == "unlocked", 15)
    res.check("swipe up unlocks (no PIN)", ok, "state %r" % lock_state(vm))
    st = storage_status(vm)
    res.check("swipe unlock opens the user data", st == "unlocked", "storage %s" % st)
    time.sleep(1.5)  # let the compositor repaint without the lock screen

    # The home screen draws once weston is up; wait until the wallpaper is visible.
    home = None
    for _ in range(60):
        img = vm.screenshot(os.path.join(RESULTS, "01-home.png"))
        if img.brightness(WALLPAPER_BOX) > 25:
            home = img
            break
        time.sleep(2)
    res.check("home screen drawn", home is not None,
              "wallpaper brightness %.0f" % (home or img).brightness(WALLPAPER_BOX))
    if home is None:
        return

    before = home.brightness(TOAST_BOX)
    vm.tap(*TAP_STORE)
    time.sleep(0.8)
    img = vm.screenshot(os.path.join(RESULTS, "02-toast.png"))
    after = img.brightness(TOAST_BOX)
    res.check("app without command shows toast", after < before - 15,
              "toast area brightness %.0f -> %.0f" % (before, after))
    time.sleep(2.5)  # let the toast expire

    vm.tap(*TAP_TERMINAL)
    opened = False
    for _ in range(20):
        time.sleep(0.5)
        img = vm.screenshot(os.path.join(RESULTS, "03-terminal.png"))
        if img.brightness(TERMINAL_BOX) < 10:  # weston-terminal: black screen with a prompt
            opened = True
            break
    res.check("Terminal opens fullscreen", opened, "screen brightness %.0f" % img.brightness())

    if opened:
        time.sleep(1)
        img = vm.screenshot(os.path.join(RESULTS, "03-terminal.png"))
        res.check("status bar shown over apps", img.brightness(STATUS_TIME_BOX) > 40,
                  "clock area brightness %.0f" % img.brightness(STATUS_TIME_BOX))
        rc, out = vm.run("grep -h 'app_id=%s' /run/tantraos/weston.log | tail -n 1" % TERMINAL_APP_ID)
        m = re.search(r"size=(\d+)x(\d+) pos=(-?\d+),(-?\d+)", out)
        want = (SCREEN_W, SCREEN_H - STATUS_BAR_H - NAV_BAR_H, 0, STATUS_BAR_H)
        got = tuple(int(v) for v in m.groups()) if m else None
        res.check("apps start below the status bar", got == want,
                  "%dx%d at %d,%d" % got if got else "no window line in weston.log: %r" % out.strip())
        vm.type_keys("exit\n")
        back = False
        for _ in range(20):
            time.sleep(0.5)
            img = vm.screenshot(os.path.join(RESULTS, "04-back-home.png"))
            if img.brightness(WALLPAPER_BOX) > 25:
                back = True
                break
        res.check("closing app returns home", back, "wallpaper brightness %.0f" % img.brightness(WALLPAPER_BOX))

    def wait_screen(name, pred, tries=20):
        for _ in range(tries):
            time.sleep(0.5)
            img = vm.screenshot(os.path.join(RESULTS, name))
            if pred(img):
                return True, img
        return False, img

    is_home = lambda img: img.brightness(WALLPAPER_BOX) > 25
    is_terminal = lambda img: img.brightness(TERMINAL_BOX) < 10

    # Swipe up from the bottom edge goes home; the app keeps running.
    vm.tap(*TAP_TERMINAL)
    opened, img = wait_screen("05-terminal-again.png", is_terminal)
    if opened:
        time.sleep(1)
        vm.swipe(SCREEN_W / 2, SCREEN_H - 6, SCREEN_H * 0.70)
        ok, img = wait_screen("06-swipe-home.png", is_home)
        rc, out = vm.run("pidof weston-terminal")
        res.check("swipe up from bottom goes home", ok and rc == 0,
                  "home shown, terminal still running (pid %s)" % out.strip() if ok and rc == 0
                  else "home=%s, terminal running=%s" % (ok, rc == 0))
    else:
        res.check("swipe up from bottom goes home", False, "Terminal did not open")

    # A short drag from the edge is not a swipe: stays in the app.
    vm.tap(*TAP_TERMINAL)
    opened, img = wait_screen("07-terminal-third.png", is_terminal)
    if opened:
        time.sleep(1)
        vm.swipe(SCREEN_W / 2, SCREEN_H - 6, SCREEN_H - 40, steps=4)
        time.sleep(1.5)
        img = vm.screenshot(os.path.join(RESULTS, "08-short-drag.png"))
        res.check("short edge drag stays in app", is_terminal(img), "screen brightness %.0f" % img.brightness())

        # Super+H goes home from an app
        vm.chord("meta_l", "h")
        ok, img = wait_screen("09-super-h-home.png", is_home)
        res.check("Super+H goes home", ok, "wallpaper brightness %.0f" % img.brightness(WALLPAPER_BOX))
    else:
        res.check("Super+H goes home", False, "Terminal did not open")

    switcher_suite(vm, res, wait_screen, is_home, is_terminal)
    notification_suite(vm, res, wait_screen, is_home, is_terminal)
    quick_settings_suite(vm, res, wait_screen, is_home)
    clock_format_checks(vm, res)
    battery_suite(vm, res, wait_screen, is_home)
    apps_suite(vm, res, wait_screen, is_home)
    keyboard_suite(vm, res, wait_screen, is_home, is_terminal)
    navigation_suite(vm, res, wait_screen, is_home)
    volume_suite(vm, res, wait_screen, is_home)
    power_menu_suite(vm, res, wait_screen, is_home)
    charger_ui_suite(vm, res, wait_screen, is_home)
    suspend_suite(vm, res, wait_screen, is_home)
    registry_suite(vm, res, wait_screen, is_home)
    packages_suite(vm, res, wait_screen, is_home)
    permission_suite(vm, res, wait_screen, is_home)
    memory_suite(vm, res, wait_screen, is_home)
    pin_suite(vm, res, wait_screen, is_terminal)


def qs_get(vm, prop):
    rc, out = vm.run(SETTINGS % ("get-property", prop))
    return out.strip() if rc == 0 else "error: " + out.strip()


def rfkill_soft(vm, kind):
    """Soft-block state of each radio of a type, e.g. ['0', '0']."""
    rc, out = vm.run("for d in /sys/class/rfkill/rfkill*; do [ \"$(cat $d/type)\" = %s ] && cat $d/soft; done; true"
                     % kind)
    return out.split()


def quick_settings_suite(vm, res, wait_screen, is_home):
    """M1.8 quick settings. Starts at home, unlocked, no notifications, no PIN."""
    # A Bluetooth controller for the test: hci_vhci creates one while /dev/vhci is open.
    vm.run("(sleep 900 <>/dev/vhci &) ; sleep 2")
    rc, out = vm.run(SETTINGS % ("introspect", "") + " | grep -c '^\\.'")
    wlan, bt = rfkill_soft(vm, "wlan"), rfkill_soft(vm, "bluetooth")
    res.check("quick settings service and radios", rc == 0 and int(out.strip() or 0) >= 7 and len(wlan) == 2
              and bt == ["1"], "%s properties; wlan soft=%s, bluetooth soft=%s (new radio follows the setting)"
              % (out.strip(), wlan, bt))

    is_qs = lambda img: tile_on(img, "WiFi") and not tile_on(img, "FlightMode")
    vm.drag(SCREEN_W / 2, 20, SCREEN_W / 2, 600)
    ok, img = wait_screen("40-quick-settings.png", is_qs, tries=8)
    res.check("pull down shows quick settings", ok, "Wi-Fi tile %s, flight tile %s"
              % (tuple(int(c) for c in img.mean(qs_tile("WiFi")[1])),
                 tuple(int(c) for c in img.mean(qs_tile("FlightMode")[1]))))

    def tap_tile(name, shot, want_on):
        vm.tap(*qs_tile(name)[0])
        return wait_screen(shot, lambda im: tile_on(im, name) == want_on, tries=8)

    ok, img = tap_tile("WiFi", "41-wifi-off.png", False)
    time.sleep(0.5)
    res.check("Wi-Fi tile turns the radios off", ok and qs_get(vm, "WiFi") == "b false"
              and rfkill_soft(vm, "wlan") == ["1", "1"], "%s, wlan soft=%s" % (qs_get(vm, "WiFi"), rfkill_soft(vm, "wlan")))
    ok, img = tap_tile("WiFi", "42-wifi-on.png", True)
    time.sleep(0.5)
    res.check("Wi-Fi tile turns them back on", ok and rfkill_soft(vm, "wlan") == ["0", "0"],
              "wlan soft=%s" % rfkill_soft(vm, "wlan"))

    ok1, _ = tap_tile("Bluetooth", "43-bt-on.png", True)
    ok2, img = tap_tile("FlightMode", "44-flight-on.png", True)
    time.sleep(0.5)
    flight = (qs_get(vm, "FlightMode"), qs_get(vm, "WiFi"), qs_get(vm, "Bluetooth"))
    radios = (rfkill_soft(vm, "wlan"), rfkill_soft(vm, "bluetooth"))
    res.check("flight mode turns every radio off", ok1 and ok2 and flight == ("b true", "b false", "b false")
              and radios == (["1", "1"], ["1"]) and not tile_on(img, "WiFi"),
              "flight/wifi/bt %s, wlan/bt soft %s" % (flight, radios))
    ok, img = tap_tile("FlightMode", "45-flight-off.png", False)
    time.sleep(0.5)
    radios = (rfkill_soft(vm, "wlan"), rfkill_soft(vm, "bluetooth"))
    res.check("flight mode off restores Wi-Fi and Bluetooth", ok and radios == (["0", "0"], ["0"])
              and tile_on(img, "WiFi") and tile_on(img, "Bluetooth"), "wlan/bt soft %s" % (radios,))

    # A radio switched off by something else (rfkill tool, hardware key) shows as off.
    vm.run("for d in /sys/class/rfkill/rfkill*; do [ \"$(cat $d/type)\" = bluetooth ] && echo 1 > $d/soft; done")
    ok, img = wait_screen("46-bt-off-outside.png", lambda im: not tile_on(im, "Bluetooth"), tries=8)
    res.check("radio changed outside settings is shown", ok and qs_get(vm, "Bluetooth") == "b false",
              qs_get(vm, "Bluetooth"))

    # Brightness slider: tap a quarter of the way, then drag to the end.
    x0, x1, sy = QS_SLIDER
    vm.tap(x0 + (x1 - x0) // 4, sy)
    quarter = wait_for(lambda: qs_get(vm, "Brightness") in ("u 25", "u 26"), 10)
    vm.drag(x0 + 60, sy, x1 + 10, sy, steps=10)
    full = wait_for(lambda: qs_get(vm, "Brightness") == "u 100", 10)
    vm.screenshot(os.path.join(RESULTS, "47-brightness.png"))
    res.check("brightness slider sets brightness", bool(quarter) and bool(full),
              "after tap at 25%%: %s, after drag: %s" % ("ok" if quarter else "wrong", qs_get(vm, "Brightness")))

    # Do not disturb: no banners, except critical ones; still listed.
    tap_tile("DoNotDisturb", "48-dnd-on.png", True)
    vm.tap(*SHADE_CLOSE_TAP)
    closed, _ = wait_screen("49-dnd-closed.png", is_home, tries=8)
    res.check("tapping empty space closes the panel", closed)
    has_banner = lambda img: img.brightness(BANNER_BLANK) > 200
    vm.run("tantraos-notify -a Test 'Quiet please' 'Held back by do not disturb'")
    time.sleep(2)
    quiet = not has_banner(vm.screenshot(os.path.join(RESULTS, "50-dnd-no-banner.png")))
    vm.run("tantraos-notify -a Alarm -u critical 'Wake up' 'Critical gets through'")
    loud, _ = wait_screen("51-dnd-critical.png", has_banner, tries=8)
    res.check("do not disturb holds back banners", quiet and loud and notif_count(vm) == 2,
              "normal hidden=%s, critical shown=%s, %d listed" % (quiet, loud, notif_count(vm)))
    vm.run("busctl --address=%s call org.freedesktop.Notifications /org/tantraos/Notifications "
           "org.tantraos.NotificationList1 DismissAll" % BUS)

    # Saved on /data, owner-only, and kept across a restart of the service.
    time.sleep(1.5)
    vm.run(SETTINGS % ("set-property", "RotationLock b true"))
    time.sleep(1.5)
    rc, conf = vm.run("cat /data/system/settings/quick.conf")
    rc2, perms = vm.run("ls -ld /data/system/settings /data/system/settings/quick.conf | cut -c1-10")
    vm.run("systemctl restart tantraos-settingsd; sleep 1")
    kept = (qs_get(vm, "Brightness"), qs_get(vm, "DoNotDisturb"), qs_get(vm, "RotationLock"))
    res.check("settings saved and kept across a restart", "brightness=100" in conf and "rotation_lock=1" in conf
              and perms.split() == ["drwx------", "-rw-------"] and kept == ("u 100", "b true", "b true"),
              "%s; %s" % (" ".join(perms.split()), kept))

    # Only root may use the service (the shell's own user comes with M3).
    rc, out = vm.run("su -s /bin/sh nobody -c '%s' 2>&1" % (SETTINGS % ("get-property", "WiFi")))
    res.check("other users cannot change settings", rc != 0 and "denied" in out.lower(), out.strip()[:80])
    rc, rss = vm.run("grep VmRSS /proc/$(pidof tantraos-settingsd)/status")
    print("      tantraos-settingsd", " ".join(rss.split()[1:]))

    # Back to defaults for the rest of the run.
    for prop, val in (("DoNotDisturb", "b false"), ("RotationLock", "b false"), ("Bluetooth", "b false"),
                      ("Brightness", "u 70")):
        vm.run(SETTINGS % ("set-property", "%s %s" % (prop, val)))


POWER = "busctl --system get-property org.tantraos.Power /org/tantraos/Power org.tantraos.Power1 %s"
TEST_POWER = "/sys/module/test_power/parameters/"
BOLT_BOX = (465, 13, 469, 17)        # tip of the charging bolt, above the percentage text


def power_get(vm, prop):
    return vm.run(POWER % prop)[1].strip()


def set_battery(vm, **kw):
    """Sets test_power's fake battery and chargers (ac/usb: 'on'/'off')."""
    for k, v in kw.items():
        vm.run("echo %s > %s%s" % (v, TEST_POWER, k))


def battery_suite(vm, res, wait_screen, is_home):
    """M5.4 battery: tantraos-powerd with the kernel's test_power battery.
    Starts and ends at home, unlocked, no PIN."""
    none = (power_get(vm, "Level"), power_get(vm, "State"))
    res.check("powerd runs; no battery in QEMU", none == ("i -1", 's "none"'), "%s %s" % none)

    rc, out = vm.run("modprobe test_power 2>&1; echo rc=$?")
    plugged = wait_for(lambda: power_get(vm, "Level") == "i 50" and power_get(vm, "Plugged") == "b true", 10)
    on = wait_screen("48a-bar-charging.png", lambda im: im.brightness(BOLT_BOX) > 80, tries=8)[1]
    set_battery(vm, ac_online="off", usb_online="off", battery_capacity=60)
    unplugged = wait_for(lambda: power_get(vm, "Plugged") == "b false", 10)
    off = wait_screen("48b-bar-on-battery.png", lambda im: im.brightness(BOLT_BOX) < 60, tries=8)[1]
    res.check("battery and charger state on D-Bus and in the status bar",
              plugged and unplugged and on.brightness(BOLT_BOX) > 80 and off.brightness(BOLT_BOX) < 60,
              "%s; plugged=%s unplugged=%s; bolt %.0f charging, %.0f on battery"
              % (out.strip(), plugged, unplugged, on.brightness(BOLT_BOX), off.brightness(BOLT_BOX)))

    has = lambda text: text in vm.run(LIST_CALL)[1]
    set_battery(vm, battery_capacity=14)
    low = wait_for(lambda: has("Battery low"), 10)
    set_battery(vm, battery_capacity=4)
    very = wait_for(lambda: has("Battery very low"), 10)
    set_battery(vm, ac_online="on", battery_status="charging")
    closed = wait_for(lambda: not has("Battery"), 10)
    res.check("low battery warned at 15 % and 5 %, cleared when plugged in", low and very and closed,
              "low=%s very low=%s closed after plugging in=%s" % (low, very, closed))

    # Empty: a notice, then poweroff 10 s later (replaced by `true` here).
    vm.run("mkdir -p /run/systemd/system/tantraos-powerd.service.d && printf '[Service]\\n"
           "Environment=TANTRAOS_POWERD_POWEROFF=true\\n' > /run/systemd/system/tantraos-powerd.service.d/test.conf"
           " && systemctl daemon-reload && systemctl restart tantraos-powerd && date +%s > /tmp/pw-start")
    set_battery(vm, ac_online="off", battery_status="discharging", battery_capacity=0)
    log = lambda: vm.run("journalctl -o cat -u tantraos-powerd --since @$(cat /tmp/pw-start)")[1]
    empty = wait_for(lambda: "battery empty, turning off" in log(), 25)
    res.check("empty battery: notice, then poweroff after 10 s", empty and has("Battery empty")
              and "running true" in log(), log().strip().splitlines()[-1:] or "no log")

    # Charger mode: holding the power key starts the phone (reboot), unplugging
    # turns it off. The shell sees the key too, so the screen goes off and the
    # next press brings it back.
    set_battery(vm, ac_online="on", battery_status="charging", battery_capacity=50)
    vm.run("systemd-run --unit=powerd-charger-test -p Environment=TANTRAOS_POWERD_REBOOT=true "
           "-p Environment=TANTRAOS_POWERD_POWEROFF=true /usr/bin/tantraos-powerd --charger")
    clog = lambda: vm.run("journalctl -o cat -u powerd-charger-test")[1]
    ready = wait_for(lambda: "power key on" in clog(), 10)
    vm.qmp("send-key", {"keys": [{"type": "qcode", "data": "power"}], "hold-time": 1500})
    held = wait_for(lambda: "power key held, starting the phone" in clog(), 10)
    set_battery(vm, ac_online="off", battery_status="discharging")
    removed = wait_for(lambda: "charger removed in charger mode, turning off" in clog(), 15)
    res.check("charger mode: hold power to start, unplug to turn off", ready and held and removed,
              "key found=%s held=%s unplugged=%s" % (ready, held, removed))
    vm.run("systemctl stop powerd-charger-test; rm -r /run/systemd/system/tantraos-powerd.service.d; "
           "systemctl daemon-reload; systemctl restart tantraos-powerd; rmmod test_power")
    gone = wait_for(lambda: power_get(vm, "Level") == "i -1", 10)
    was = screen_state(vm)
    if was == "off":  # the held key turned the screen off; bring it back, then unlock
        vm.chord("power")
        wait_for(lambda: screen_state(vm) == "on", 10)
    else:  # the held key opened the power menu: close it
        vm.tap(*PM_OUTSIDE)
    time.sleep(1.5)
    vm.swipe(SCREEN_W / 2, 900, 400)
    unlocked = wait_for(lambda: lock_state(vm) == "unlocked", 10)
    home, _ = wait_screen("48c-home-after-battery.png", is_home)
    res.check("battery removed again; back home", gone and home and unlocked,
              "level %s, screen was %s, home=%s, lock %r" % (power_get(vm, "Level"), was, home, lock_state(vm)))


def notif_count(vm):
    rc, out = vm.run(LIST_CALL)
    m = re.match(r"a\(usssyxas\) (\d+)", out.strip())
    return int(m.group(1)) if rc == 0 and m else -1


def notification_suite(vm, res, wait_screen, is_home, is_terminal):
    """M1.7 notifications. Starts at home, unlocked, nothing running, no PIN."""
    has_banner = lambda img: img.brightness(BANNER_BLANK) > 200
    is_shade = lambda img: img.brightness(SHADE_CARD_BLANK) > 200 and img.brightness(SHADE_BG) < 40

    rc, out = vm.run("busctl --address=%s call org.freedesktop.Notifications /org/freedesktop/Notifications "
                     "org.freedesktop.Notifications GetServerInformation" % BUS)
    res.check("notification service on the session bus", rc == 0 and "tantraos-notifyd" in out, out.strip())

    vm.run("tantraos-notify -a Test 'Hello from make test' 'First notification'")
    ok, img = wait_screen("30-banner-home.png", has_banner, tries=8)
    res.check("banner shown on home", ok, "banner brightness %.0f" % img.brightness(BANNER_BLANK))
    if not ok:
        print(vm.run("journalctl -b -o cat --no-pager | grep -iE 'tantraos-home|notif|bus' | tail -25")[1])
    time.sleep(6)
    img = vm.screenshot(os.path.join(RESULTS, "31-banner-gone.png"))
    res.check("banner hides after a few seconds", not has_banner(img) and notif_count(vm) == 1,
              "banner brightness %.0f, %d in list" % (img.brightness(BANNER_BLANK), notif_count(vm)))

    # Banner over an app.
    vm.tap(*TAP_TERMINAL)
    opened, _ = wait_screen("32-terminal.png", is_terminal)
    time.sleep(1)
    vm.run("tantraos-notify -a Mail -u critical 'New message' 'Over an app'")
    ok, img = wait_screen("33-banner-over-app.png", has_banner, tries=8)
    res.check("banner shown over an app", opened and ok, "banner brightness %.0f" % img.brightness(BANNER_BLANK))
    time.sleep(1)

    # Pull down from the status bar: the list.
    vm.drag(SCREEN_W / 2, 20, SCREEN_W / 2, 600)
    ok, img = wait_screen("34-shade.png", is_shade, tries=8)
    res.check("pull down from status bar shows the list", ok,
              "card %.0f, background %.0f" % (img.brightness(SHADE_CARD_BLANK), img.brightness(SHADE_BG)))

    # Swipe the newest card away.
    before = notif_count(vm)
    vm.drag(100, SHADE_CARD_TAP[1], SCREEN_W - 10, SHADE_CARD_TAP[1], steps=10)
    after = wait_for(lambda: notif_count(vm) == before - 1, 10)
    vm.screenshot(os.path.join(RESULTS, "35-card-swiped.png"))
    res.check("swiping a notification dismisses it", bool(after), "%d -> %d" % (before, notif_count(vm)))

    # Tapping a card runs the app's default action and closes the list.
    vm.run("tantraos-notify -a Chat -A default:Open 'Tap me' 'Has a default action'")
    time.sleep(1)
    vm.tap(*SHADE_CARD_TAP)
    invoked = wait_for(lambda: vm.run("journalctl -u tantraos-notifyd -o cat | grep -c 'action default'")[1].strip() == "1", 10)
    ok, img = wait_screen("36-tap-closed-list.png", is_terminal, tries=8)
    res.check("tapping a notification invokes its action", bool(invoked) and ok,
              "ActionInvoked sent=%s, back to app=%s" % (bool(invoked), ok))

    # Clear all.
    vm.run("tantraos-notify A; tantraos-notify B")
    vm.drag(SCREEN_W / 2, 20, SCREEN_W / 2, 600)
    wait_screen("37-shade-before-clear.png", is_shade, tries=8)
    vm.tap(*SHADE_CLEAR_ALL)
    ok = wait_for(lambda: notif_count(vm) == 0, 10)
    res.check("Clear all dismisses every notification", bool(ok), "%d left" % notif_count(vm))

    # Apps can update and close their own notifications.
    rc, nid = vm.run("tantraos-notify 'Download' '10%'")
    rc2, nid2 = vm.run("tantraos-notify -r %s 'Download' '90%%'" % nid.strip())
    same = nid.strip() == nid2.strip() and notif_count(vm) == 1
    vm.run("busctl --address=%s call org.freedesktop.Notifications /org/freedesktop/Notifications "
           "org.freedesktop.Notifications CloseNotification u %s" % (BUS, nid.strip()))
    res.check("apps can replace and close notifications", same and notif_count(vm) == 0,
              "id %s -> %s, %d left" % (nid.strip(), nid2.strip(), notif_count(vm)))

    # A flooding app cannot grow the list without limit.
    vm.run("for i in $(seq 70); do tantraos-notify -u low \"n$i\" >/dev/null; done", timeout=180)
    n = notif_count(vm)
    rc, rss = vm.run("grep VmRSS /proc/$(pidof tantraos-notifyd)/status")
    res.check("list capped at 64 notifications", n == 64, "%d kept after 70 sent; notifyd %s"
              % (n, " ".join(rss.split()[1:])))

    # The lock screen lists them (title only).
    vm.chord("meta_l", "l")
    wait_for(lambda: lock_state(vm) == "locked", 10)
    time.sleep(1.5)
    img = vm.screenshot(os.path.join(RESULTS, "38-lock-notifications.png"))
    b = img.brightness(LOCK_CARD_BOX)
    res.check("lock screen shows notifications", b > vm.lock_card_baseline + 10,
              "card area %.0f (no notifications: %.0f)" % (b, vm.lock_card_baseline))
    vm.swipe(SCREEN_W / 2, 900, 400)
    wait_for(lambda: lock_state(vm) == "unlocked", 15)
    vm.run("busctl --address=%s call org.freedesktop.Notifications /org/tantraos/Notifications "
           "org.tantraos.NotificationList1 DismissAll" % BUS)
    vm.chord("meta_l", "h")
    time.sleep(1)


def app_window(vm, app_id):
    """(width, height, x, y, boot_ms) of the app's last window, from the shell's log."""
    rc, out = vm.run("grep -h 'app_id=%s ' /run/tantraos/weston.log | tail -n 1" % app_id)
    m = re.search(r"size=(\d+)x(\d+) pos=(-?\d+),(-?\d+) pid=\d+ boot_ms=(\d+)", out)
    return tuple(int(v) for v in m.groups()) if m else None


def pss_mb(vm, pid):
    rc, out = vm.run("grep ^Pss: /proc/%s/smaps_rollup" % pid)
    return int(out.split()[1]) / 1024 if rc == 0 and out.split()[1:2] else -1


def open_app(vm, res, wait_screen, name, tap, app_id, binary, shot):
    """Taps an app icon on home and checks its window. Returns (shown, pid)."""
    rc, up = vm.run("cut -d' ' -f1 /proc/uptime")
    t0 = float(up.split()[0]) * 1000
    vm.tap(*tap)
    win = wait_for(lambda: app_window(vm, app_id), 60, 0.5)
    rc, pid = vm.run("pidof %s" % binary)
    pid = pid.split()[0] if rc == 0 and pid.split() else None
    ok, img = wait_screen(shot, lambda im: im.brightness((20, 200, 520, 900)) > 150, tries=20)
    want = (SCREEN_W, SCREEN_H - STATUS_BAR_H - NAV_BAR_H, 0, STATUS_BAR_H)
    res.check("%s opens (GTK 4 + libadwaita)" % name, bool(win) and win[:4] == want and ok and pid is not None,
              "window %s, %.1f s from tap to window, light page shown=%s"
              % ("%dx%d at %d,%d" % win[:4] if win else "missing", (win[4] - t0) / 1000 if win else -1, ok))
    return ok, pid


def switch_on(img, box):
    r, g, b = img.mean(box)
    return b > 180 and b - r > 100      # libadwaita accent blue; off switches are light grey


def settings_checks(vm, res, wait_screen, pid):
    vm.tap(*SET_WIFI_SWITCH)
    off = wait_for(lambda: qs_get(vm, "WiFi") == "b false", 10)
    vm.tap(*SET_WIFI_SWITCH)
    on = wait_for(lambda: qs_get(vm, "WiFi") == "b true", 10)
    res.check("Settings switch changes the setting", bool(off) and bool(on),
              "Wi-Fi off after tap=%s, on after second tap=%s" % (bool(off), bool(on)))
    vm.run(SETTINGS % ("set-property", "DoNotDisturb b true"))
    ok, img = wait_screen("61-settings-dnd.png", lambda im: switch_on(im, SET_DND_KNOB), tries=10)
    vm.run(SETTINGS % ("set-property", "DoNotDisturb b false"))
    ok2, _ = wait_screen("62-settings-dnd-off.png", lambda im: not switch_on(im, SET_DND_KNOB), tries=10)
    res.check("Settings follows changes made elsewhere", ok and ok2,
              "do not disturb switch on=%s, off again=%s" % (ok, ok2))
    wifi_checks(vm, res, wait_screen)
    vpn_checks(vm, res, wait_screen)


def vpn_get(vm, prop):
    rc, out = vm.run(VPN % ("get-property", prop))
    return out.strip() if rc == 0 else ""


def vpn_import(vm, name, conf):
    """Vpn1.Import as the phone's user (as Settings does); returns (rc, output). The text goes
    through a file: a multi-line argument would break the serial console's command line."""
    vm.run("printf '%s' > /tmp/vpn.conf && chmod 644 /tmp/vpn.conf" % conf.replace("\n", "\\n").replace("'", ""))
    vm.run("printf '%s\\n' 'busctl --system call org.tantraos.Settings /org/tantraos/Settings "
           "org.tantraos.Vpn1 Import ss \"$1\" \"$(cat /tmp/vpn.conf)\" 2>&1' > /tmp/vpn-import.sh")
    rc, out = vm.run("su -s /bin/sh user -c 'sh /tmp/vpn-import.sh \"%s\"'; echo rc=$?" % name)
    vm.run("rm -f /tmp/vpn.conf")
    return (0 if out.strip().endswith("rc=0") else 1), out


def vpn_checks(vm, res, wait_screen):
    """VPN (M5.1): WireGuard profiles in settingsd, turned on from Settings. The server is a
    second WireGuard interface on 127.0.0.1 with no address, so a handshake proves the tunnel."""
    rc, keys = vm.run("for i in 1 2; do k=$(wg genkey); echo $k $(echo $k | wg pubkey); done")
    ks = keys.split()
    if len(ks) != 4:
        res.check("VPN: WireGuard keys", False, keys.strip()[:80])
        return
    cli_priv, cli_pub, srv_priv, srv_pub = ks
    vm.run("mkdir -p /run/systemd/network && printf '[NetDev]\\nName=wgsrv\\nKind=wireguard\\n[WireGuard]\\n"
           "PrivateKey=%s\\nListenPort=51900\\n[WireGuardPeer]\\nPublicKey=%s\\nAllowedIPs=10.99.0.2/32\\n' "
           "> /run/systemd/network/50-test-wgsrv.netdev && chgrp systemd-network /run/systemd/network/50-test-wgsrv.netdev "
           "&& chmod 640 /run/systemd/network/50-test-wgsrv.netdev && printf '[Match]\\nName=wgsrv\\n[Network]\\n"
           "LinkLocalAddressing=no\\n' > /run/systemd/network/50-test-wgsrv.network && networkctl reload" % (srv_priv, cli_pub))
    conf = ("[Interface]\nPrivateKey = %s\nAddress = 10.99.0.2/32\nDNS = 10.99.0.53\n\n[Peer]\nPublicKey = %s\n"
            "Endpoint = 127.0.0.1:51900\nAllowedIPs = %%s\nPersistentKeepalive = 5\n" % (cli_priv, srv_pub))
    rc, bad = vpn_import(vm, "Bad", conf % "10.99.0.0/24" + "PostUp = touch /tmp/pwned\n")
    rc, out = vpn_import(vm, "Test office", conf % "10.99.0.0/24")
    m = re.search(r'"([0-9a-f]{16})"', out)
    rc2, ls = vm.run("ls -ld /data/system/vpn /data/system/vpn/*.conf")
    perms = " ".join(" ".join(l.split()[0:3:2]) for l in ls.splitlines() if l.strip())
    res.check("VPN: a WireGuard configuration is saved, root only; scripts refused",
              rc == 0 and m and "commands" in bad and perms.split() == ["drwx------", "root", "-rw-------", "root"],
              "id %s; %s; PostUp: %s" % (m.group(1) if m else out.strip()[:60], " ".join(perms.split()), bad.strip()[:60]))
    if not m:
        return
    vid = m.group(1)
    rc, det = vm.run(VPN % ("call", "Details s %s" % vid))
    res.check("VPN: details leave the private key out", rc == 0 and "127.0.0.1:51900" in det and cli_priv not in det,
              det.strip()[:90])

    vm.tap(*SET_VPN_ROW)
    ok, _ = wait_screen("66-settings-vpn.png", lambda im: im.brightness((20, 160, 520, 240)) > 150, tries=8)
    vm.tap(*SET_VPN_FIRST_SWITCH)
    up = wait_for(lambda: vpn_get(vm, "State") == 's "connected"', 30, 1)
    time.sleep(2)
    wait_screen("67-settings-vpn-on.png", lambda im: True, tries=1)
    rc, rules = vm.run("ip rule; ip route get 10.99.0.7; ip route get 1.1.1.1")
    res.check("VPN: the switch turns it on and the server answers (handshake)",
              bool(up) and vpn_get(vm, "Active") == 's "%s"' % vid and "dev tvpn0" in rules.split("10.99.0.7")[-1],
              "%s, %s; %s" % (vpn_get(vm, "State"), vpn_get(vm, "Handshake"),
                              " | ".join(l.strip() for l in rules.splitlines() if "tvpn0" in l or "30001" in l)[:120]))
    res.check("VPN for some networks leaves other traffic alone", "tvpn0" not in rules.split("1.1.1.1")[-1],
              [l.strip() for l in rules.splitlines() if l.startswith("1.1.1.1")][:1])
    vm.chord("meta_l", "h")
    time.sleep(2)
    vm.screenshot(os.path.join(RESULTS, "68-vpn-status-bar.png"))

    # a VPN for all traffic: everything but WireGuard's own packets goes through it
    rc, out = vpn_import(vm, "Everything", conf % "0.0.0.0/0")
    m2 = re.search(r'"([0-9a-f]{16})"', out)
    if m2:
        vm.run(VPN % ("call", "Connect s %s" % m2.group(1)))
        up2 = wait_for(lambda: vpn_get(vm, "State") == 's "connected"', 30, 1)
        # busybox ip cannot "route get ... mark": the rules and the tunnel's table show it, and the
        # handshake (connected) shows WireGuard's own packets still reach the server
        rc, r2 = vm.run("ip route get 1.1.1.1 | head -1; ip rule | grep -E '^3000[12]'; ip route show table all | grep -E '^default dev tvpn0'; "
                        "resolvectl dns tvpn0")
        res.check("VPN for all traffic: routes through the tunnel, its own packets through the network",
                  bool(up2) and "1.1.1.1 dev tvpn0" in r2 and re.search(r"30001:.*lookup main", r2)
                  and re.search(r"30002:.*fwmark 0x7476 lookup 51820", r2) and "default dev tvpn0" in r2
                  and "10.99.0.53" in r2,
                  " | ".join(l.strip() for l in r2.splitlines())[:200])
    vm.run(VPN % ("call", "Disconnect"))
    time.sleep(2)
    rc, after = vm.run("ip link show tvpn0 2>&1; ip rule | grep -c 3000[12]")
    gone = ("does not exist" in after.lower() or "can't find" in after.lower()) and after.split()[-1] == "0"
    res.check("VPN off: interface and routing rules gone", vpn_get(vm, "State") == 's "off"' and gone,
              "%s; %s" % (vpn_get(vm, "State"), " ".join(after.split())[:80]))
    for i in (vid, m2.group(1) if m2 else ""):
        if i:
            vm.run(VPN % ("call", "Remove s %s" % i))
    vm.run("rm -f /run/systemd/network/50-test-wgsrv.*; networkctl reload; ip link del wgsrv 2>/dev/null; true")
    rc, left = vm.run("ls /data/system/vpn | wc -l")
    res.check("VPN: Remove deletes the saved configuration", left.strip() == "0", left.strip())


def qs_long_press_checks(vm, res, wait_screen, is_home, how):
    """Long-pressing the Wi-Fi tile opens Settings at its Wi-Fi page. Starts and ends at home."""
    vm.drag(SCREEN_W / 2, 20, SCREEN_W / 2, 600)
    shade = wait_screen("76-qs-long-press-shade.png", lambda im: tile_on(im, "WiFi"), tries=8)[0]
    x, y = qs_tile("WiFi")[0]
    vm.drag(x, y, x, y, steps=1, hold=1.0)
    win = wait_for(lambda: app_window(vm, SETTINGS_APP_ID), 60, 0.5)
    # the Wi-Fi page, not the main page: light, and no Wi-Fi switch where the main page has it
    ok, img = wait_screen("77-qs-long-press-%s.png" % how, lambda im: im.brightness((20, 200, 520, 900)) > 150
                          and not switch_on(im, SET_WIFI_KNOB), tries=20)
    time.sleep(1)
    res.check("long press on the Wi-Fi tile opens its settings (%s)" % how,
              shade and bool(win) and ok and qs_get(vm, "WiFi") == "b true",
              "panel shown=%s, Settings window=%s, Wi-Fi page=%s, Wi-Fi still %s"
              % (shade, bool(win), ok, qs_get(vm, "WiFi")))
    vm.chord("meta_l", "h")
    wait_screen("69-home-between.png", is_home, tries=10)


def iwd_devices(vm):
    """{interface name: iwd object path} for the hwsim radios."""
    rc, out = vm.run("for p in $(busctl --system --list tree net.connman.iwd | grep -E '^/net/connman/iwd/[0-9]+/[0-9]+$'); "
                     "do echo $p $(busctl --system get-property net.connman.iwd $p net.connman.iwd.Device Name); done")
    devs = {}
    for line in out.splitlines():
        f = line.split()
        if len(f) == 3 and f[1] == "s":
            devs[f[2].strip('"')] = f[0]
    return devs


def iwd_get(vm, path, iface, prop):
    rc, out = vm.run(IWD % ("get-property", "%s net.connman.iwd.%s %s" % (path, iface, prop)))
    return out.strip() if rc == 0 else ""


def wifi_checks(vm, res, wait_screen):
    """The Wi-Fi page: lists networks, joins a secured one with the password dialog. The test network
    is iwd's access point on the second hwsim radio."""
    devs = iwd_devices(vm)
    ap, sta = devs.get("wlan1"), devs.get("wlan0")
    started = ""
    if ap and sta:
        vm.run(IWD % ("set-property", "%s net.connman.iwd.Device Mode s ap" % ap))
        time.sleep(1)
        vm.run(IWD % ("call", "%s net.connman.iwd.AccessPoint Start ss %s %s" % (ap, WIFI_AP_SSID, WIFI_AP_PASS)))
        started = iwd_get(vm, ap, "AccessPoint", "Started")
    res.check("test access point (iwd on the second radio)", started == "b true", "%s, AP started: %s" % (devs, started))
    if started != "b true":
        return
    vm.tap(*SET_WIFI_ROW)
    def visible():
        rc, out = vm.run(IWD % ("call", "%s net.connman.iwd.Station GetOrderedNetworks" % sta))
        paths = [t for t in out.replace('"', " ").split() if t.startswith("/net/connman/iwd/")]
        return any(WIFI_AP_SSID in iwd_get(vm, p, "Network", "Name") for p in paths)
    seen = wait_for(visible, 40, 2)
    time.sleep(2)
    ok, img = wait_screen("63-settings-wifi.png", lambda im: im.brightness((20, 200, 520, 600)) > 150, tries=5)
    res.check("Wi-Fi page lists the test network", bool(seen) and ok, "network seen by iwd=%s" % bool(seen))
    vm.tap(*SET_WIFI_FIRST)
    # the dialog: a white card over the dimmed page
    ok, img = wait_screen("64-settings-wifi-password.png", lambda im: im.brightness((20, 320, 100, 600)) < 235
                          and im.brightness((122, 420, 136, 500)) > 240, tries=10)
    vm.type_keys(WIFI_AP_PASS + "\n")
    state = wait_for(lambda: iwd_get(vm, sta, "Station", "State") == 's "connected"', 40, 1)
    # networkd takes the joined network and asks for an address. Whether one comes is checked on
    # the phone: a DHCP server on the second hwsim radio never sees the requests through iwd's AP.
    managed = wait_for(lambda: re.search(r"Network File: \S*25-wireless.network[\s\S]*State: \S+ \((configuring|configured)\)",
                                         vm.run("networkctl --no-pager status wlan0")[1]), 20, 1)
    time.sleep(2)
    wait_screen("65-settings-wifi-connected.png", lambda im: True, tries=1)
    rc, known = vm.run("ls -1 --color=never /var/lib/iwd/ 2>/dev/null")
    res.check("joins a secured network with the password dialog, and saves it", ok and bool(state)
              and WIFI_AP_SSID + ".psk" in known,
              "password dialog shown=%s, station %s, saved: %s" % (ok, iwd_get(vm, sta, "Station", "State"),
                                                                   known.strip() or "none"))
    res.check("networkd asks for an address on the joined network", bool(managed),
              vm.run("networkctl --no-pager list wlan0 | grep wlan0")[1].strip())
    # its details: the addresses come from networkd, so the one added here must show up by itself
    vm.tap(*SET_WIFI_FIRST)
    time.sleep(2.5)
    before = vm.screenshot(os.path.join(RESULTS, "65-settings-wifi-details-a.png")).mean(SET_WIFI_ADDRESS)
    vm.run("ip addr add 192.0.2.10/24 dev wlan0")
    shown, img = wait_screen("65-settings-wifi-details.png", lambda im: im.mean(SET_WIFI_ADDRESS) != before, tries=8)
    vm.tap(*HEADER_BACK)
    time.sleep(1.5)
    vm.screenshot(os.path.join(RESULTS, "65-settings-wifi-address.png"))
    vm.run("ip addr del 192.0.2.10/24 dev wlan0")
    res.check("the connected network's page shows a new IP address", shown, "address rows changed=%s" % shown)
    # back to how it was: disconnect, forget, radio back to a station
    vm.run(IWD % ("call", "%s net.connman.iwd.Station Disconnect" % sta))
    vm.run("rm -f /var/lib/iwd/%s.psk" % WIFI_AP_SSID)
    vm.run(IWD % ("call", "%s net.connman.iwd.AccessPoint Stop" % ap))
    vm.run(IWD % ("set-property", "%s net.connman.iwd.Device Mode s station" % ap))
    vm.tap(*HEADER_BACK)  # back to the main page
    time.sleep(1.5)


def cpu_ticks(vm, pid):
    rc, out = vm.run("cut -d' ' -f14,15 /proc/%s/stat" % pid)
    return sum(int(v) for v in out.split()) if rc == 0 else -1


def clock_checks(vm, res, wait_screen, pid):
    t0 = cpu_ticks(vm, pid)
    time.sleep(10)
    idle = cpu_ticks(vm, pid) - t0
    vm.tap(*CLOCK_TAB_STOPWATCH)
    time.sleep(1)
    vm.tap(*CLOCK_SW_START)
    time.sleep(1)
    a = vm.screenshot(os.path.join(RESULTS, "65-stopwatch-a.png")).mean(CLOCK_SW_DIGITS)
    time.sleep(1.5)
    b = vm.screenshot(os.path.join(RESULTS, "66-stopwatch-b.png")).mean(CLOCK_SW_DIGITS)
    vm.tap(*CLOCK_SW_START)  # pause
    vm.tap(*CLOCK_TAB_TIMER)
    time.sleep(1.5)
    vm.screenshot(os.path.join(RESULTS, "66-timer.png"))
    res.check("Clock idles quietly, stopwatch runs", 0 <= idle <= 30 and a != b,
              "%d CPU ticks (1/100 s) in 10 s showing the time; stopwatch digits changed=%s" % (idle, a != b))


def files_checks(vm, res, wait_screen, pid):
    vm.run("rm -rf /data/user/Test")
    vm.tap(*FILES_NEW_FOLDER)
    time.sleep(2)
    vm.type_keys("Test\n")
    made = wait_for(lambda: vm.run("test -d /data/user/Test")[0] == 0, 10)
    vm.screenshot(os.path.join(RESULTS, "68-files-new-folder.png"))
    res.check("Files makes a folder", bool(made), "/data/user/Test created=%s" % bool(made))
    vm.run("rm -rf /data/user/Test")


def notes_checks(vm, res, wait_screen, pid):
    notes = "/data/appdata/%s/notes" % NOTES_APP_ID
    vm.tap(*HEADER_END)
    time.sleep(2)
    kb = kb_height(vm)
    vm.type_keys("Shopping list\nmilk and bread\n")
    saved = wait_for(lambda: "milk and bread" in vm.run("cat %s/*.txt 2>/dev/null" % notes)[1], 10)
    vm.screenshot(os.path.join(RESULTS, "70-notes-editor.png"))
    vm.tap(*HEADER_BACK)
    time.sleep(1.5)
    img = vm.screenshot(os.path.join(RESULTS, "70-notes-list.png"))
    rc, n = vm.run("ls %s | wc -l" % notes)
    res.check("Notes saves a note as text", bool(saved) and n.strip() == "1" and kb > 0
              and img.brightness(NOTES_ROW1_TITLE) < 240,
              "saved=%s, files %s, keyboard up %s px, list row drawn" % (bool(saved), n.strip(), kb))


def calendar_checks(vm, res, wait_screen, pid):
    ini = "/data/appdata/%s/events.ini" % CALENDAR_APP_ID
    vm.tap(*HEADER_END)
    time.sleep(2)
    vm.type_keys("Dentist\n")
    rc, today = vm.run("date +%Y-%m-%d")
    added = wait_for(lambda: "title=Dentist" in vm.run("cat %s 2>/dev/null" % ini)[1], 10)
    rc, out = vm.run("cat %s" % ini)
    vm.screenshot(os.path.join(RESULTS, "71-calendar-event.png"))
    res.check("Calendar adds an event on the chosen day", bool(added) and "date=" + today in out,
              out.replace("\n", " ")[:120])


GALLERY_COLOURS = [(220, 40, 40), (40, 180, 60), (40, 80, 220), (230, 200, 30), (200, 40, 200)]


def png_rgb(w, h, rgb):
    raw = b"".join(b"\x00" + bytes(rgb) * w for _ in range(h))
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))


def gallery_pictures(vm):
    """Five plain-colour pictures in /data/user/Pictures; test-4 (magenta) is the newest."""
    vm.run("rm -rf /data/user/Pictures/Test && mkdir -p /data/user/Pictures/Test")
    for k, c in enumerate(GALLERY_COLOURS):
        b64 = base64.b64encode(png_rgb(64, 48, c)).decode()
        vm.run("echo %s | base64 -d > /data/user/Pictures/Test/test-%d.png && "
               "touch -d '2026-12-0%d 10:00' /data/user/Pictures/Test/test-%d.png" % (b64, k, k + 1, k))


def near(rgb, want, tol=40):
    return all(abs(a - b) <= tol for a, b in zip(rgb, want))


def gallery_checks(vm, res, wait_screen, pid):
    ok, img = wait_screen("72-gallery-grid.png", lambda im: near(im.mean((47, 135, 87, 175)), GALLERY_COLOURS[4]), tries=10)
    vm.tap(*GALLERY_CELL1)
    shown, _ = wait_screen("73-gallery-view.png", lambda im: near(im.mean(GALLERY_VIEW), GALLERY_COLOURS[4]), tries=10)
    vm.qmp("send-key", {"keys": [{"type": "qcode", "data": "right"}]})
    nxt, _ = wait_screen("74-gallery-next.png", lambda im: near(im.mean(GALLERY_VIEW), GALLERY_COLOURS[3]), tries=10)
    vm.tap(*HEADER_BACK)
    time.sleep(1)
    res.check("Gallery shows pictures newest first, opens and steps through them", ok and shown and nxt,
              "grid=%s, viewer=%s, next=%s" % (ok, shown, nxt))
    vm.run("rm -rf /data/user/Pictures/Test")


def calculator_checks(vm, res, wait_screen, pid):
    before = vm.screenshot(os.path.join(RESULTS, "75-calculator.png")).brightness(CALC_RESULT)
    kb = kb_height(vm)
    for k in "7x6=":
        vm.tap(*CALC_KEYS[k])
        time.sleep(0.5)
    ok, img = wait_screen("76-calculator-42.png", lambda im: im.brightness(CALC_RESULT) < before - 10, tries=10)
    res.check("Calculator (GNOME Calculator 48) calculates, with no pop-up keyboard", ok and kb == 0,
              "result row brightness %.0f -> %.0f, keyboard %d px" % (before, img.brightness(CALC_RESULT), kb))


# Weather, Music and Browser talk to this fake server on the test machine
# (10.0.2.2 from the guest), never to the internet.
FAKE_HITS = []
FAKE_AGENTS = {}   # path -> User-Agent of the last request


def fake_forecast():
    hours = ["2026-12-%02dT%02d:00" % (20 + h // 24, h % 24) for h in range(48)]
    days = ["2026-12-%02d" % (20 + d) for d in range(7)]
    return {"latitude": 12.5, "longitude": 77.5, "timezone": "Asia/Kolkata",
            "current": {"time": "2026-12-20T10:00", "temperature_2m": 23.4, "apparent_temperature": 24.1,
                        "relative_humidity_2m": 60, "weather_code": 0, "wind_speed_10m": 9.0, "is_day": 1},
            "hourly": {"time": hours, "temperature_2m": [20 + (h % 24) / 4 for h in range(48)],
                       "weather_code": [0 if h % 24 < 18 else 3 for h in range(48)]},
            "daily": {"time": days, "weather_code": [0, 2, 3, 61, 71, 95, 45],
                      "temperature_2m_max": [27, 26, 25, 22, 3, 24, 18], "temperature_2m_min": [16, 15, 15, 14, -2, 17, 9]}}


FAKE_PAGE = (b"<!DOCTYPE html><html><head><title>Test page</title></head>"
             b"<body style='background:rgb(30,160,90);margin:0;height:100vh'><h1>Hello</h1></body></html>")


class FakeWeb(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        FAKE_HITS.append(self.path)
        FAKE_AGENTS[self.path] = self.headers.get("User-Agent", "")
        if self.path.startswith("/v1/search"):
            body, ct = json.dumps({"results": [{"id": 1234567, "name": "Testville", "latitude": 12.5,
                                                "longitude": 77.5, "country": "Testland", "admin1": "North"}]}).encode(), "application/json"
        elif self.path.startswith("/v1/forecast"):
            body, ct = json.dumps(fake_forecast()).encode(), "application/json"
        elif self.path.startswith("/page.html"):
            body, ct = FAKE_PAGE, "text/html"
        else:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Type", ct)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def fake_web():
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), FakeWeb)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server.server_address[1]


def hit(prefix):
    return any(h.startswith(prefix) for h in FAKE_HITS)


def weather_prepare(vm, port):
    d = "/data/appdata/" + WEATHER_APP_ID
    vm.run("mkdir -p %s && printf '[Server]\\ngeocoding=http://10.0.2.2:%d/v1/search\\n"
           "forecast=http://10.0.2.2:%d/v1/forecast\\n' > %s/weather.ini && chown -R user:user %s" % (d, port, port, d, d))


def sun(r, g, b):
    return r > 200 and 120 < g < 190 and b < 70  # #f59e0b


def weather_checks(vm, res, wait_screen, pid):
    vm.tap(*HEADER_BACK)  # the search button, at the start of the header
    time.sleep(2)
    vm.type_keys("Testville")
    found = wait_for(lambda: hit("/v1/search?name=Testville"), 15)
    time.sleep(1.5)
    vm.screenshot(os.path.join(RESULTS, "77-weather-search.png"))
    vm.type_keys("\n")
    asked = wait_for(lambda: hit("/v1/forecast?latitude=12.5000&longitude=77.5000"), 15)
    ok, img = wait_screen("78-weather.png", lambda im: im.count((0, 90, 540, 420), sun) > 300, tries=15)
    rc, conf = vm.run("cat /data/appdata/%s/weather.ini" % WEATHER_APP_ID)
    res.check("Weather finds a city and shows its forecast", bool(found) and bool(asked) and ok
              and "current=place-1234567" in conf,
              "search=%s, forecast=%s, sun drawn=%s, saved=%s" % (bool(found), bool(asked), ok, "place-1234567" in conf))


def tone_wav(seconds, rate=8000, freq=440):
    """A WAV file's header for a tone of that length, and one second of the tone."""
    n = seconds * rate
    data = bytes(int(128 + 100 * math.sin(2 * math.pi * freq * i / rate)) for i in range(rate))
    return (b"RIFF" + struct.pack("<I", 36 + n) + b"WAVEfmt " + struct.pack("<IHHIIHH", 16, 1, 1, rate, rate, 1, 8)
            + b"data" + struct.pack("<I", n), data)


def music_songs(vm):
    """One song, a tone, in /data/user/Music/Test: one second is sent (in pieces: the serial line is
    short) and repeated there. It must outlast music_checks."""
    seconds = 40
    vm.run("rm -rf /data/user/Music/Test && mkdir -p /data/user/Music/Test")
    head, second = tone_wav(seconds)
    b64 = base64.b64encode(head + second).decode()
    for i in range(0, len(b64), 2000):
        vm.run("printf %%s %s >> /tmp/tone.b64" % b64[i:i + 2000])
    vm.run("base64 -d /tmp/tone.b64 > /tmp/tone; tail -c 8000 /tmp/tone > /tmp/tone1; "
           "{ cat /tmp/tone; for i in $(seq %d); do cat /tmp/tone1; done; } > /data/user/Music/Test/Test_Tone.wav; "
           "rm -f /tmp/tone.b64 /tmp/tone /tmp/tone1" % (seconds - 1))


def audio_peak(path, start):
    """Loudest sample QEMU's sound card wrote to its WAV file after byte start (S16)."""
    try:
        with open(path, "rb") as f:
            f.seek(max(start, 44))
            data = f.read()
    except OSError:
        return 0
    samples = array.array("h", data[:len(data) // 2 * 2])
    return max((abs(v) for v in samples), default=0)


MUSIC_ROW1 = (270, 136)


def music_checks(vm, res, wait_screen, pid):
    wav = os.path.join(vm.run_dir, "audio.wav")
    start = os.path.getsize(wav) if os.path.exists(wav) else 0
    vm.screenshot(os.path.join(RESULTS, "79-music-list.png"))
    vm.tap(*MUSIC_ROW1)
    peak = wait_for(lambda: audio_peak(wav, start) > 2000 and audio_peak(wav, start), 20)
    img = vm.screenshot(os.path.join(RESULTS, "79-music-playing.png"))
    rc, devs = vm.run("ls /proc/%s/root/dev/snd 2>&1" % pid)
    res.check("Music plays a song through the sound card (playback only in its sandbox)",
              bool(peak) and "pcmC0D0p" in devs and "pcmC0D0c" not in devs,
              "peak %s, sandbox /dev/snd: %s" % (peak, " ".join(devs.split())))
    # the phone's volume, while the song plays: 100 %, 40 %, silence
    peaks = []
    for v in (100, 40, 0):
        vm.run(SETTINGS % ("set-property", "Volume u %d" % v))
        time.sleep(1.5)              # what is buffered is still at the old volume
        start = os.path.getsize(wav)
        time.sleep(1)
        peaks.append(audio_peak(wav, start))
    vm.run(SETTINGS % ("set-property", "Volume u 100"))
    res.check("the volume changes a song that is playing", peaks[0] > 2000 and 0 < peaks[1] < peaks[0] / 3 and peaks[2] == 0,
              "loudest sample at 100 %%, 40 %%, 0 %%: %s" % peaks)
    vm.run("rm -rf /data/user/Music/Test")


BROWSER_PAGE = (40, 300, 500, 700)
BROWSER_ADDRESS = (270, 944)     # the address bar, at the bottom on a phone
BROWSER_BAR = (200, 935, 340, 952)
BROWSER_TABS = (270, 985)        # the tabs button, without a downloads button
PAGE_GREEN = (30, 160, 90)


def browser_go(vm, address):
    """Types an address into the Browser's address bar."""
    vm.tap(*BROWSER_ADDRESS)
    wait_for(lambda: kb_height(vm) > 0, 10)
    time.sleep(1)
    vm.chord("ctrl", "a")
    vm.type_keys(address + "\n")
    wait_for(lambda: kb_height(vm) == 0, 10)


def browser_checks(vm, res, wait_screen, pid):
    port = browser_checks.port
    time.sleep(2)
    browser_go(vm, "10.0.2.2:%d/page.html" % port)
    ok, img = wait_screen("7a-browser-page.png", lambda im: near(im.mean(BROWSER_PAGE), PAGE_GREEN, 30), tries=20)
    web = web_pss_mb(vm)
    res.check("Browser opens a web page (GNOME Web, WebKitGTK)", ok and hit("/page.html"),
              "page colour %s, server asked=%s, web processes %.1f MB PSS" % (
                  tuple(round(v) for v in img.mean(BROWSER_PAGE)), hit("/page.html"), web))
    res.check("the browser's web processes fit their budget", 0 < web <= WEB_PSS_MAX_MB,
              "%.1f MB PSS (limit %d)" % (web, WEB_PSS_MAX_MB))
    ua = FAKE_AGENTS.get("/page.html", "")
    res.check("Browser asks sites for their phone pages", "Mobile" in ua and "Android" in ua,
              "User-Agent %r" % ua)

    # The phone's Back: the previous page (the start page), then home.
    green = lambda im: near(im.mean(BROWSER_PAGE), PAGE_GREEN, 30)
    time.sleep(1)
    vm.tap(*NAV_BACK)
    prev = wait_screen("7b-browser-back.png", lambda im: not green(im), tries=10)[0]
    time.sleep(1)
    vm.tap(*NAV_BACK)
    home = wait_screen("7c-browser-back-home.png", lambda im: im.brightness(WALLPAPER_BOX) > 25, tries=10)[0] and \
        bool(wait_state(vm, BROWSER_APP_ID, "background", 10))
    rc, _ = vm.run("pidof epiphany")
    res.check("Back goes to the previous web page, then home", ok and prev and home and rc == 0,
              "previous page=%s, home=%s, Browser running=%s" % (prev, home, rc == 0))


TIME_CALL = "busctl call org.tantraos.Settings /org/tantraos/Settings "


def time_checks(vm, res, results):
    """The time zone: looked up when online (from this PC, not the internet), or the user's choice."""
    def get(prop):
        out = vm.run("busctl get-property org.tantraos.Settings /org/tantraos/Settings org.tantraos.Time1 " + prop)[1].split()
        return out[-1].strip('"') if out else ""

    class Zones(http.server.BaseHTTPRequestHandler):
        answers = {"/a": "no idea", "/b": "<Response><Ip>x</Ip><TimeZone>Asia/Tokyo</TimeZone></Response>"}
        hits = []

        def log_message(self, *args):
            pass

        def do_GET(self):
            self.hits.append(self.path)
            body = self.answers.get(self.path, "").encode()
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Zones)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    host = "http://10.0.2.2:%d" % server.server_address[1]
    auto = "busctl set-property org.tantraos.Settings /org/tantraos/Settings org.tantraos.Time1 Automatic b "
    vm.run("printf 'lookup = %s/a\\nlookup = %s/b\\n' > /run/tz.conf; mount --bind /run/tz.conf /etc/tantraos/timezone.conf" % (host, host))
    vm.run(auto + "false; systemctl stop tantraos-timezone; systemctl reset-failed tantraos-timezone; " + auto + "true")
    found = wait_for(lambda: get("TimeZone") == "Asia/Tokyo", 30)
    rc, date = vm.run("date +%Z; readlink /run/tantraos-time/localtime; grep -c zone=Asia/Tokyo /data/system/settings/time.conf")
    res.check("the time zone is looked up on the internet, the next service asked if one has no answer",
              bool(found) and Zones.hits[:2] == ["/a", "/b"] and date.split() == ["JST", "/usr/share/zoneinfo/Asia/Tokyo", "1"],
              "%s; asked %s" % (" ".join(date.split()), Zones.hits))
    rc, bad = vm.run(TIME_CALL + "org.tantraos.Time1 SetTimeZone s ../../../etc/passwd 2>&1; "
                     + TIME_CALL + "org.tantraos.Time1 SetTimeZone s Asia/Nowhere 2>&1")
    rc, _ = vm.run(as_user(TIME_CALL + "org.tantraos.Time1 SetTimeZone s Asia/Kolkata"))
    n = len(Zones.hits)
    rc2, date = vm.run("date +%Z%z")
    res.check("the user's own choice of time zone turns the lookup off; unknown names are refused",
              bad.count("No such time zone") == 2 and rc == 0 and date.strip() == "IST+0530" and get("Automatic") == "false",
              "%s, automatic=%s, %s" % (date.strip(), get("Automatic"), bad.strip().replace("\n", " ")[:120]))
    launch(vm, SETTINGS_APP_ID)
    wait_for(lambda: app_window(vm, SETTINGS_APP_ID), 60)
    rc, seen = vm.run("for p in $(pidof tantraos-settings); do readlink /proc/$p/root/run/tantraos-time/localtime; done | sort -u")
    vm.run(as_user("DBUS_SESSION_BUS_ADDRESS=$(tr \"\\0\" \"\\n\" < /proc/$(pidof tantraos-settings | cut -d\" \" -f1)/environ "
                   "| sed -n s/^DBUS_SESSION_BUS_ADDRESS=//p) gapplication action %s show-page \"\\\"time\\\"\"" % SETTINGS_APP_ID))
    time.sleep(4)
    vm.screenshot(os.path.join(results, "time-settings.png"))
    res.check("apps see the phone's time zone in their sandbox", seen.strip() == "/usr/share/zoneinfo/Asia/Kolkata", seen.strip())
    vm.run("kill $(pidof tantraos-settings); umount /etc/tantraos/timezone.conf")
    vm.chord("meta_l", "h")
    server.shutdown()


def clock_format_checks(vm, res):
    """The 12-hour clock: "6:30 PM" is longer than "18:30" in the status bar. Starts at home."""
    prop = "busctl set-property org.tantraos.Settings /org/tantraos/Settings org.tantraos.Time1 Clock24 b "
    after = (STATUS_TIME_BOX[2] + 4, STATUS_TIME_BOX[1], STATUS_TIME_BOX[2] + 24, STATUS_TIME_BOX[3])
    seen = []
    for value, name in (("false", "12"), ("true", "24")):
        vm.run(as_user(prop + value))
        time.sleep(2)
        img = vm.screenshot(os.path.join(RESULTS, "50-clock-%s.png" % name))
        seen.append((vm.run("cat /run/tantraos-time/clock")[1].strip(), round(img.brightness(after))))
    saved = vm.run("sleep 1; grep clock24 /data/system/settings/time.conf")[1].strip()
    res.check("12-hour and 24-hour clock", [s[0] for s in seen] == ["12", "24"] and seen[0][1] > seen[1][1] + 5
              and saved == "clock24=1", "file and brightness after the time: %s; saved %s" % (seen, saved))


def web_suite(vm, res, results):
    """The Browser with a web site of its own (tools/testweb.py). Starts at the lock screen, no PIN."""
    import testweb
    site = testweb.Site
    host = "10.0.2.2:%d" % testweb.serve()
    wav = os.path.join(vm.run_dir, "audio.wav")
    middle = (270, 300)          # where every test page has its button

    def shot(name):
        return vm.screenshot(os.path.join(results, "web-" + name + ".png"))

    def go(path, wait=2):
        n = len(site.hits)
        browser_go(vm, host + path)
        ok = wait_for(lambda: any(h.startswith(path) for h in site.hits[n:]), 20)
        time.sleep(wait)
        return ok

    def report(name, timeout=20):
        got = wait_for(lambda: site.reports.get(name), timeout)
        return got[-1] if got else {}

    def colour(name, rgb):
        """Waits until the page is this colour."""
        return wait_for(lambda: near(shot(name).mean(BROWSER_PAGE), rgb, 30), 15)

    vm.login(400)
    wake_unlock(vm)
    time.sleep(3)
    vm.tap(*TAP_BROWSER)          # preinstalled: it has its permissions
    win = wait_for(lambda: app_window(vm, BROWSER_APP_ID), 60)
    time.sleep(4)
    shot("1-start")
    first = go("/page.html")
    res.check("Browser opens; an address on the home network needs no https",
              bool(win and first and colour("2-page", PAGE_GREEN)), "window %s, asked=%s" % (win, bool(first)))
    if not first:
        return

    f = go("/features.html") and report("features")
    f = f_page = f or {}
    res.check("web pages have live connections (WebSocket), fetch, storage and WebAssembly",
              f.get("ws") == "pong:ping" and f.get("fetch") == "true" and f.get("storage") == "v"
              and f.get("idb") == "true" and f.get("wasm") == "object", str(f))
    res.check("audio and video formats: MP4 (H.264, AAC), WebM (VP8, VP9, Opus), MP3, streaming (MSE)",
              all(f.get(k) in ("probably", "maybe") for k in ("h264", "vp9", "vp8", "mp3", "aac"))
              and f.get("mse") == "function", " ".join("%s=%s" % (k, f.get(k)) for k in ("h264", "aac", "vp9", "vp8", "mp3", "mse")))

    f = go("/grow.html") and report("grow", 60) or {}
    res.check("a page with many growing objects does not crash the web process", f.get("rounds") == "20", str(f))

    for clip, video in (("clip-h264.mp4", True), ("clip-vp8.webm", True), ("clip-vp9.webm", True), ("tone.mp3", False)):
        site.reports.pop("media", None)
        start = os.path.getsize(wav) if os.path.exists(wav) else 0
        go("/media.html?src=" + clip)
        vm.tap(270, 560 if video else 420)
        m = report("media", 25)
        shot("3-" + clip.split(".")[0])
        peak = audio_peak(wav, start)
        silent = clip in ("clip-h264.mp4", "clip-vp8.webm")
        at, after = float(m.get("at", 0)), float(m.get("after", 9))
        res.check("plays %s" % clip, "error" not in m and at > 0.6 * min(after, float(m.get("length", 99) or 99))
                  and (not video or (int(m["w"]) > 0 and int(m["lit"]) > 60)) and (silent or peak > 1000),
                  "%s, sound peak %d" % (m, peak))

    go("/links.html")
    vm.tap(*middle)
    link = colour("4-link", (40, 80, 200))
    vm.tap(*NAV_BACK)
    res.check("a tapped link opens; the phone's Back returns", bool(link and colour("4-back", (200, 120, 30))), "")

    go("/download.html")
    vm.tap(*middle)
    want = hashlib.sha256(testweb.FILE_BIN).hexdigest()
    done = wait_for(lambda: want in vm.run("sha256sum /data/user/Downloads/file.bin")[1], 20)
    shot("5-download")
    res.check("downloads go to the Downloads folder, whole", bool(done), "")

    go("/opener.html")
    vm.tap(*middle)
    pop = report("popup")
    size = report("newtab")
    shot("6-popup")
    # WebKitGTK scaled new tabs by the display's size in mm, which may be wrong or 0 (gtk-xft-dpi)
    res.check("a page in a new tab has the same size and scale as in the first",
              size.get("dpr") == f_page.get("dpr") and size.get("width") == f_page.get("width") and "dpr" in size,
              "new tab %s, first tab %s x%s" % (size, f_page.get("width"), f_page.get("dpr")))
    vm.tap(*middle)
    res.check("\"Sign in with\" windows open, answer the page and close",
              pop.get("opener") == "true" and report("opener").get("got") == "signed-in"
              and bool(colour("6-signed-in", PAGE_GREEN)), str(pop))

    go("/full.html")
    vm.tap(*middle)
    on = report("full")
    shot("7-full")
    site.reports.pop("full", None)
    vm.tap(*NAV_BACK)
    off = report("full")
    res.check("a page can fill the app's window; Back ends that",
              on.get("on") == "true" and int(on.get("height", 0)) > int(on.get("before", 9999)) and off.get("on") == "false",
              "%s, then %s" % (on, off))

    # The window follows the keyboard, also when it goes away at once.
    go("/page.html")
    sizes = []
    for _ in range(5):
        vm.tap(*BROWSER_ADDRESS)
        wait_for(lambda: kb_height(vm) > 0, 10, 0.1)
        vm.chord("esc")
        vm.tap(270, 200)
        wait_for(lambda: kb_height(vm) == 0, 10, 0.1)
        time.sleep(1.5)
        sizes.append(shot("8-keyboard").brightness(BROWSER_BAR) > 150)
    res.check("the window gets its height back every time the keyboard goes away", all(sizes), str(sizes))

    # Signing in lasts: a cookie without an expiry date too, after the app was killed.
    go("/login")
    go("/whoami")
    signed = site.cookies.get("/whoami", "")
    time.sleep(3)
    # The list against cookie banners, compiled at the first start only
    lists = "/data/appdata/%s/.cache/epiphany/adblock/" % BROWSER_APP_ID
    orphan = lists + "compiled/ContentRuleList-abcdef"
    vm.run("touch -d '2026-01-01 00:00' %s" % orphan)
    hush = hashlib.sha256(b"org/gnome/epiphany/hush.json").hexdigest()
    hush_times = "date -r %scompiled/ContentRuleList-%s +%%s && date -r %s%s.filterinfo +%%s" % (lists, hush, lists, hush)
    compiled = wait_for(lambda: vm.run(hush_times)[0] == 0, 100, 3)
    wake_unlock(vm)
    before = vm.run(hush_times)[1]
    vm.run("kill -9 $(pidof epiphany)")
    wait_for(lambda: vm.run("pidof epiphany")[0] != 0, 10)
    time.sleep(1)
    vm.chord("meta_l", "h")
    time.sleep(1)
    site.cookies.clear()
    n = len(site.hits)
    vm.tap(*TAP_BROWSER)
    tab = wait_for(lambda: "/whoami" in site.hits[n:], 40)
    again = site.cookies.get("/whoami", "")
    res.check("sign-ins and open tabs are kept when the app is killed",
              all(c in signed and c in again for c in ("sid=s3ss10n", "keep=1")) and bool(tab),
              "before %r, after %r, tab opened again=%s" % (signed, again, bool(tab)))
    time.sleep(3)
    shot("9-restored")

    vm.chord("ctrl", "shift", "n")
    wins = windows_opened(vm, BROWSER_APP_ID)
    wait_for(lambda: windows_opened(vm, BROWSER_APP_ID) > wins, 30)
    time.sleep(5)
    site.cookies.clear()
    seen = go("/whoami")
    shot("10-incognito")
    res.check("an incognito window does not see the sign-ins", bool(seen) and site.cookies.get("/whoami") == "",
              "opened=%s, cookies %r" % (bool(seen), site.cookies.get("/whoami")))

    now = vm.run(hush_times)[1]
    res.check("the list against cookie banners is not compiled again at the next start", bool(compiled) and now == before,
              "%s, then %s" % (before.split(), now.split()))
    res.check("a list left unfinished by a closed Browser is removed", vm.run("test -e %s" % orphan)[0] != 0, "")

    # Enter in the tab search with nothing found crashed libadwaita (its patch 0003).
    # Then Back closes the search and the tab overview, not the app.
    pid = vm.run("pidof epiphany")[1]
    vm.tap(*BROWSER_TABS)
    time.sleep(2)
    vm.type_keys("nosuchtab")
    time.sleep(1)
    searching = shot("11-tab-search").brightness(BROWSER_BAR) < 100
    vm.type_keys("\n")
    time.sleep(2)
    res.check("searching the tabs with no result does not crash", searching and pid and vm.run("pidof epiphany")[1] == pid,
              "pid %s, search shown=%s" % (pid, searching))
    for backs in range(1, 5):
        vm.tap(*NAV_BACK)
        time.sleep(1.5)
        if near(shot("12-after-search").mean(BROWSER_PAGE), (120, 60, 160), 30):
            break
    res.check("Back leaves the tab search and shows the page", near(shot("12-after-search").mean(BROWSER_PAGE), (120, 60, 160), 30),
              "%d times Back" % backs)
    vm.chord("meta_l", "h")
    time.sleep(1)
    time_checks(vm, res, results)
    rc, log = vm.run("coredumpctl --no-legend 2>/dev/null; dmesg | grep -i -E 'segfault|oom-kill' | tail -3")
    res.check("no crash on the way", not log.strip(), log.strip()[:200])


WEB_PSS_MAX_MB = 250


def web_pss_mb(vm):
    rc, pids = vm.run("pidof WebKitWebProcess WebKitNetworkProcess")
    return sum(pss_mb(vm, p) for p in pids.split()) if rc == 0 else 0


APP_CHECKS = {"Settings": settings_checks, "Clock": clock_checks, "Files": files_checks, "Notes": notes_checks,
              "Calendar": calendar_checks, "Gallery": gallery_checks, "Calculator": calculator_checks,
              "Weather": weather_checks, "Music": music_checks, "Browser": browser_checks}


def apps_suite(vm, res, wait_screen, is_home):
    """M1.10 GTK 4 + libadwaita apps. Starts at home, unlocked, nothing running, no PIN."""
    apps = (("Settings", TAP_SETTINGS, SETTINGS_APP_ID, "tantraos-settings", "60-settings.png"),
            ("Clock", TAP_CLOCK, CLOCK_APP_ID, "tantraos-clock", "64-clock.png"),
            ("Files", TAP_FILES, FILES_APP_ID, "tantraos-files", "67-files.png"),
            ("Notes", TAP_NOTES, NOTES_APP_ID, "tantraos-notes", "69-notes-open.png"),
            ("Calendar", TAP_CALENDAR, CALENDAR_APP_ID, "tantraos-calendar", "71-calendar.png"),
            ("Gallery", TAP_GALLERY, GALLERY_APP_ID, "tantraos-gallery", "72-gallery.png"),
            ("Calculator", TAP_CALCULATOR, CALCULATOR_APP_ID, "gnome-calculator", "75-calculator-open.png"),
            ("Weather", TAP_WEATHER, WEATHER_APP_ID, "tantraos-weather", "77-weather-open.png"),
            ("Music", TAP_MUSIC, MUSIC_APP_ID, "tantraos-music", "79-music-open.png"),
            ("Browser", TAP_BROWSER, BROWSER_APP_ID, "epiphany", "7a-browser-open.png"))
    gallery_pictures(vm)
    music_songs(vm)
    port = fake_web()
    weather_prepare(vm, port)
    browser_checks.port = port
    pss = {}
    for name, tap, app_id, binary, shot in apps:
        ok, pid = open_app(vm, res, wait_screen, name, tap, app_id, binary, shot)
        if pid:
            time.sleep(2)
            if name == "Browser":     # its first start compiles blocking lists, with up to 290 MB for a minute
                lists = "/data/appdata/%s/.cache/epiphany/adblock" % BROWSER_APP_ID
                wait_for(lambda: vm.run("ls %s/*.filterinfo && ! ls %s/compiled/ContentRuleList-??????" % (lists, lists))[0] == 0, 100, 3)
            pss[name] = pss_mb(vm, pid)
            if ok:
                APP_CHECKS[name](vm, res, wait_screen, pid)
        vm.chord("meta_l", "h")
        wait_screen("69-home-between.png", is_home, tries=10)
        if name == "Settings" and ok:
            qs_long_press_checks(vm, res, wait_screen, is_home, "running")
    print("      app PSS (MB):", ", ".join("%s %.1f" % kv for kv in pss.items()))
    res.check("apps fit the memory budget", len(pss) == len(apps)
              and all(0 < v <= APP_PSS_MAX.get(k, APP_PSS_MAX_MB) for k, v in pss.items()),
              ", ".join("%s %.1f MB" % kv for kv in pss.items())
              + " PSS (limit %d, Browser %d)" % (APP_PSS_MAX_MB, APP_PSS_MAX["Browser"]))
    vm.run("kill $(pidof tantraos-settings tantraos-clock tantraos-files tantraos-notes tantraos-calendar "
           "tantraos-gallery gnome-calculator tantraos-weather tantraos-music epiphany) 2>/dev/null; true")
    time.sleep(1)
    qs_long_press_checks(vm, res, wait_screen, is_home, "not running")
    vm.run("kill $(pidof tantraos-settings) 2>/dev/null; true")


# On-screen keyboard (tantraos-home), laid out as kb_layout_keys() does: dp sizes
# at 1.5 px per dp, rows of 10 key units across the screen less the padding.
KB_DP = 1.5
KB_PAD, KB_ROW_H, KB_GAP, KB_TERM_H = 6 * KB_DP, 46 * KB_DP, 8 * KB_DP, 38 * KB_DP
KB_LETTER_ROWS = ["qwertyuiop", "asdfghjkl", "zxcvbnm"]
KB_TERM_KEYS = ["Esc", "Tab", "Ctrl", "Alt", "-", "/", "|", "Left", "Down", "Up", "Right", "Hide"]
KB_TERM_W = [1.2, 1.2, 1.2, 1.2, 1, 1, 1, 1, 1, 1, 1, 1]


def kb_height(vm):
    """The keyboard height the shell reports, 0 if hidden."""
    rc, out = vm.run("grep -h 'tantraos-shell: keyboard height' /run/tantraos/weston.log | tail -n 1")
    m = re.search(r"height (\d+)", out)
    return int(m.group(1)) if m else 0


def kb_wanted(vm):
    rc, out = vm.run("grep -h 'tantraos-shell: keyboard wanted' /run/tantraos/weston.log | tail -n 1")
    m = re.search(r"wanted=(\d) purpose=(\d+)", out)
    return (int(m.group(1)), int(m.group(2))) if m else None


def nav_bar_h():
    """Height of the navigation bar now: 0 in gesture navigation."""
    return 0 if NAV_GESTURES else NAV_BAR_H


NAV_GESTURES = False   # set while the navigation checks switch to gesture navigation


def kb_key_xy(kb_h, row, before, w, total=10, term=False):
    """Centre of a key: row 0-3 of the layout (or "term"), key units before it and its width."""
    top = SCREEN_H - nav_bar_h() - kb_h + KB_PAD  # the keyboard sits on the navigation bar
    if row == "term":
        y = top + KB_TERM_H / 2
    else:
        y = top + (KB_TERM_H + KB_GAP if term else 0) + row * (KB_ROW_H + KB_GAP) + KB_ROW_H / 2
    unit = (SCREEN_W - 2 * KB_PAD) / max(10, total)
    x0 = (SCREEN_W - total * unit) / 2
    return x0 + (before + w / 2) * unit, y


def kb_letter_xy(kb_h, c, term=False):
    for r, keys in enumerate(KB_LETTER_ROWS):
        if c in keys:
            return kb_key_xy(kb_h, r, keys.index(c) + (1.5 if r == 2 else 0), 1, len(keys) if r < 2 else 10, term)
    if c == " ":
        return kb_key_xy(kb_h, 3, 2.5, 4, term=term)
    raise ValueError(c)


def kb_script(ident):
    """Rows of the on-screen keyboard's layout for a script: [shifted][row] = [text typed by each key]."""
    with open(os.path.join(ROOT, "userspace/home/keyboards.h"), encoding="utf-8") as f:
        text = f.read()
    part = text[text.index('{ "%s", ' % ident):].split("} },")[0]
    rows = [[k.split("|")[-1] for k in r.split()] for r in re.findall(r'"([^"]*)"', part)[3:]]
    n = len(rows) // 2
    return rows[:n], rows[n:]


def kb_script_type(vm, kb_h, ident, keys):
    """Type keys (one text each) on the layout of a script, drawn as kb_layout_keys() does."""
    levels = kb_script(ident)
    last = len(levels[0]) - 1
    h = KB_ROW_H - (5 * KB_DP if last == 3 else 0)
    top = SCREEN_H - nav_bar_h() - kb_h + KB_PAD

    def tap(row, before, w, total):
        unit = (SCREEN_W - 2 * KB_PAD) / max(10, total)
        vm.tap((SCREEN_W - total * unit) / 2 + (before + w / 2) * unit, top + row * (h + KB_GAP) + h / 2)
        time.sleep(0.3)

    for key in keys:
        level = next(lv for lv in (0, 1) if any(key in r for r in levels[lv]))
        row = next(i for i, r in enumerate(levels[level]) if key in r)
        if level:
            tap(last, 0, 1.5, len(levels[0][last]) + 3)
        total = len(levels[level][row]) + (3 if row == last else 0)
        tap(row, levels[level][row].index(key) + (1.5 if row == last else 0), 1, total)
    return lambda: tap(last + 1, 8.5, 1.5, 10)          # its Enter key


KB_GLOBE = lambda kb_h: kb_key_xy(kb_h, 3, 2.5, 1)      # on the English layout, with other languages on
KB_SHIFT = lambda kb_h, term=False: kb_key_xy(kb_h, 2, 0, 1.5, term=term)
KB_ENTER = lambda kb_h, term=False: kb_key_xy(kb_h, 3, 8.5, 1.5, term=term)


def kb_term_xy(kb_h, name):
    i = KB_TERM_KEYS.index(name)
    return kb_key_xy(kb_h, "term", sum(KB_TERM_W[:i]), KB_TERM_W[i], sum(KB_TERM_W))


def kb_type(vm, kb_h, text, term=False):
    for c in text:
        if c.isupper():
            vm.tap(*KB_SHIFT(kb_h, term))
            time.sleep(0.15)
            c = c.lower()
        vm.tap(*kb_letter_xy(kb_h, c, term))
        time.sleep(0.15)


# Navigation bar (tantraos-home): Back, Home and Recent apps, 48 dp at the bottom.
NAV_Y = SCREEN_H - NAV_BAR_H // 2
NAV_BACK, NAV_HOME, NAV_RECENTS = (105, NAV_Y), (270, NAV_Y), (435, NAV_Y)


HOME_LOG = "{ journalctl -b -o cat --no-pager; cat /run/tantraos/weston.log; } 2>/dev/null"


def nav_height(vm):
    """The navigation bar height the shell last reported (0: hidden)."""
    rc, out = vm.run("grep -h 'tantraos-shell: navigation bar height' /run/tantraos/weston.log | tail -n 1")
    m = re.search(r"height (\d+)", out)
    return int(m.group(1)) if m else -1


def navigation_suite(vm, res, wait_screen, is_home):
    """Back, Home and Recent apps: the navigation bar, then gesture navigation.
    Starts at home, unlocked, nothing running, no PIN."""
    global NAV_GESTURES
    main_page = lambda im: switch_on(im, (436, 173, 446, 185))  # Settings' main page: Wi-Fi switch track
    is_switcher = lambda img: img.brightness(WALLPAPER_BOX) < 25 and img.brightness(SW_CARD_BLANK) > 200
    rc, shown = vm.run(HOME_LOG + " | grep -c 'navigation bar shown 540x72'")
    res.check("navigation bar shown; apps end above it", nav_height(vm) == NAV_BAR_H and shown.strip() != "0",
              "shell height %d, home drew it %s times" % (nav_height(vm), shown.strip()))

    # Back: a page back in the app, then from its first page home; the app keeps running.
    vm.tap(*TAP_SETTINGS)
    win = wait_for(lambda: app_window(vm, SETTINGS_APP_ID), 60, 0.5)
    opened = wait_screen("n0-settings.png", main_page, tries=30)[0]
    time.sleep(1)
    vm.tap(*SET_VPN_ROW)
    sub = wait_screen("n1-settings-vpn.png", lambda im: not main_page(im), tries=10)[0]
    time.sleep(1)
    vm.tap(*NAV_BACK)
    popped = wait_screen("n2-back-page.png", main_page, tries=10)[0]
    res.check("Back goes back a page in the app", bool(win) and opened and sub and popped,
              "Settings=%s, VPN page=%s, main page again=%s" % (bool(win) and opened, sub, popped))
    time.sleep(1)
    vm.tap(*NAV_BACK)
    home = wait_screen("n3-back-home.png", is_home, tries=10)[0] and \
        bool(wait_state(vm, SETTINGS_APP_ID, "background", 10))
    rc, _ = vm.run("pidof tantraos-settings")
    rc2, log = vm.run("grep -c 'minimized, going home' /run/tantraos/weston.log")
    res.check("Back on an app's first page goes home; the app keeps running", home and rc == 0,
              "home=%s, Settings running=%s, minimized %s times" % (home, rc == 0, log.strip()))

    # Recent apps, and Back from it returns to the last app; Home goes home.
    vm.tap(*NAV_RECENTS)
    sw = wait_screen("n4-recents.png", is_switcher, tries=10)[0]
    vm.tap(*NAV_BACK)
    again = wait_state(vm, SETTINGS_APP_ID, "foreground", 10)
    wait_screen("n5-recents-back.png", main_page, tries=10)
    res.check("Recent apps button shows the switcher; Back returns to the app", sw and bool(again),
              "switcher=%s, Settings in front again=%s" % (sw, bool(again)))
    time.sleep(1)
    vm.tap(*NAV_HOME)
    home = wait_screen("n6-home-button.png", is_home, tries=10)[0]
    res.check("Home button goes home", home and bool(wait_state(vm, SETTINGS_APP_ID, "background", 10)),
              "home=%s, Settings %s" % (home, apps_list(vm).get(SETTINGS_APP_ID, (None, None))[1]))

    # Back hides the keyboard first, then closes the dialog, then goes home.
    vm.run("rm -rf /data/user/Kb")
    vm.tap(*TAP_FILES)
    wait_for(lambda: vm.run("pidof tantraos-files")[0] == 0, 60)
    wait_screen("n7-files.png", lambda im: im.brightness((20, 200, 520, 900)) > 150, tries=30)
    time.sleep(2)
    vm.tap(*FILES_NEW_FOLDER)
    up = wait_for(lambda: kb_height(vm) > 0, 15)
    vm.tap(*NAV_BACK)
    hidden = wait_for(lambda: kb_height(vm) == 0, 10)
    still = apps_list(vm).get(FILES_APP_ID, (None, None))[1] == "foreground"
    vm.screenshot(os.path.join(RESULTS, "n8-back-keyboard.png"))
    vm.tap(*NAV_BACK)
    closed = wait_for(lambda: (kb_wanted(vm) or (1, 0))[0] == 0, 10)
    vm.screenshot(os.path.join(RESULTS, "n9-back-dialog.png"))
    time.sleep(1)
    vm.tap(*NAV_BACK)
    home = wait_screen("na-back-files-home.png", is_home, tries=10)[0] and \
        bool(wait_state(vm, FILES_APP_ID, "background", 10))
    res.check("Back hides the keyboard, then closes the dialog, then goes home",
              bool(up) and bool(hidden) and still and bool(closed) and home,
              "keyboard up=%s, hidden=%s (Files in front=%s), dialog closed=%s, home=%s"
              % (bool(up), bool(hidden), still, bool(closed), home))

    # Gesture navigation: no bar, apps get the space back, swiping in from a side goes back.
    vm.run(SETTINGS % ("set-property", "GestureNavigation b true"))
    gone = wait_for(lambda: nav_height(vm) == 0, 10)
    NAV_GESTURES = True
    rc, out = vm.run(HOME_LOG + " | grep 'tantraos-home: navigation bar' | tail -n 1")
    res.check("gesture navigation hides the navigation bar", bool(gone) and "hidden" in out,
              "shell height %d, home: %s" % (nav_height(vm), out.strip()))
    vm.tap(*TAP_SETTINGS)
    front = wait_state(vm, SETTINGS_APP_ID, "foreground", 15)
    wait_screen("nb-gestures-settings.png", main_page, tries=20)
    time.sleep(1)
    vm.tap(*SET_VPN_ROW)
    sub = wait_screen("nc-gestures-vpn.png", lambda im: not main_page(im), tries=10)[0]
    time.sleep(1)
    vm.drag(3, 600, 200, 600, steps=8)
    popped = wait_screen("nd-swipe-back.png", main_page, tries=10)[0]
    time.sleep(1)
    vm.drag(SCREEN_W - 3, 600, SCREEN_W - 200, 600, steps=8)
    home = wait_screen("ne-swipe-back-home.png", is_home, tries=10)[0] and \
        bool(wait_state(vm, SETTINGS_APP_ID, "background", 10))
    res.check("swiping in from the left or right edge goes back",
              bool(front) and sub and popped and home,
              "Settings=%s, VPN page=%s, back a page (left edge)=%s, home (right edge)=%s"
              % (bool(front), sub, popped, home))
    vm.run(SETTINGS % ("set-property", "GestureNavigation b false"))
    back = wait_for(lambda: nav_height(vm) == NAV_BAR_H, 10)
    NAV_GESTURES = False
    res.check("buttons come back when gesture navigation is turned off", bool(back),
              "shell height %d" % nav_height(vm))
    vm.run("kill $(pidof tantraos-settings tantraos-files) 2>/dev/null; true")
    time.sleep(1)


def keyboard_suite(vm, res, wait_screen, is_home, is_terminal):
    """On-screen keyboard. Starts at home, unlocked, nothing running, no PIN."""
    kb_dark = lambda img: img.brightness((20, SCREEN_H - 150, 520, SCREEN_H - 60)) < 90

    # A GTK text field (Files, New folder) brings the keyboard up; apps end above it.
    vm.run("rm -rf /data/user/Kb")
    vm.tap(*TAP_FILES)
    started = wait_for(lambda: vm.run("pidof tantraos-files")[0] == 0, 60)
    ok, _ = wait_screen("80-kb-files.png", lambda im: im.brightness((20, 200, 520, 900)) > 150, tries=30)
    time.sleep(2)
    if not (started and ok):
        res.check("text field shows the keyboard", False, "Files did not open")
        return
    vm.tap(*FILES_NEW_FOLDER)
    up = wait_for(lambda: kb_wanted(vm) == (1, 0) and kb_height(vm) > 0, 15)
    kb_h = kb_height(vm)
    shown, img = wait_screen("81-kb-shown.png", kb_dark, tries=10)
    res.check("text field shows the keyboard", bool(up) and shown,
              "wanted %s, height %d, keyboard drawn=%s" % (kb_wanted(vm), kb_h, shown))

    # Typing on it: Shift, letters (text-input-v3 commit), Enter (key press).
    kb_type(vm, kb_h, "Kb")
    vm.tap(*KB_ENTER(kb_h))
    made = wait_for(lambda: vm.run("test -d /data/user/Kb")[0] == 0, 10)
    vm.screenshot(os.path.join(RESULTS, "82-kb-typed.png"))
    res.check("typing on the keyboard reaches the app", bool(made), "/data/user/Kb created=%s" % bool(made))

    # Hindi, turned on by the user: the globe key changes to it, and it types into the app.
    rc, bad = vm.run(SETTINGS % ("set-property", "Keyboards s '../x'") + " 2>&1")
    vm.run(as_user(SETTINGS % ("set-property", "Keyboards s hi,te")))
    lang = lambda: vm.run(HOME_LOG + " | grep 'keyboard language' | tail -n 1")[1].split()[-1:]
    wait_for(lambda: kb_wanted(vm) == (0, 0) and kb_height(vm) == 0, 10)
    vm.tap(*FILES_NEW_FOLDER)
    wait_for(lambda: kb_wanted(vm) == (1, 0) and kb_height(vm) > 0, 15)
    time.sleep(1)
    vm.tap(*KB_GLOBE(kb_height(vm)))
    hindi = wait_for(lambda: lang() == ["hi"], 10)
    time.sleep(1)
    word = ["ह", "ि", "न", "्", "द", "ी", "भ", "क्ष"]          # the last but one is behind Shift
    enter = kb_script_type(vm, kb_height(vm), "hi", word)
    vm.screenshot(os.path.join(RESULTS, "82b-kb-hindi.png"))
    enter()
    folder = "/data/user/" + "".join(word)
    typed = wait_for(lambda: vm.run("test -d '%s'" % folder)[0] == 0, 10)
    rc2, conf = vm.run("sleep 1; grep keyboards= /data/system/settings/quick.conf; ls /data/user")
    res.check("Hindi keyboard: globe key, Shift and conjuncts type into an app",
              bool(hindi) and bool(typed) and rc != 0 and "keyboards=hi,te" in conf,
              "language %s, folder made=%s, %s" % (lang(), bool(typed), " ".join(conf.split())))
    time.sleep(1)
    vm.screenshot(os.path.join(RESULTS, "82c-hindi-folder.png"))
    vm.run("rmdir '%s'" % folder)
    vm.run(as_user(SETTINGS % ("set-property", 'Keyboards s ""')))
    res.check("turned off, the keyboard is English again", bool(wait_for(lambda: lang() == ["en"], 10)), str(lang()))

    # The field is gone: the keyboard hides and the app gets its height back.
    gone = wait_for(lambda: kb_wanted(vm) == (0, 0) and kb_height(vm) == 0, 10)
    res.check("keyboard hides with the text field", bool(gone),
              "wanted %s, height %d" % (kb_wanted(vm), kb_height(vm)))
    vm.run("rm -rf /data/user/Kb")
    vm.chord("meta_l", "h")
    wait_screen("83-kb-home.png", is_home, tries=10)
    vm.run("kill $(pidof tantraos-files) 2>/dev/null; true")

    # Terminal: the keyboard with the terminal keys stays up.
    vm.tap(*TAP_TERMINAL)
    opened, _ = wait_screen("84-kb-terminal.png", is_terminal)
    up = opened and wait_for(lambda: kb_height(vm) > 300, 15)
    kb_h = kb_height(vm)
    res.check("terminal gets the keyboard with terminal keys", bool(up), "height %d" % kb_h)
    if not up:
        return
    time.sleep(1)
    # "cd" first: the terminal starts in /, which is read-only
    find = "find /data /tmp /root /home -name kbok 2>/dev/null"
    vm.run(find + " | xargs rm -f")
    kb_type(vm, kb_h, "cd", term=True)
    vm.tap(*KB_ENTER(kb_h, True))
    time.sleep(0.5)
    kb_type(vm, kb_h, "touch kbok", term=True)
    vm.tap(*KB_ENTER(kb_h, True))
    made = wait_for(lambda: vm.run(find)[1].strip() != "", 10)
    res.check("terminal takes typed keys", bool(made), "kbok created: %s" % (vm.run(find)[1].strip() or "no"))
    vm.run(find + " | xargs rm -f")

    # Ctrl latches for the next key: Ctrl, c stops a running command.
    kb_type(vm, kb_h, "cat", term=True)
    vm.tap(*KB_ENTER(kb_h, True))
    running = wait_for(lambda: vm.run("pidof cat")[0] == 0, 10)
    vm.tap(*kb_term_xy(kb_h, "Ctrl"))
    time.sleep(0.2)
    vm.tap(*kb_letter_xy(kb_h, "c", True))
    stopped = running and wait_for(lambda: vm.run("pidof cat")[0] != 0, 10)
    vm.screenshot(os.path.join(RESULTS, "85-kb-ctrl-c.png"))
    res.check("Ctrl key on the keyboard (Ctrl+C)", bool(stopped), "cat started=%s, stopped=%s" % (bool(running), bool(stopped)))

    # The hide key leaves only the terminal keys; the app grows back.
    vm.tap(*kb_term_xy(kb_h, "Hide"))
    small = wait_for(lambda: 0 < kb_height(vm) < 150, 10)
    vm.screenshot(os.path.join(RESULTS, "86-kb-collapsed.png"))
    res.check("hide key folds the keyboard to the terminal keys", bool(small), "height %d" % kb_height(vm))

    # Home hides it; the terminal keeps running.
    vm.chord("meta_l", "h")
    ok, img = wait_screen("87-kb-home.png", is_home, tries=10)
    hidden = wait_for(lambda: kb_height(vm) == 0, 10)
    res.check("keyboard hidden on the home screen", ok and bool(hidden), "height %d" % kb_height(vm))
    vm.run("kill $(pidof weston-terminal) 2>/dev/null; true")
    wait_for(lambda: not terminal_pids(vm), 10)


# Power menu (tantraos-home), drawn as draw_power_menu() does at 1.5 px per dp:
# a 280x196 dp card in the middle of the screen, two 52 dp buttons.
PM_CARD_Y = (SCREEN_H - 196 * 3 // 2) // 2
PM_POWER_OFF = (SCREEN_W // 2, PM_CARD_Y + (60 + 26) * 3 // 2)
PM_RESTART = (SCREEN_W // 2, PM_CARD_Y + (124 + 26) * 3 // 2)
PM_OUTSIDE = (SCREEN_W // 2, 150)
PM_DROPIN = "/run/systemd/system/tantraos-powerd.service.d"
POWER_CALL = "busctl --system call org.tantraos.Power /org/tantraos/Power org.tantraos.Power1 %s"


def hold_power(vm):
    vm.qmp("send-key", {"keys": [{"type": "qcode", "data": "power"}], "hold-time": 1500})


def menu_count(vm):
    rc, out = vm.run("grep -c 'tantraos-shell: power menu' /run/tantraos/weston.log")
    return int(out.strip() or 0)


VOL_BAR_END = (466, 84, 488, 89)        # the volume card's bar, filled near 100 % only


def volume_suite(vm, res, wait_screen, is_home):
    """Volume keys. Starts at home, unlocked, no PIN."""
    volume = lambda: int((re.findall(r"^u (\d+)$", qs_get(vm, "Volume")) or [-1])[0])
    control = lambda: vm.run("amixer -c 0 cget name='TantraOS Playback Volume' | grep ': values'")[1].strip()
    is_blue = lambda img: img.mean(VOL_BAR_END)[2] > 200 and img.mean(VOL_BAR_END)[0] < 160
    vm.run(SETTINGS % ("set-property", "Volume u 93"))
    # an app that plays keeps the volume (softvol can make its control again, at 100 %)
    vm.run("aplay -d 1 -f S16_LE -r 48000 -c 2 /dev/zero")
    res.check("an app that starts to play does not change the volume", control().endswith("=242,242"), control())
    vm.chord("volumeup")
    shown, img = wait_screen("88-volume.png", is_blue, tries=5)
    up = wait_for(lambda: volume() == 100, 5)
    full = control()
    res.check("volume up: louder, and shown", bool(up) and shown and full.endswith("=255,255"),
              "volume %d, sound card %s, card shown=%s" % (volume(), full, shown))
    vm.chord("volumedown")
    down = wait_for(lambda: volume() == 93, 5)
    gone, _ = wait_screen("88-volume-gone.png", lambda im: is_home(im) and not is_blue(im), tries=8)
    res.check("volume down: quieter, and the card goes away", bool(down) and gone and control() != full,
              "volume %d, sound card %s, home=%s" % (volume(), control(), gone))
    vm.qmp("send-key", {"keys": [{"type": "qcode", "data": "volumedown"}], "hold-time": 3500})
    silent = wait_for(lambda: volume() == 0, 10)
    time.sleep(1)
    res.check("holding volume down goes on to silence", bool(silent) and control().endswith("=0,0"),
              "volume %d, sound card %s" % (volume(), control()))
    vm.chord("power")
    wait_for(lambda: screen_state(vm) == "off", 10)
    vm.chord("volumeup")
    changed = wait_for(lambda: volume() == 7, 5)
    res.check("the volume keys work with the screen off, and leave it off", bool(changed) and screen_state(vm) == "off",
              "volume %d, screen %s" % (volume(), screen_state(vm)))
    vm.chord("power")
    wait_for(lambda: screen_state(vm) == "on", 10)
    time.sleep(1.5)
    vm.qmp("send-key", {"keys": [{"type": "qcode", "data": "volumeup"}], "hold-time": 3500})
    shown, _ = wait_screen("88-volume-locked.png", is_blue, tries=8)
    res.check("the volume card shows over the lock screen", shown and lock_state(vm) == "locked",
              "volume %d, %s" % (volume(), lock_state(vm)))
    time.sleep(2)
    vm.run("systemctl restart tantraos-settingsd")
    kept = wait_for(lambda: volume() == 100, 10)
    res.check("the volume is kept", bool(kept) and control().endswith("=255,255")
              and "volume=100" in vm.run("cat /data/system/settings/quick.conf")[1], "volume %d" % volume())
    vm.swipe(SCREEN_W / 2, 900, 400)
    wait_for(lambda: lock_state(vm) == "unlocked", 10)
    wait_screen("88-volume-home.png", is_home)


def power_menu_suite(vm, res, wait_screen, is_home):
    """Power menu on a long press of power. Starts at home, unlocked, no PIN."""
    # powerd runs a marker command instead of turning the phone off
    vm.run("rm -f /run/pm-off /run/pm-reboot; mkdir -p %s && printf '[Service]\\n"
           "Environment=\"TANTRAOS_POWERD_POWEROFF=touch /run/pm-off\"\\n"
           "Environment=\"TANTRAOS_POWERD_REBOOT=touch /run/pm-reboot\"\\n' > %s/test.conf"
           " && systemctl daemon-reload && systemctl restart tantraos-powerd" % (PM_DROPIN, PM_DROPIN))
    wait_for(lambda: power_get(vm, "Level") != "", 10)

    # A short press still turns the screen off; a long press opens the menu instead.
    n = menu_count(vm)
    hold_power(vm)
    opened = wait_for(lambda: menu_count(vm) > n, 10)
    red_button = (PM_POWER_OFF[0] + 100, PM_POWER_OFF[1] - 10, PM_POWER_OFF[0] + 150, PM_POWER_OFF[1] + 10)
    is_menu = lambda img: img.mean(red_button)[0] > 150 and img.mean(red_button)[1] < 100
    shown, img = wait_screen("90-power-menu.png", is_menu, tries=10)
    res.check("holding power opens the power menu", bool(opened) and shown and screen_state(vm) == "on"
              and lock_state(vm) == "unlocked",
              "logged=%s, drawn=%s, screen %s, %s" % (bool(opened), shown, screen_state(vm), lock_state(vm)))

    vm.tap(*PM_OUTSIDE)
    closed, img = wait_screen("91-power-menu-closed.png", is_home, tries=10)
    res.check("tapping outside closes the power menu", closed,
              "wallpaper brightness %.0f" % img.brightness(WALLPAPER_BOX))

    # Restart, from the menu over an unlocked phone.
    hold_power(vm)
    wait_screen("92-power-menu-again.png", is_menu, tries=10)
    vm.tap(*PM_RESTART)
    restarted = wait_for(lambda: vm.run("test -e /run/pm-reboot")[0] == 0, 10)
    res.check("Restart in the power menu restarts", bool(restarted) and vm.run("test -e /run/pm-off")[0] != 0,
              "powerd ran the restart command=%s" % bool(restarted))

    # A short press locks and turns the screen off, which closes the menu.
    vm.chord("power")
    off = wait_for(lambda: screen_state(vm) == "off" and lock_state(vm) == "locked", 10)
    vm.chord("power")
    on = wait_for(lambda: screen_state(vm) == "on", 10)
    res.check("short press still turns the screen off", bool(off) and bool(on),
              "off and locked=%s, on again=%s" % (bool(off), bool(on)))

    # Power off, from the menu over the lock screen.
    time.sleep(1.5)
    hold_power(vm)
    shown, img = wait_screen("93-power-menu-locked.png", is_menu, tries=10)
    vm.tap(*PM_POWER_OFF)
    turned_off = wait_for(lambda: vm.run("test -e /run/pm-off")[0] == 0, 10)
    res.check("power menu over the lock screen powers off", shown and bool(turned_off) and lock_state(vm) == "locked",
              "drawn=%s, powerd ran the power-off command=%s, %s" % (shown, bool(turned_off), lock_state(vm)))

    # Only the home screen may ask: the phone's user from a shell (or an app) is refused.
    rc, out = vm.run(as_user(POWER_CALL % "PowerOff") + " 2>&1")
    vm.run("rm -f /run/pm-off")
    res.check("only the home screen may power off or restart", rc != 0 and "denied" in out.lower(),
              "PowerOff as user: rc=%d %s" % (rc, out.strip()[-80:]))

    vm.run("rm -rf %s /run/pm-off /run/pm-reboot; systemctl daemon-reload; systemctl restart tantraos-powerd"
           % PM_DROPIN)
    # back to the unlocked home screen: power (closes the menu, screen off), power, swipe
    vm.chord("power")
    wait_for(lambda: screen_state(vm) == "off", 10)
    vm.chord("power")
    wait_for(lambda: screen_state(vm) == "on", 10)
    time.sleep(1.5)
    vm.swipe(SCREEN_W / 2, 900, 400)
    unlocked = wait_for(lambda: lock_state(vm) == "unlocked", 10)
    home, _ = wait_screen("94-power-menu-home.png", is_home)
    res.check("back home after the power menu", bool(unlocked) and home, "%s, home=%s" % (lock_state(vm), home))


# Charging screen (tantraos-charger-ui) at 540x1080: a 168x300 px battery whose
# top is at y = 282, filled from y = 568 up by the level.
CH_FILL_LOW = (230, 548, 310, 562)    # filled at 10 % and more
CH_FILL_MID = (230, 500, 310, 540)    # filled at 42 %
CH_SWEEP = (200, 300, 240, 450)       # above the level: the charging sweep


def charger_log(vm):
    return vm.run("journalctl -o cat -u charger-ui-test")[1]


def charger_ui_suite(vm, res, wait_screen, is_home):
    """Charger mode's screen, run in place of the shell. Starts and ends at home, unlocked."""
    rc, _ = vm.run("modprobe test_power")
    set_battery(vm, ac_online="on", battery_status="charging", battery_capacity=42)
    vm.run("systemctl stop tantraos-shell")
    vm.run("systemd-run --unit=charger-ui-test -p Environment=TANTRAOS_CHARGER_SHOW_S=8 "
           "/usr/bin/tantraos-charger-ui")
    on = wait_for(lambda: "screen on" in charger_log(vm), 15)
    time.sleep(1)
    shots = []
    for i in range(3):
        shots.append(vm.screenshot(os.path.join(RESULTS, "95-charger-%d.png" % i)))
        time.sleep(0.4)
    r, g, b = shots[0].mean(CH_FILL_MID)
    sweeps = [round(sum(im.mean(CH_SWEEP))) for im in shots]
    res.check("charging screen shows the battery level", bool(on) and g > 150 and r < 120,
              "screen on=%s, fill colour (%.0f, %.0f, %.0f)" % (bool(on), r, g, b))
    res.check("charging animation moves", len(set(sweeps)) > 1, "sweep area brightness %s" % sweeps)

    off = wait_for(lambda: "screen off" in charger_log(vm), 15)
    vm.chord("power")
    again = wait_for(lambda: charger_log(vm).count("screen on") >= 2, 10)
    res.check("charging screen turns off, power key shows it again", bool(off) and bool(again),
              "off=%s, on again=%s" % (bool(off), bool(again)))

    set_battery(vm, battery_capacity=10)
    time.sleep(2)
    img = vm.screenshot(os.path.join(RESULTS, "96-charger-low.png"))
    r, g, b = img.mean(CH_FILL_LOW)
    res.check("charging screen follows the level (low: red)", r > 180 and g < 130,
              "fill colour (%.0f, %.0f, %.0f)" % (r, g, b))
    rc, pss = vm.run("grep ^Pss: /proc/$(systemctl show -p MainPID --value charger-ui-test)/smaps_rollup")
    print("      charger UI PSS:", pss.strip())

    vm.run("systemctl stop charger-ui-test; rmmod test_power; systemctl start tantraos-shell")
    locked = wait_for(lambda: lock_state(vm) == "locked", 60)
    # the new home screen draws its lock screen first
    wait_screen("97-charger-lock.png", lambda im: im.brightness(WALLPAPER_BOX) > 25, tries=30)
    unlocked = False
    for _ in range(2):
        vm.swipe(SCREEN_W / 2, 900, 400)
        unlocked = wait_for(lambda: lock_state(vm) == "unlocked", 10)
        if unlocked:
            break
    home, _ = wait_screen("97-charger-home.png", is_home, tries=30)
    res.check("shell back after the charging screen", bool(locked) and bool(unlocked) and home,
              "locked=%s, unlocked=%s, home=%s" % (bool(locked), bool(unlocked), home))


def wakelocks(vm):
    return vm.run("cat /sys/power/wake_lock")[1].split()


def powerd_log(vm):
    return vm.run("journalctl -o cat -u tantraos-powerd --since @$(cat /tmp/sp-start)")[1]


def suspend_suite(vm, res, wait_screen, is_home):
    """Suspend: the screen wakelock, and a real suspend woken by the RTC. Starts and ends at home."""
    vm.run("date +%s > /tmp/sp-start; systemctl restart tantraos-powerd")
    up = wait_for(lambda: "tantraos-powerd ready" in powerd_log(vm), 15)
    log = powerd_log(vm)
    on_lock = "tantraos-screen" in wakelocks(vm)
    vm.chord("power")
    off = wait_for(lambda: screen_state(vm) == "off" and "tantraos-screen" not in wakelocks(vm), 10)
    vm.chord("power")
    back = wait_for(lambda: screen_state(vm) == "on" and "tantraos-screen" in wakelocks(vm), 10)
    res.check("screen wakelock follows the screen", bool(up) and on_lock and bool(off) and bool(back),
              "held while on=%s, released when off=%s, held again=%s; locks now %s"
              % (on_lock, bool(off), bool(back), wakelocks(vm)))
    res.check("QEMU image does not suspend (power.conf)", "suspend off" in log,
              [l for l in log.splitlines() if "suspend" in l][-1:] or "no suspend line")

    # Suspend on: the screen goes off and powerd suspends. With pm_test=freezer the
    # kernel freezes every task, waits 5 s and thaws them, without suspending
    # devices: virtio-gpu loses its display across a real suspend in QEMU, and
    # QEMU's keyboard could not wake it anyway.
    rc, n0 = vm.run("echo freezer > /sys/power/pm_test && cat /sys/power/suspend_stats/success")
    vm.run("mkdir -p %s && printf '[Service]\\nEnvironment=TANTRAOS_POWERD_SUSPEND=yes\\n"
           "Environment=TANTRAOS_POWERD_RESUME_GRACE_S=120\\n' > %s/suspend.conf && systemctl daemon-reload"
           " && date +%%s > /tmp/sp-start && systemctl restart tantraos-powerd" % (PM_DROPIN, PM_DROPIN))
    wait_for(lambda: "suspend on" in powerd_log(vm), 15)
    vm.chord("power")
    resumed = wait_for(lambda: "resumed after" in powerd_log(vm), 60, 2)
    log = powerd_log(vm)
    rc, n1 = vm.run("cat /sys/power/suspend_stats/success")
    m = re.search(r"resumed after .*", log)
    done = int(n1.strip() or 0) - int(n0.strip() or 0)
    res.check("screen off: the phone suspends (kernel test mode)", "suspending (" in log and bool(m) and done >= 1,
              "%s; kernel suspends %d" % (m.group(0) if m else [l for l in log.splitlines() if "suspend" in l][-2:],
                                          done))

    vm.chord("power")  # within the grace time: screen on, and its wakelock
    on = wait_for(lambda: screen_state(vm) == "on" and "tantraos-screen" in wakelocks(vm), 10)
    vm.run("rm -rf %s; echo none > /sys/power/pm_test; systemctl daemon-reload; systemctl restart tantraos-powerd"
           % PM_DROPIN)
    time.sleep(1.5)
    vm.swipe(SCREEN_W / 2, 900, 400)
    unlocked = wait_for(lambda: lock_state(vm) == "unlocked", 10)
    home, _ = wait_screen("98-after-suspend.png", is_home)
    res.check("screen comes back after the suspend", bool(on) and bool(unlocked) and home,
              "screen on with its wakelock=%s, unlocked=%s, home=%s" % (bool(on), bool(unlocked), home))


# M1.11 app registry. Icon corners: the top-left of an icon's gradient, clear of its glyph.
SLOT2_CORNER = (176, 302, 194, 314)  # grid slot 2 (Files)
SLOT11_CORNER = (301, 596, 319, 608)  # grid slot 11 (first placeholder: Store)
DATA_APPS = "/data/apps/share/applications"
TEST_DESKTOP = """[Desktop Entry]
Type=Application
Name=Registry Test
Exec=touch m111-launched %U
X-TantraOS-Colors=#ff00ff;#ff00ff
"""


def unsigned_module():
    """The image's efivarfs module with its signature cut off."""
    mods = os.path.join(ROOT, "out", "target", "lib", "modules")
    path = subprocess.run(["find", mods, "-name", "efivarfs.ko"], capture_output=True, text=True).stdout.split()[0]
    raw = open(path, "rb").read()
    magic = b"~Module signature appended~\n"
    if not raw.endswith(magic):
        raise RuntimeError("module in the image is not signed")
    sig_len = struct.unpack(">I", raw[-len(magic) - 4:-len(magic)])[0]
    raw = raw[:len(raw) - len(magic) - 12 - sig_len]
    return raw


def hardening_suite(vm, res):
    """M3.6: kernel hardening, lockdown, signed modules, firewall, no developer tools."""
    rc, out = vm.run("cat /sys/kernel/security/lockdown; test -e /dev/mem && echo devmem; "
                     "dmesg | grep -o 'heap alloc:on, heap free:on'; dmesg | grep -c 'KASLR disabled'; "
                     "cd /proc/sys; cat kernel/kptr_restrict kernel/dmesg_restrict kernel/yama/ptrace_scope "
                     "kernel/unprivileged_bpf_disabled fs/protected_regular fs/protected_fifos; cd /")
    lines = out.split("\n")
    flat = " ".join(out.split())
    res.check("kernel locked down (integrity), no /dev/mem",
              "[integrity]" in lines[0] and "devmem" not in out, lines[0].strip())
    res.check("kernel hardening active (memory zeroing, KASLR, restrictions)",
              "heap alloc:on, heap free:on" in out and flat.endswith("0 2 1 1 2 2 2"), flat)

    # A module whose signature has been removed must not load; the signed one must
    b64 = base64.b64encode(unsigned_module()).decode()
    vm.run("rm -f /tmp/unsigned.b64")
    for i in range(0, len(b64), 1024):
        vm.run("printf '%%s' '%s' >> /tmp/unsigned.b64" % b64[i:i + 1024])
    rc, out = vm.run("base64 -d /tmp/unsigned.b64 > /tmp/unsigned.ko && insmod /tmp/unsigned.ko 2>&1; "
                     "echo unsigned=$?; modprobe efivarfs 2>&1; echo signed=$?; rm -f /tmp/unsigned.*")
    refused = re.search(r"unsigned=(\d+)", out)
    loaded = re.search(r"(?<!un)signed=(\d+)", out)
    res.check("only signed kernel modules load",
              bool(refused and loaded) and refused.group(1) != "0" and loaded.group(1) == "0",
              " ".join(out.split()))

    rc, out = vm.run("systemctl is-active tantraos-firewall; nft list chain inet filter input | grep -o 'policy [a-z]*'")
    res.check("firewall drops inbound connections", out.split() == ["active", "policy", "drop"], " ".join(out.split()))

    rc, out = vm.run("for t in gcc cc c++ gdb strace ltrace perf valgrind; do command -v $t; done; true")
    res.check("no compilers or debuggers in the image", out.strip() == "", out.strip() or "none")


def storage_status(vm):
    rc, out = vm.run("tantraos-pin status")
    for line in out.splitlines():
        if line.startswith("storage "):
            return line.split()[1]
    return "?"


def storage_suite(vm, res):
    """M3.3: /data/user and /data/appdata are fscrypt-encrypted; the key is in the kernel
    only after the first unlock. Runs on first boot, before anyone has unlocked."""
    st = storage_status(vm)
    rc, names = vm.run("command ls /data/user | cat")
    hidden = "Documents" not in names and len(names.split()) == 5
    res.check("user data encrypted and locked before the first unlock", st == "locked" and hidden,
              "storage %s, /data/user: %s" % (st, " ".join(names.split())[:70]))
    rc, out = vm.run("command ls -l /data/system/lock/device.key /data/system/lock/storage.key | cut -c1-10; "
                     "cut -d' ' -f1,5 /data/system/lock/storage.key; "
                     "%s 2>&1 || echo user-cannot-read" % as_user("cat /data/system/lock/storage.key"))
    flat = " ".join(out.split())
    res.check("storage key wrapped, root-only", flat.startswith("-rw------- -rw------- v1 none") and
              flat.endswith("user-cannot-read"), flat[:90])
    rc, out = vm.run(as_user("tantraos-pin check </dev/null"), timeout=120)
    st = storage_status(vm)
    rc2, names = vm.run("command ls /data/user | cat")
    res.check("first unlock (no PIN) opens the user data", out.strip() == "none" and st == "unlocked"
              and "Documents" in names.split(), "check %r, storage %s, /data/user: %s"
              % (out.strip(), st, " ".join(names.split())))
    rc, out = vm.run("cat /sys/fs/f2fs/$(basename $(findmnt -n -o SOURCE /data))/features")
    res.check("data filesystem has the encrypt feature", "encryption" in out, " ".join(out.split())[:90] or "missing")


def as_user(cmd):
    """cmd (no single quotes) run in the guest as the phone's user."""
    return "su -s /bin/sh -c '%s' user" % cmd


def owner(path):
    return "command ls -ld %s | awk '{ print $3, $1 }'" % path


def user_suite(vm, res):
    """M3.1: shell, home screen and session services run as "user"; root-only things stay root's."""
    rc, out = vm.run("for p in weston tantraos-home tantraos-notifyd; do "
                     "echo $p=$(awk '/^Uid/ { print $2 }' /proc/$(pidof -s $p)/status); done; "
                     "%s; %s" % (owner("/run/tantraos-bus/bus"), owner("/run/tantraos")))
    flat = " ".join(out.split())
    res.check("shell and session run as the phone user (uid 1000)",
              flat == "weston=1000 tantraos-home=1000 tantraos-notifyd=1000 user srw------- user drwx------", flat)

    rc, out = vm.run("%s; %s; %s && echo writable; rm -f /data/user/.t; %s || echo system-protected"
                     % (owner("/data/user"), owner("/data/user/Documents"), as_user("touch /data/user/.t"),
                        as_user("touch /data/system/.t 2>/dev/null")))
    flat = " ".join(out.split())
    res.check("user owns /data/user, not /data/system",
              flat == "user drwx------ user drwxr-xr-x writable system-protected", flat)

    # The PIN hash is root's; the user's tools reach the PIN service through its socket
    rc, out = vm.run("%s || echo unreadable; %s; echo rc=$?"
                     % (as_user("cat /data/system/lock/pin >/dev/null 2>&1"), as_user("tantraos-pin status </dev/null")))
    flat = " ".join(out.split())
    res.check("PIN: hash unreadable by the user, service answers it",
              flat.startswith("unreadable") and ("none" in flat or "set" in flat) and "rc=0" in flat, flat)

    # tantraos-appd only moves the caller's own children
    rc, out = vm.run(as_user("dbus-send --system --print-reply --dest=org.tantraos.AppScopes /org/tantraos/AppScopes "
                             "org.tantraos.AppScopes1.Start string:test uint32:1 2>&1") + "; echo rc=$?")
    flat = " ".join(out.split())
    res.check("app scopes: refuses another process", "not a child" in flat and "rc=0" not in flat, flat)


SANDBOX_PROBE = """echo home=$HOME
touch $HOME/f && echo own-data-writable
echo apps=$(ls /data/appdata)
test -e /data/appdata/org.test.Other/secret && echo other-visible || echo other-hidden
test -e /data/system && echo system-visible || echo system-hidden
test -w /data/user/Documents && touch /data/user/.probe && rm /data/user/.probe && echo user-files-rw || echo user-files-none
touch /etc/probe 2>/dev/null && echo etc-writable || echo etc-readonly
touch /var/probe 2>/dev/null && echo landlock-off || echo landlock-on
echo t > /var/tmp/probe && cmp /var/tmp/probe $HOME/.tmp/probe && echo temp-on-storage
kill -0 1 2>/dev/null && echo signal-allowed || echo signal-denied
echo procs=$(ls /proc | grep -c ^[0-9])
grep -E ^Seccomp: /proc/self/status | tr -d [:space:]; echo
grep -E ^NoNewPrivs: /proc/self/status | tr -d [:space:]; echo
echo nets=$(tail -n +3 /proc/net/dev | cut -d: -f1 | tr -d [:blank:] | tr [:space:] ,)
"""


# Interfaces every network namespace has: loopback and tunnel placeholders
LOCAL_IFS = {"", "lo", "sit0", "tunl0", "ip6tnl0", "gre0", "ip6gre0", "ip_vti0", "ip6_vti0"}


def offline(ifaces):
    return set(ifaces) <= LOCAL_IFS


def sandbox_suite(vm, res):
    """M3.4: what an app sees and may do inside tantraos-app-run's sandbox."""
    d = "/data/appdata/org.test.Probe"
    vm.run("mkdir -p %s /data/appdata/org.test.Other && echo s > /data/appdata/org.test.Other/secret && "
           "chown -R user:user %s /data/appdata/org.test.Other" % (d, d))
    write_guest_file(vm, d + "/probe.sh", SANDBOX_PROBE)
    vm.run("chown user:user %s/probe.sh" % d)
    run = "/usr/libexec/tantraos/tantraos-app-run org.test.Probe %s \"sh %s/probe.sh\" 2>&1"
    rc, out = vm.run(as_user(run % ("\"\"", d)), timeout=60)
    got = dict(l.split("=", 1) if "=" in l else (l, "") for l in out.split())
    want = {"home=/data/appdata/org.test.Probe": True, "own-data-writable": True, "apps=org.test.Probe": True,
            "other-hidden": True, "system-hidden": True, "user-files-none": True, "etc-readonly": True,
            "landlock-on": True, "temp-on-storage": True, "signal-denied": True, "Seccomp:2": True, "NoNewPrivs:1": True}
    lines = set(l.strip() for l in out.split("\n"))
    missing = [k for k in want if k not in lines]
    nets = [l[5:] for l in lines if l.startswith("nets=")]
    if not nets or not offline(nets[0].split(",")):
        missing.append("no network (%s)" % (nets[0] if nets else "?"))
    procs = got.get("procs", "?")
    res.check("app sandbox: own data only, read-only system, Landlock, seccomp",
              not missing and procs.isdigit() and int(procs) <= 8,  # the probe and its pipeline, not the system
              "missing %s; %s processes visible" % (missing or "none", procs))
    # An app that turns its /var/tmp folder into a link must not reach another app's data with it.
    write_guest_file(vm, d + "/link.sh", "ls /var/tmp/secret 2>&1 | sed s/^/seen=/\necho done\n")
    vm.run("rm -rf %s/.tmp; ln -s /data/appdata/org.test.Other %s/.tmp; chown -h user:user %s/.tmp %s/link.sh" % (d, d, d, d))
    rc, out = vm.run(as_user((run % ("\"\"", d)).replace("probe.sh", "link.sh")), timeout=60)
    res.check("app sandbox: a link as temporary folder leads nowhere", "done" in out and "No such file" in out, " ".join(out.split()))
    vm.run("rm %s/.tmp" % d)
    rc, out = vm.run(as_user(run % ("\"user-files;network\"", d)), timeout=60)
    nets = [l for l in out.split() if l.startswith("nets=")]
    res.check("app sandbox: user-files and network open /data/user and the network",
              "user-files-rw" in out and nets and not offline(nets[0][5:].split(",")),
              " ".join(l for l in out.split() if l.startswith("user-files")) + " " + " ".join(nets))
    vm.run("rm -rf %s /data/appdata/org.test.Other" % d)

    # M3.5: the permission store checks what it is given
    bad = []
    for args in ("string:../x string:network string:allow", "string:org.test.X string:root string:allow",
                 "string:org.test.X string:network string:maybe"):
        rc, out = vm.run(as_user("dbus-send --system --print-reply --dest=org.tantraos.AppScopes "
                                 "/org/tantraos/Permissions org.tantraos.Permissions1.Set " + args + " 2>&1"))
        if "InvalidArgs" not in out:
            bad.append(args)
    rc, out = vm.run(as_user("dbus-send --system --print-reply --dest=org.tantraos.AppScopes /org/tantraos/Permissions "
                             "org.tantraos.Permissions1.Set string:org.test.X string:camera string:deny >/dev/null") +
                     "; grep org.test.X /data/system/permissions/grants; ls -ld /data/system/permissions | cut -c1-10; " +
                     as_user("dbus-send --system --print-reply --dest=org.tantraos.AppScopes /org/tantraos/Permissions "
                             "org.tantraos.Permissions1.Set string:org.test.X string:camera string:ask >/dev/null") +
                     "; grep -c org.test.X /data/system/permissions/grants")
    flat = " ".join(out.split())
    res.check("permission store: validated, root-only file, forgets on ask",
              not bad and flat == "org.test.X camera deny drwx------ 0", "rejected bad input: %s; %s"
              % ("all" if not bad else "not " + ", ".join(bad), flat))


def write_guest_file(vm, path, text):
    """Writes text (no single quotes) to path in the guest, atomically, as an installer would."""
    body = text.replace("%", "%%").replace("\n", "\\n")
    return vm.run("printf '%s' > %s.tmp && mv %s.tmp %s" % (body, path, path, path))[0] == 0


def magenta(img, box):
    r, g, b = img.mean(box)
    return r > 180 and b > 180 and g < 90


def amber(img, box):
    r, g, b = img.mean(box)
    return r > 180 and g > 120 and b < 110


def registry_suite(vm, res, wait_screen, is_home):
    """M1.11: apps come from .desktop files; installed ones appear and go without a restart."""
    rc, out = vm.run("cd /usr/share/applications && echo *.desktop; cd; test ! -e /etc/tantraos/apps.conf || echo OLD-CONF")
    ids = sorted(l[:-8] for l in out.split() if l.endswith(".desktop"))
    # the system's own apps: Settings and the terminal; every other app is a package
    res.check("system apps are .desktop files", rc == 0 and ids == SYSTEM_APP_IDS and "OLD-CONF" not in out,
              ", ".join(ids))

    ok, img = wait_screen("80-registry-before.png", lambda i: is_home(i) and amber(i, SLOT2_CORNER))
    slot11_before = img.mean(SLOT11_CORNER)
    res.check("home screen layout from home-layout.conf", ok and not magenta(img, SLOT11_CORNER),
              "slot 2 %s, slot 11 %s" % (tuple(round(v) for v in img.mean(SLOT2_CORNER)),
                                        tuple(round(v) for v in slot11_before)))

    # Install an app: its file appears in the data directory.
    # apps run in their sandbox (M3.4): the marker lands in the app's own data directory
    vm.run("rm -f /data/appdata/org.example.Test/m111-launched")
    write_guest_file(vm, DATA_APPS + "/org.example.Test.desktop", TEST_DESKTOP)
    ok, img = wait_screen("81-registry-installed.png", lambda i: magenta(i, SLOT11_CORNER))
    res.check("installed app appears without restart", ok,
              "slot 11 colour %s" % (tuple(round(v) for v in img.mean(SLOT11_CORNER)),))
    vm.tap(*TAP_STORE)  # the installed app takes the first placeholder's place
    ok = wait_for(lambda: vm.run("test -e /data/appdata/org.example.Test/m111-launched")[0] == 0, 10)
    res.check("installed app launches (Exec, field codes dropped)", ok)
    wait_screen("82-registry-home.png", is_home, tries=6)

    # A file in the data directory with the same id hides an app (Files: since
    # it is a package, its own file is set aside first, and put back after)
    vm.run("cp %s/org.tantraos.apps.Files.desktop /tmp/files.desktop" % DATA_APPS)
    write_guest_file(vm, DATA_APPS + "/org.tantraos.apps.Files.desktop",
                     "[Desktop Entry]\nType=Application\nName=Files\nExec=tantraos-files\nHidden=true\n")
    ok, img = wait_screen("83-registry-hidden.png", lambda i: not amber(i, SLOT2_CORNER))
    res.check("Hidden=true in /data hides an app", ok,
              "slot 2 colour %s" % (tuple(round(v) for v in img.mean(SLOT2_CORNER)),))

    # Uninstall both: back to the original home screen.
    vm.run("rm -f %s/org.example.Test.desktop /tmp/m111-launched; mv /tmp/files.desktop %s/org.tantraos.apps.Files.desktop"
           % (DATA_APPS, DATA_APPS))
    ok, img = wait_screen("84-registry-removed.png",
                          lambda i: amber(i, SLOT2_CORNER) and not magenta(i, SLOT11_CORNER))
    after = img.mean(SLOT11_CORNER)
    same = all(abs(x - y) < 12 for x, y in zip(after, slot11_before))
    res.check("removed apps disappear, layout restored", ok and same,
              "slot 11 %s, was %s" % (tuple(round(v) for v in after), tuple(round(v) for v in slot11_before)))


# App packages (apps/README.md): the system's own apps, and those it brings as packages
SYSTEM_APP_IDS = ["org.freedesktop.weston.wayland-terminal", "org.tantraos.apps.Settings"]
PREINSTALLED = ["org.gnome.Calculator", "org.tantraos.apps.Browser", "org.tantraos.apps.Calendar",
                "org.tantraos.apps.Clock", "org.tantraos.apps.Files", "org.tantraos.apps.Gallery",
                "org.tantraos.apps.Music", "org.tantraos.apps.Notes", "org.tantraos.apps.Weather"]
PKG_APP = "org.example.Hello"
# a shell-script app: the same package works on any CPU's phone once packed for it
PKG_SCRIPT = """#!/bin/sh
# proves its sandbox: its files at /app (read-only), found through PATH
{ echo "version=%s"; echo "path=$(command -v hello)"; touch /app/x 2>/dev/null && echo app-writable || echo app-read-only; } > launched.tmp
mv launched.tmp launched
exec sleep 600
"""
PKG_DESKTOP = """[Desktop Entry]
Type=Application
Name=Hello
Exec=hello
X-TantraOS-Colors=#ff00ff;#ff00ff
X-TantraOS-Access=system-bus
"""


def push_file(vm, data, path):
    """Copies bytes into the guest over the serial console, in pieces."""
    b64 = base64.b64encode(data).decode()
    vm.run("rm -f /tmp/push.b64")
    for i in range(0, len(b64), 2000):
        vm.run("printf %%s %s >> /tmp/push.b64" % b64[i:i + 2000])
    return vm.run("base64 -d /tmp/push.b64 > %s && rm -f /tmp/push.b64" % path)[0] == 0


def make_package(tmp, key, version, arch):
    tree = os.path.join(tmp, "tree-" + version)
    os.makedirs(tree + "/bin")
    os.makedirs(tree + "/share/applications")
    with open(tree + "/bin/hello", "w") as f:
        f.write(PKG_SCRIPT % version)
    os.chmod(tree + "/bin/hello", 0o755)
    with open(tree + "/share/applications/%s.desktop" % PKG_APP, "w") as f:
        f.write(PKG_DESKTOP)
    out = os.path.join(tmp, "hello-%s-%s.tapp" % (version, os.path.basename(key)))
    subprocess.run([sys.executable, os.path.join(ROOT, "tools", "tapp.py"), "pack", "--id", PKG_APP, "--name", "Hello",
                    "--version", version, "--arch", arch, "--key", key, tree, out], check=True,
                   stdout=subprocess.DEVNULL)
    return open(out, "rb").read()


def packages_suite(vm, res, wait_screen, is_home):
    """Apps are packages built apart from the system: preinstalled at the first
    boot, installed, updated and removed with tantraos-app, run from /app."""
    rc, out = vm.run("tantraos-app list")
    listed = {l.split()[0]: l.split()[-1] for l in out.splitlines() if len(l.split()) == 3}
    res.check("the system's app packages are installed at first boot",
              sorted(listed) == PREINSTALLED and set(listed.values()) == {"preinstall"}, out)
    rc, out = vm.run("ls /usr/share/tantraos/preinstall | wc -l; ls /usr/bin | grep -c "
                     "'tantraos-clock\\|tantraos-notes\\|gnome-calculator'")
    res.check("their packages are in the system, their programs are not", out.split() == ["9", "0"], out)
    rc, out = vm.run("systemctl is-active tantraos-app-preinstall; tantraos-app preinstall; echo rc=$?")
    res.check("preinstall at the next boot has nothing to do", out.split() == ["active", "rc=0"], out)

    arch = vm.run("uname -m")[1].strip()
    arch = "aarch64" if arch == "aarch64" else "arm"
    tmp = tempfile.mkdtemp(prefix="tapp-")
    key, other = os.path.join(tmp, "dev.pem"), os.path.join(tmp, "other.pem")
    for k in (key, other):
        subprocess.run(["openssl", "genpkey", "-algorithm", "ed25519", "-out", k], check=True)
    pkgs = {"1": make_package(tmp, key, "1", arch), "2": make_package(tmp, key, "2", arch),
            "evil": make_package(tmp, other, "3", arch)}
    for name, data in pkgs.items():
        push_file(vm, data, "/tmp/hello-%s.tapp" % name)

    vm.run("rm -rf /data/appdata/" + PKG_APP)
    rc, out = vm.run("tantraos-app install /tmp/hello-1.tapp")
    ok, img = wait_screen("85-package-installed.png", lambda i: magenta(i, SLOT11_CORNER))
    res.check("an installed package appears on the home screen", rc == 0 and ok, out)
    time.sleep(1)
    vm.tap(*TAP_STORE)
    launched = "/data/appdata/%s/launched" % PKG_APP
    ok = wait_for(lambda: vm.run("test -e " + launched)[0] == 0, 15)
    rc, out = vm.run("cat " + launched)
    res.check("it runs from /app, read-only, found through PATH",
              ok and out.split() == ["version=1", "path=/app/bin/hello", "app-read-only"], out)
    rc, out = vm.run("cat %s/%s.desktop" % (DATA_APPS, PKG_APP))
    res.check("system-only keys are dropped from its .desktop file", "X-TantraOS-Access" not in out, out)
    vm.chord("meta_l", "h")
    wait_screen("86-package-home.png", is_home, tries=6)
    stop_hello = "kill $(pidof sleep) 2>/dev/null; true"  # the image has no pkill
    vm.run(stop_hello + "; rm -f " + launched)

    rc, out = vm.run("tantraos-app install /tmp/hello-2.tapp")
    time.sleep(2)  # the home screen reloads its apps when the .desktop file changes
    vm.tap(*TAP_STORE)
    ok = wait_for(lambda: vm.run("test -e " + launched)[0] == 0, 15)
    rc2, out2 = vm.run("cat " + launched)
    res.check("an update replaces it, its data kept", rc == 0 and "updated" in out and "version=2" in out2,
              out + " / " + out2)
    vm.chord("meta_l", "h")
    wait_screen("87-package-updated.png", is_home, tries=6)
    vm.run(stop_hello)
    rc, out = vm.run("tantraos-app install /tmp/hello-1.tapp 2>&1")
    rc2, out2 = vm.run("tantraos-app install /tmp/hello-evil.tapp 2>&1")
    res.check("downgrades and other developers' updates are refused",
              rc != 0 and "older" in out and rc2 != 0 and "another developer" in out2, out + " / " + out2)
    rc, out = vm.run("tantraos-app remove %s && test ! -e /data/apps/%s && test ! -e /data/appdata/%s"
                     % ((PKG_APP,) * 3))
    ok, img = wait_screen("88-package-removed.png", lambda i: is_home(i) and not magenta(i, SLOT11_CORNER))
    res.check("removing it takes its files, data and icon", rc == 0 and ok, out)

    rc, out = vm.run("tantraos-app remove org.tantraos.apps.Weather; tantraos-app preinstall; "
                     "tantraos-app list | grep -c Weather")
    res.check("a preinstalled app the user removes stays removed", out.split()[-1:] == ["0"], out)
    rc, out = vm.run("tantraos-app install /usr/share/tantraos/preinstall/org.tantraos.apps.Weather.tapp")
    rc2, out2 = vm.run("tantraos-app list | grep Weather")
    res.check("and can be installed again", rc == 0 and out2.split()[-1:] == ["preinstall"], out + " / " + out2)
    rc, out = vm.run("tantraos-app remove org.tantraos.apps.Settings 2>&1; "
                     "tantraos-app install /tmp/hello-1.tapp >/dev/null; su -s /bin/sh user -c "
                     "'tantraos-app remove %s' 2>&1; tantraos-app remove %s >/dev/null" % (PKG_APP, PKG_APP))
    res.check("the system app and the phone's user cannot remove apps",
              "system app" in out and "only root" in out, out)
    vm.run("rm -f /tmp/hello-*.tapp")
    shutil.rmtree(tmp)


# M3.5 permissions: an installed app asking for network and user files
PERM_APP = "org.example.Perm"
PERM_DIR = "/data/appdata/" + PERM_APP
PERM_DESKTOP = """[Desktop Entry]
Type=Application
Name=Permission Test
Exec=sh probe.sh
NoDisplay=true
X-TantraOS-Permissions=network;user-files
"""
PERM_PROBE = """echo "perms=$TANTRAOS_PERMISSIONS" > perms.tmp
echo "nets="$(tail -n +3 /proc/net/dev | cut -d: -f1 | tr -d [:blank:]) >> perms.tmp
mv perms.tmp perms
exec sleep 600
"""
PERM_CALL = ("dbus-send --system --print-reply --dest=org.tantraos.AppScopes /org/tantraos/Permissions "
             "org.tantraos.Permissions1.Set string:%s string:%%s string:%%s >/dev/null" % PERM_APP)


def prompt_buttons(n):
    """Screen centres of the prompt's Don't allow and Allow buttons for n permissions (see draw_prompt)."""
    u = SCREEN_W / 360.0
    ch = (150 + 46 * n) * u
    cy = (SCREEN_H - ch) / 2
    by = cy + ch - 16 * u - 44 * u + 22 * u
    cx, cw = (SCREEN_W - 312 * u) / 2, 312 * u
    bw = (cw - 3 * 16 * u) / 2
    return (cx + 16 * u + bw / 2, by), (cx + 16 * u + bw + 16 * u + bw / 2, by)


def permission_suite(vm, res, wait_screen, is_home):
    """M3.5: first-start prompt, grants reach the sandbox, revoking ends the app."""
    vm.run("rm -rf %s && mkdir -p %s && chown user:user %s && chmod 700 %s" % ((PERM_DIR,) * 4))
    write_guest_file(vm, PERM_DIR + "/probe.sh", PERM_PROBE)
    vm.run("chown user:user %s/probe.sh" % PERM_DIR)
    write_guest_file(vm, DATA_APPS + "/%s.desktop" % PERM_APP, PERM_DESKTOP)
    time.sleep(2)  # the home screen rereads the app directories
    def perms():
        """[TANTRAOS_PERMISSIONS, interfaces] the app saw, or [] before it has run"""
        out = vm.run("cat %s/perms 2>/dev/null" % PERM_DIR)[1]
        kv = dict(l.split("=", 1) for l in out.splitlines() if "=" in l)
        return [kv["perms"], kv.get("nets", "")] if "perms" in kv else []
    launch = lambda: vm.run(APPS_CALL % ("Launch s " + PERM_APP))
    no_btn, yes_btn = prompt_buttons(2)

    # First start: a prompt, and nothing runs until it is answered
    launch()
    asked = wait_for(lambda: vm.run("journalctl -u tantraos-shell -o cat | grep -c 'asking for %s'" % PERM_APP)[1]
                     .strip() not in ("", "0"), 10)
    time.sleep(1.5)
    img = vm.screenshot(os.path.join(RESULTS, "86-permission-prompt.png"))
    card = img.mean((int(yes_btn[0]) - 40, int(yes_btn[1]) - 10, int(yes_btn[0]) + 40, int(yes_btn[1]) + 10))
    started = vm.run("test -e %s/perms" % PERM_DIR)[0] == 0
    res.check("installed app: asked before its first start", asked and not started and card[2] > 150 and card[0] < 120,
              "prompt logged=%s, app started=%s, Allow button colour %s"
              % (asked, started, tuple(round(v) for v in card)))

    vm.tap(*yes_btn)
    ok = wait_for(lambda: perms() != [], 15)
    p = perms() or ["(did not run)", ""]
    rc, store = vm.run("grep %s /data/system/permissions/grants | cut -d' ' -f2,3 | sort | tr '\\n' ' '" % PERM_APP)
    res.check("Allow: stored, and the sandbox gets network and files",
              ok and p[0] == "network;user-files" and len(p) > 1 and not offline(p[1].split()) and
              store.split() == ["network", "allow", "user-files", "allow"],
              "TANTRAOS_PERMISSIONS=%s, interfaces %s; stored: %s" % (p[0], p[1] if len(p) > 1 else "?", store.strip()))

    # Revoking a permission ends the running app; the next start runs without it, no prompt
    vm.run(PERM_CALL % ("network", "deny"))
    ended = wait_for(lambda: PERM_APP not in apps_list(vm), 10)
    vm.run("rm -f %s/perms" % PERM_DIR)
    launch()
    ok = wait_for(lambda: perms() != [], 15)
    p = perms() or ["(did not run)", ""]
    res.check("revoked: app ended, next start has no network",
              ended and ok and p[0] == "user-files" and len(p) > 1 and offline(p[1].split()),
              "ended=%s, TANTRAOS_PERMISSIONS=%s, interfaces %s" % (ended, p[0], p[1] if len(p) > 1 else "?"))

    # Don't allow: the app runs with nothing it asked for
    vm.run("kill $(pidof sleep) 2>/dev/null; rm -f %s/perms; %s; %s"
           % (PERM_DIR, PERM_CALL % ("network", "ask"), PERM_CALL % ("user-files", "ask")))
    wait_for(lambda: PERM_APP not in apps_list(vm), 10)
    launch()
    time.sleep(2.5)
    vm.tap(*no_btn)
    ok = wait_for(lambda: perms() != [], 15)
    p = perms() or ["(did not run)", ""]
    rc, store = vm.run("grep %s /data/system/permissions/grants | cut -d' ' -f2,3 | sort | tr '\\n' ' '" % PERM_APP)
    res.check("Don't allow: stored, and the app runs without them",
              ok and p[0] == "" and len(p) > 1 and offline(p[1].split())
              and store.split() == ["network", "deny", "user-files", "deny"],
              "TANTRAOS_PERMISSIONS=%r, interfaces %s; stored: %s" % (p[0], p[1:], store.strip()))

    # Settings > Security > App permissions: the installed app is listed first; turn Internet back on
    vm.run("kill $(pidof sleep) 2>/dev/null; true")
    shown = launch_and_wait(vm, "org.tantraos.apps.Settings", SETTINGS_APP_ID)
    time.sleep(2)
    vm.tap(270, 866)   # App permissions
    time.sleep(3)
    vm.tap(270, 190)   # expand the first app
    time.sleep(2)
    vm.screenshot(os.path.join(RESULTS, "87-settings-permissions.png"))
    vm.tap(474, 248)   # its first switch: Internet
    ok = wait_for(lambda: "network allow" in vm.run("grep %s /data/system/permissions/grants" % PERM_APP)[1], 10)
    rc, store = vm.run("grep %s /data/system/permissions/grants | cut -d' ' -f2,3 | sort | tr '\\n' ' '" % PERM_APP)
    res.check("Settings lists the app and changes its permission", shown and ok, "stored: %s" % store.strip())
    vm.run("kill $(pidof tantraos-settings) 2>/dev/null; true")

    vm.run("kill $(pidof sleep) 2>/dev/null; rm -f %s/%s.desktop; %s; %s; rm -rf %s"
           % (DATA_APPS, PERM_APP, PERM_CALL % ("network", "ask"), PERM_CALL % ("user-files", "ask"), PERM_DIR))
    wait_screen("88-permission-home.png", is_home, tries=6)


# M2 memory management
APPS_CALL = "busctl --system --json=short call org.tantraos.Apps /org/tantraos/Apps org.tantraos.Apps1 %s"
CG_APPS = "/sys/fs/cgroup/apps.slice"
STATE_ADJ = {"foreground": 100, "background": 600, "cached": 900}
FG_MEMORY_LOW = 128 << 20
MEMHOGS = 6
MEMHOG_MB = 400


def apps_list(vm):
    """{app_id: (unit, state, pid)} from tantraos-home (org.tantraos.Apps1.List)."""
    rc, out = vm.run(APPS_CALL % "List")
    try:
        rows = json.loads(out)["data"][0]
    except (ValueError, KeyError, IndexError):
        return {}
    return {r[0]: (r[1], r[2], r[3]) for r in rows}


def launch(vm, desktop_id):
    return vm.run(APPS_CALL % ("Launch s " + desktop_id))[0] == 0


def scope_value(vm, unit, name):
    rc, out = vm.run("cat %s/%s/%s" % (CG_APPS, unit, name))
    return out.strip() if rc == 0 else None


def windows_opened(vm, app_id):
    rc, out = vm.run("grep -c 'app_id=%s ' /run/tantraos/weston.log" % app_id)
    return int(out) if out.strip().isdigit() else 0


def launch_and_wait(vm, desktop_id, app_id, timeout=60):
    """Launches an app and waits until its new window is up and in front."""
    n = windows_opened(vm, app_id)
    launch(vm, desktop_id)
    ok = wait_for(lambda: windows_opened(vm, app_id) > n, timeout)
    return ok and wait_state(vm, app_id, "foreground", 10)


def wait_state(vm, app_id, state, timeout=20):
    return wait_for(lambda: apps_list(vm).get(app_id, (None, None))[1] == state, timeout)


def memory_suite(vm, res, wait_screen, is_home):
    """M2: per-app scopes, app states, system protection, zram, tantraos-lmkd stress test."""
    vm.run("kill $(pidof tantraos-settings tantraos-clock tantraos-files weston-terminal) 2>/dev/null; true")
    wait_screen("90-mem-home.png", is_home, tries=10)

    # M2.1: each app in its own scope under apps.slice
    ok = launch_and_wait(vm, "org.tantraos.apps.Settings", SETTINGS_APP_ID)
    rc, cg = vm.run("cat /proc/$(pidof tantraos-settings)/cgroup")
    unit = apps_list(vm).get(SETTINGS_APP_ID, ("",))[0]
    mem = scope_value(vm, unit, "memory.current") if unit else None
    res.check("apps run in their own cgroup (apps.slice scope)",
              ok and unit and ("/apps.slice/" + unit) in cg and mem and int(mem) > 2 << 20,
              "%s, %s MB" % (cg.strip().split("::")[-1], int(mem) >> 20 if mem else "?"))
    rc, uid = vm.run("awk '/^Uid/ { print $2 }' /proc/$(pidof -s tantraos-settings)/status")
    res.check("apps run as the phone user (M3.1)", uid.strip() == "1000", "uid " + uid.strip())
    rc, out = vm.run("p=$(pidof -s tantraos-settings); h=$(pidof -s tantraos-home); "
                     "[ $(readlink /proc/$p/ns/mnt) != $(readlink /proc/$h/ns/mnt) ] && echo own-mounts; "
                     "grep -E '^(Seccomp|NoNewPrivs):' /proc/$p/status | tr -d '[:space:]'; echo; "
                     "ls /data/appdata/" + SETTINGS_APP_ID + " >/dev/null && echo data-dir")
    flat = " ".join(out.split())
    res.check("apps start in their sandbox (M3.4)", flat == "own-mounts NoNewPrivs:1Seccomp:2 data-dir", flat)

    # M2.2: states follow use
    for desktop_id, binary in (("org.tantraos.apps.Clock", CLOCK_APP_ID), ("org.tantraos.apps.Files", FILES_APP_ID),
                               (TERMINAL_APP_ID, TERMINAL_APP_ID)):
        launch_and_wait(vm, desktop_id, binary)
    time.sleep(1)
    apps = apps_list(vm)
    states = {k: v[1] for k, v in apps.items()}
    want = {TERMINAL_APP_ID: "foreground", FILES_APP_ID: "background", CLOCK_APP_ID: "background",
            SETTINGS_APP_ID: "cached"}
    res.check("app states follow use (foreground, 2 background, cached)", states == want, repr(states))
    applied = []
    for app_id, (unit, state, pid) in apps.items():
        rc, adj = vm.run("cat %s/%s/cgroup.procs | head -1 | xargs -I{} cat /proc/{}/oom_score_adj" % (CG_APPS, unit))
        low = scope_value(vm, unit, "memory.low")
        applied.append((app_id.split(".")[-1], state, adj.strip(), low))
    ok = all(a[2] == str(STATE_ADJ[a[1]]) and a[3] == str(FG_MEMORY_LOW if a[1] == "foreground" else 0)
             for a in applied)
    res.check("states applied: oom_score_adj and memory.low", ok, repr(applied))
    vm.chord("meta_l", "h")
    ok = wait_state(vm, TERMINAL_APP_ID, "background", 10)
    res.check("going home moves the app to background", ok, repr({k: v[1] for k, v in apps_list(vm).items()}))

    # M2.4: system protection
    rc, out = vm.run("for p in $(pidof -s weston) $(pidof tantraos-lmkd) $(pidof -s dbus-daemon); do "
                     "cat /proc/$p/oom_score_adj; done; cat /sys/fs/cgroup/system.slice/memory.low "
                     "/sys/fs/cgroup/system.slice/tantraos-shell.service/memory.min")
    vals = out.split()
    res.check("shell, lmkd and services protected", vals == ["-900", "-1000", "-500", str(160 << 20), str(48 << 20)],
              "weston, lmkd, dbus oom_score_adj; system.slice low; shell min: %s" % " ".join(vals))

    # M2.5: zram on real app memory: push the four apps out, read the compression
    rc, before = vm.run("cat /sys/block/zram0/mm_stat")
    t0 = time.time()
    for app_id, (unit, state, pid) in apps_list(vm).items():
        vm.run("echo 300M > %s/%s/memory.reclaim 2>/dev/null; true" % (CG_APPS, unit), timeout=120)
    reclaim_s = time.time() - t0
    rc, after = vm.run("cat /sys/block/zram0/mm_stat")
    try:
        b, a2 = [int(x) for x in before.split()[:6]], [int(x) for x in after.split()[:6]]
        orig, compr, used = a2[0] - b[0], a2[1] - b[1], a2[2] - b[2]
        same = (a2[5] - b[5]) * 4096  # same-filled pages (mostly zeros): stored without data
        ratio = orig / compr if compr > 0 else 0
        data_ratio = (orig - same) / compr if compr > 0 else 0
    except (ValueError, IndexError):
        orig = compr = used = same = ratio = data_ratio = 0
    # Coming back: the paged-out app answers once its main loop's pages are back in.
    t0 = time.time()
    rc, _ = vm.run("busctl --address=%s --timeout=30 call %s / org.freedesktop.DBus.Peer Ping"
                   % (BUS, SETTINGS_APP_ID), timeout=60)
    back_s = time.time() - t0 if rc == 0 else -1
    vm.memory_report = ("zram: %d MB of app memory -> %d MB compressed (%.1f:1, %d MB with overhead; "
                        "%d MB were same-filled pages, the other %d MB compress %.1f:1); "
                        "reclaim %.1f s; paged-out Settings answers in %.2f s (QEMU TCG)"
                        % (orig >> 20, compr >> 20, ratio, used >> 20, same >> 20, (orig - same) >> 20,
                           data_ratio, reclaim_s, back_s))
    print("      " + vm.memory_report)
    res.check("zram compresses app memory", orig > 50 << 20 and ratio >= 2.0, vm.memory_report)

    # M2.3 + M2.6: stress test
    vm.run("kill $(pidof tantraos-settings tantraos-clock tantraos-files weston-terminal) 2>/dev/null; true")
    wait_screen("92-mem-home.png", is_home, tries=10)
    for i in range(1, MEMHOGS + 1):
        write_guest_file(vm, "%s/org.tantraos.test.MemHog%d.desktop" % (DATA_APPS, i),
                         "[Desktop Entry]\nType=Application\nName=Memory test %d\nNoDisplay=true\n"
                         "Exec=tantraos-memhog %d org.tantraos.test.MemHog%d\n" % (i, MEMHOG_MB, i))
    time.sleep(1)
    rc, oom_before = vm.run("grep oom_kill /proc/vmstat")
    rc, shell_before = vm.run("pidof weston tantraos-home")
    vm.run("journalctl --rotate >/dev/null 2>&1; date +%s > /tmp/m2-start")
    t_start = time.time()
    for i in range(1, MEMHOGS + 1):
        app_id = "org.tantraos.test.MemHog%d" % i
        launch_and_wait(vm, app_id, app_id)

        def filled():
            a = apps_list(vm).get(app_id)
            if not a:
                return True  # gone (should not happen to the foreground app)
            m = scope_value(vm, a[0], "memory.current")
            sw = scope_value(vm, a[0], "memory.swap.current")
            used = int(m or 0) + (int(sw) if sw and sw.isdigit() else 0)
            return used >= (MEMHOG_MB - 8) << 20
        wait_for(filled, 120, step=1)
    stress_s = time.time() - t_start
    time.sleep(3)
    last = "org.tantraos.test.MemHog%d" % MEMHOGS
    apps = apps_list(vm)
    alive = sorted(int(k[-1]) for k in apps if k.startswith("org.tantraos.test.MemHog"))
    killed = [i for i in range(1, MEMHOGS + 1) if i not in alive]
    rc, log = vm.run("journalctl -o cat -u tantraos-lmkd --since @$(cat /tmp/m2-start) | grep 'kill org'")
    order = [int(m) for m in re.findall(r"kill org\.tantraos\.test\.MemHog(\d)", log)]
    t0 = time.time()
    rc, _ = vm.run("busctl --address=%s --timeout=5 call %s / org.freedesktop.DBus.Peer Ping" % (BUS, last))
    ping_ms = (time.time() - t0) * 1000
    rc_oom, oom_after = vm.run("grep oom_kill /proc/vmstat")
    rc, shell_after = vm.run("pidof weston tantraos-home")
    rc, mem = vm.run("free -m | sed -n 2,3p")
    print("      stress: %d x %d MB in %.0f s, killed %s (order %s), alive %s; %s"
          % (MEMHOGS, MEMHOG_MB, stress_s, killed, order, alive, " | ".join(mem.split("\n"))))
    for line in log.splitlines():
        print("        " + line[:160])
    res.check("foreground app survives and stays responsive",
              apps.get(last, (0, ""))[1] == "foreground" and rc == 0 and ping_ms < 2000,
              "%s %s, ping %.0f ms" % (last.split(".")[-1], apps.get(last, (0, "gone"))[1], ping_ms))
    res.check("lmkd ends the oldest apps first", killed and order == killed and killed == list(range(1, len(killed) + 1)),
              "killed %s, in order %s" % (killed, order))
    res.check("kernel OOM killer never fires, shell untouched",
              oom_before == oom_after and shell_before == shell_after,
              "%s -> %s; shell pids %s -> %s" % (oom_before, oom_after, shell_before, shell_after))
    vm.memory_report += "; stress %dx%d MB: killed %s" % (MEMHOGS, MEMHOG_MB, killed)

    vm.run("kill $(pidof tantraos-memhog) 2>/dev/null; rm -f %s/org.tantraos.test.MemHog*.desktop; true" % DATA_APPS)
    wait_screen("93-mem-home-after.png", is_home, tries=10)


def tamper_root(run_dir, size):
    """disk.img with one byte of rootfs_a changed: in the erofs image's unused first bytes,
    so without dm-verity it would still boot. Returns the byte's offset."""
    disk = os.path.join(run_dir, "disk.img")
    subprocess.run(["cp", "--sparse=always", os.path.join(ROOT, "out", "images", "tantraos-disk.img"), disk],
                   check=True)
    os.truncate(disk, size << 30)
    table = json.loads(subprocess.run([os.path.join(ROOT, "out", "host", "sbin", "sfdisk"), "-J", disk],
                                      capture_output=True, check=True).stdout)["partitiontable"]
    part = [p for p in table["partitions"] if p.get("name") == "rootfs_a"][0]
    off = part["start"] * 512 + 100
    with open(disk, "r+b") as f:
        f.seek(off)
        b = f.read(1)
        f.seek(off)
        f.write(bytes([b[0] ^ 0xFF]))
    return off


def verity_suite(res, size, ram):
    """M3.2: a root partition modified by one byte must not boot."""
    run_dir = os.path.join(ROOT, "out", "test-run-tamper")
    vm = VM(size, run_dir, os.path.join(RESULTS, "serial-tamper.log"), ram)
    where = []
    try:
        vm.start(prepare=lambda d: where.append(tamper_root(d, size)))
        try:
            m = vm.expect(rb"device-mapper: verity.*(corrupt|metadata block)|Kernel panic|login: ", 180)
            seen = m.group(0).decode(errors="replace")
        except TimeoutError:
            seen = "nothing within 180 s"
        refused = "login" not in seen
        res.check("modified root partition does not boot", refused,
                  "byte at %s changed: %s" % (where[0] if where else "?", seen))
    finally:
        vm.stop()
        shutil.rmtree(run_dir, ignore_errors=True)


TAP_SYSTEM_UPDATE = (270, 901)   # Settings > Phone > System update (page scrolled to the end)
TAP_UPDATE_BUTTON = (270, 206)  # its button: Check / Download and install / Restart now
UPDATE_CALL = ("dbus-send --system --print-reply --dest=org.tantraos.Update1 /org/tantraos/Update "
               "org.tantraos.Update1.")


def update_status(vm):
    """tantraos-updated's GetStatus, called as the phone's user (as Settings does)."""
    rc, out = vm.run(as_user(UPDATE_CALL + "GetStatus"), timeout=60)
    vals = re.findall(r'(?:string "(.*)"|int32 (-?\d+))', out)
    keys = ["state", "current", "available", "progress", "message", "slot", "rolled_back"]
    if len(vals) != len(keys):
        return {"state": "?", "raw": " ".join(out.split())[:120]}
    return {k: (v[1] if v[1] else v[0]) for k, v in zip(keys, vals)}


def update_wait(vm, states, timeout):
    """Poll GetStatus until the state is one of `states`; returns the last status."""
    end = time.time() + timeout
    while True:
        st = update_status(vm)
        if st["state"] in states or time.time() > end:
            return st
        time.sleep(3)


def make_bundle(out_dir, version, broken=False):
    """A RAUC bundle of the built image, signed with the development key. broken:
    one byte of the root changed (dm-verity refuses it at boot)."""
    images = os.path.join(ROOT, "out", "images")
    host = os.path.join(ROOT, "out", "host")
    content = tempfile.mkdtemp(dir=out_dir)
    shutil.copy(os.path.join(images, "rootfs-verity.img"), os.path.join(content, "rootfs.img"))
    shutil.copy(os.path.join(images, "boot.vfat"), os.path.join(content, "boot.vfat"))
    if broken:
        with open(os.path.join(content, "rootfs.img"), "r+b") as f:
            f.seek(100)
            b = f.read(1)
            f.seek(100)
            f.write(bytes([b[0] ^ 0xFF]))
    with open(os.path.join(content, "manifest.raucm"), "w") as f:
        f.write("[update]\ncompatible=TantraOS qemu-arm64\nversion=%s\n\n[bundle]\nformat=verity\n\n"
                "[image.rootfs]\nfilename=rootfs.img\n\n[image.boot]\nfilename=boot.vfat\n" % version)
    name = "tantraos-%s.raucb" % version
    keys = os.path.join(ROOT, "update", "keys")
    env = dict(os.environ, PATH="%s/bin:%s/sbin:%s" % (host, host, os.environ["PATH"]))
    subprocess.run([os.path.join(host, "bin", "rauc"), "bundle", "--cert", os.path.join(keys, "dev.cert.pem"),
                    "--key", os.path.join(keys, "dev.key.pem"), content, os.path.join(out_dir, name)],
                   check=True, capture_output=True, env=env)
    shutil.rmtree(content)
    return name


def offer(serve_dir, version, bundle):
    """What the update server announces (update.txt)."""
    size = os.path.getsize(os.path.join(serve_dir, bundle))
    with open(os.path.join(serve_dir, "update.txt"), "w") as f:
        f.write("version=%s\nbundle=%s\nsize=%d\n" % (version, bundle, size))


class QuietHandler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass


def update_suite(res, size, ram):
    """M6: U-Boot A/B boot, RAUC updates through tantraos-updated, rollback."""
    run_dir = os.path.join(ROOT, "out", "test-run-update")
    serve_dir = tempfile.mkdtemp(prefix="tantraos-update-", dir=os.path.join(ROOT, "out"))
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0),
                                             functools.partial(QuietHandler, directory=serve_dir))
    threading.Thread(target=server.serve_forever, daemon=True).start()
    port = server.server_address[1]
    vm = VM(size, run_dir, os.path.join(RESULTS, "serial-update.log"), ram)
    try:
        vm.start()
        m = vm.expect(rb"TantraOS: booting slot (\w)", 120)
        vm.login()
        rc, cmdline = vm.run("cat /proc/cmdline")
        rc, act = vm.run("systemctl is-active rauc tantraos-updated; true")
        res.check("U-Boot boots the slot from the misc state", m.group(1) == b"a" and " slot=a rauc.slot=a " in cmdline
                  and "systemd.machine_id=" in cmdline, "U-Boot chose %s; %s"
                  % (m.group(1).decode(), " ".join(w for w in cmdline.split() if "slot" in w or "machine" in w)))
        res.check("update services start only on demand", act.split() == ["inactive", "inactive"],
                  "rauc, tantraos-updated: " + " ".join(act.split()))
        rc, out = vm.run("rauc status 2>&1", timeout=120)
        res.check("RAUC sees both slot groups, booted from a",
                  rc == 0 and re.search(r"Booted from: rootfs\.0 \(a\)", out) is not None
                  and "rootfs.1" in out and "boot.1" in out, " ".join(out.split())[:150])

        # The phone looks at the test's server
        rc, cur = vm.run("sed -n 's/^IMAGE_VERSION=//p' /usr/lib/os-release")
        cur = cur.strip()
        vm.run("echo URL=http://10.0.2.2:%d/ > /data/system/update.conf" % port)
        good = make_bundle(serve_dir, cur)

        # A tampered bundle (signature broken) is refused and changes nothing
        bad = "tampered.raucb"
        shutil.copy(os.path.join(serve_dir, good), os.path.join(serve_dir, bad))
        with open(os.path.join(serve_dir, bad), "r+b") as f:
            f.seek(-8, 2)
            sig_size = struct.unpack(">Q", f.read(8))[0]
            f.seek(-8 - sig_size // 2, 2)
            b = f.read(1)
            f.seek(-8 - sig_size // 2, 2)
            f.write(bytes([b[0] ^ 0xFF]))
        offer(serve_dir, cur + "-tampered", bad)
        vm.run(as_user(UPDATE_CALL + "Install"))
        st = update_wait(vm, ("error", "installed"), 300)
        rc, slots = vm.run("tantraos-slot status | sort | tr '\\n' ' '")
        res.check("tampered update bundle refused", st["state"] == "error" and "reach" not in st.get("message", "")
                  and "download" not in st.get("message", "") and "active=a" in slots
                  and "ok_a=1" in slots, "%s: %s; %s" % (st["state"], st.get("message", st.get("raw")), slots))

        # Check, then install the real bundle into slot b
        offer(serve_dir, cur + "-test", good)
        vm.run(as_user(UPDATE_CALL + "Check"))
        st = update_wait(vm, ("available", "up-to-date", "error"), 120)
        res.check("update check finds the new version", st["state"] == "available"
                  and st["available"] == cur + "-test" and st["current"] == cur and st["slot"] == "a",
                  "state %s, current %s, offered %s" % (st["state"], st.get("current"), st.get("available")))
        # The user installs it from Settings > System update
        wait_for(lambda: lock_state(vm) == "locked", 60)
        time.sleep(2)
        vm.swipe(SCREEN_W / 2, 900, 400)
        wait_for(lambda: lock_state(vm) == "unlocked", 30)
        time.sleep(2)
        shown = launch_and_wait(vm, "org.tantraos.apps.Settings", SETTINGS_APP_ID)
        time.sleep(3)
        vm.wheel(SCREEN_W / 2, 600, 30)  # to the end of the page, however many rows it has
        time.sleep(2)
        vm.tap(*TAP_SYSTEM_UPDATE)
        time.sleep(5)
        vm.screenshot(os.path.join(RESULTS, "95-settings-update.png"))
        t0 = time.time()
        vm.tap(*TAP_UPDATE_BUTTON)  # Download and install
        seen = set()
        end = time.time() + 900
        while time.time() < end:
            st = update_status(vm)
            seen.add(st["state"])
            if st["state"] in ("installed", "error"):
                break
            if seen == {"available"} and time.time() - t0 > 60:
                break  # the tap did not start it: do not wait for an install that never comes
            time.sleep(3)
        took = time.time() - t0
        rc, slots = vm.run("tantraos-slot status | sort | tr '\\n' ' '")
        rc, rst = vm.run("rauc status 2>&1 | grep -iE 'primary|activated|boot status' | tr -s ' ' | tr '\\n' ' '",
                         timeout=60)
        time.sleep(3)
        vm.screenshot(os.path.join(RESULTS, "96-settings-update-installed.png"))
        res.check("update installs from Settings into slot b", shown and st["state"] == "installed"
                  and {"downloading", "installing"} & seen and "active=b" in slots and "tries_b=3" in slots
                  and "ok_b=0" in slots,
                  "%s in %.0f s (seen %s); %s" % (st["state"] if st["state"] != "error" else st["message"],
                                                  took, ",".join(sorted(seen)), slots))
        rc, out = vm.run("command ls /data/updates | cat")
        res.check("downloaded bundle removed after the install", ".raucb" not in out, " ".join(out.split()) or "empty")

        if st["state"] != "installed":
            raise RuntimeError("no update installed, so nothing to restart into")

        # Restart now (Settings): U-Boot boots b; Linux confirms it
        vm.tap(*TAP_UPDATE_BUTTON)
        m = vm.expect(rb"TantraOS: booting slot (\w)", 180)
        vm.login()
        ok = wait_for(lambda: "ok_b=1" in vm.run("tantraos-slot status")[1], 120)
        rc, cmdline = vm.run("cat /proc/cmdline")
        rc, slots = vm.run("tantraos-slot status | sort | tr '\\n' ' '")
        rc, rst = vm.run("rauc status 2>&1", timeout=120)
        st = update_status(vm)
        res.check("restart boots the update, which confirms itself",
                  m.group(1) == b"b" and " slot=b " in cmdline and bool(ok)
                  and re.search(r"Booted from: rootfs\.1 \(b\)", rst) is not None and st["state"] == "idle"
                  and st["slot"] == "b", "U-Boot chose %s; %s; updated says %s on %s"
                  % (m.group(1).decode(), slots, st["state"], st.get("slot")))
        rc, out = vm.run("journalctl -b -1 -q --no-pager -g tantraos-updated -o cat | tail -n 1; "
                         "cat /data/system/update.conf")
        res.check("data and logs kept across the update", "URL=http://10.0.2.2" in out and len(out.splitlines()) >= 2,
                  " ".join(out.split())[:100])

        # A broken update: U-Boot tries it 3 times, then falls back to b by itself
        broken = make_bundle(serve_dir, cur + "-broken", broken=True)
        offer(serve_dir, cur + "-broken", broken)
        vm.run(as_user(UPDATE_CALL + "Install"))
        st = update_wait(vm, ("installed", "error"), 900)
        rc, slots = vm.run("tantraos-slot status | sort | tr '\\n' ' '")
        installed = st["state"] == "installed" and "active=a" in slots
        vm.run(as_user(UPDATE_CALL + "Restart"), timeout=30)
        t0 = time.time()
        tries = 0
        try:
            while True:
                m = vm.expect(rb"TantraOS: booting slot (\w)|slot (\w) failed, rolling back", 240)
                if m.group(1) == b"a":
                    tries += 1
                elif m.group(1) == b"b":
                    break
        except TimeoutError:
            pass
        vm.login()
        rc, cmdline = vm.run("cat /proc/cmdline")
        rc, slots = vm.run("tantraos-slot status | sort | tr '\\n' ' '")
        st = update_status(vm)
        res.check("broken update falls back to the old slot by itself",
                  installed and tries == 3 and " slot=b " in cmdline and "rolled_back=a" in slots
                  and st["rolled_back"] == "a",
                  "installed=%s, %d failed boots of a, back on %s in %.0f s; %s"
                  % (installed, tries, "b" if " slot=b " in cmdline else "?", time.time() - t0, slots))
    finally:
        server.shutdown()
        vm.stop()
        shutil.rmtree(run_dir, ignore_errors=True)
        shutil.rmtree(serve_dir, ignore_errors=True)


def pin_suite(vm, res, wait_screen, is_terminal):
    """M1.6 PIN lock. Starts at home, unlocked, no PIN, nothing running."""
    t0 = time.time()
    rc, out = vm.run("printf '%s\\n' | tantraos-pin set" % TEST_PIN, timeout=120)
    res.check("PIN can be set", rc == 0 and "set" in out, "%s (%.1f s with argon2id under QEMU TCG)"
              % (out.strip(), time.time() - t0))
    rc, out = vm.run("cut -d'$' -f2-4 /data/system/lock/pin; ls -ld /data/system/lock/pin /data/system/lock | cut -c1-10")
    res.check("PIN stored as argon2id hash, owner-only",
              out.startswith("argon2id$v=19$m=32768,t=3,p=1") and sorted(out.split()[-2:]) == ["-rw-------", "drwx------"],
              " ".join(out.split()))

    # M3.3: the storage key now follows the PIN
    rc, out = vm.run("cut -d' ' -f5 /data/system/lock/storage.key")
    res.check("storage key re-wrapped with the PIN", out.strip() == "pin", out.strip())
    vm.run("tantraos-pin storage-lock")
    st = storage_status(vm)
    rc, out = vm.run("printf '0000\\n' | " + as_user("tantraos-pin check"), timeout=120)
    st2 = storage_status(vm)
    rc, names = vm.run("command ls /data/user | cat")
    res.check("wrong PIN leaves user data locked", st == "locked" and st2 == "locked" and "Documents" not in names,
              "after storage-lock %s, wrong PIN %r: %s" % (st, out.strip(), st2))
    rc, out = vm.run("printf '%s\\n' | " % TEST_PIN + as_user("tantraos-pin check"), timeout=120)
    st = storage_status(vm)
    rc, names = vm.run("command ls /data/user | cat")
    res.check("right PIN unlocks user data", st == "unlocked" and "Documents" in names.split(),
              "check %r, storage %s" % (out.strip(), st))

    # Lock with an app open; the app must not show.
    vm.tap(*TAP_TERMINAL)
    opened, _ = wait_screen("23-terminal-before-lock.png", is_terminal)
    time.sleep(1)
    vm.chord("meta_l", "l")
    ok = wait_for(lambda: lock_state(vm) == "locked", 15)
    # the lock screen draws a moment after the state changes (a black frame in between)
    for _ in range(10):
        time.sleep(1)
        img = vm.screenshot(os.path.join(RESULTS, "24-locked.png"))
        if img.brightness() > 10:
            break
    res.check("Super+L locks and hides the app", opened and ok and not is_terminal(img),
              "terminal opened=%s, state %r, screen brightness %.0f" % (opened, lock_state(vm), img.brightness()))

    # Swipe up shows the PIN pad; a wrong PIN tapped in is refused.
    vm.swipe(SCREEN_W / 2, 900, 400)
    time.sleep(1.5)
    vm.screenshot(os.path.join(RESULTS, "25-pin-pad.png"))
    for k in ["1", "1", "1", "1", "OK"]:
        vm.tap(*PAD[k])
        time.sleep(0.2)
    counted = wait_for(lambda: vm.run("cat /data/system/lock/attempts")[1].startswith("1 "), 60)
    time.sleep(1)
    vm.screenshot(os.path.join(RESULTS, "26-wrong-pin.png"))
    res.check("wrong PIN refused", counted and lock_state(vm) == "locked",
              "attempt counted=%s, state %r" % (bool(counted), lock_state(vm)))

    # The right PIN typed on the keyboard unlocks, back to the app.
    vm.type_keys(TEST_PIN + "\n")
    ok = wait_for(lambda: lock_state(vm) == "unlocked", 60)
    back, img = wait_screen("27-unlocked-app.png", is_terminal) if ok else (False, None)
    res.check("correct PIN unlocks to the app", ok and back, "state %r, app shown=%s" % (lock_state(vm), back))

    # The power key locks and turns the screen off; taps do not wake it; the
    # power key turns it back on, still locked.
    vm.chord("power")
    off = wait_for(lambda: screen_state(vm) == "off", 15)
    locked = lock_state(vm) == "locked"
    vm.tap(SCREEN_W / 2, 300)
    time.sleep(2)
    still_off = screen_state(vm) == "off"
    vm.chord("power")
    on = wait_for(lambda: screen_state(vm) == "on", 15)
    for _ in range(10):
        time.sleep(1)
        img = vm.screenshot(os.path.join(RESULTS, "27a-screen-on-locked.png"))
        if img.brightness() > 10:
            break
    res.check("power key: screen off and locked, taps ignored, back on locked",
              off and locked and still_off and on and lock_state(vm) == "locked" and img.brightness() > 10,
              "off=%s locked=%s still off after tap=%s on=%s state %r brightness %.0f"
              % (off, locked, still_off, on, lock_state(vm), img.brightness()))
    vm.swipe(SCREEN_W / 2, 900, 400)
    time.sleep(1.5)
    vm.type_keys(TEST_PIN + "\n")
    ok = wait_for(lambda: lock_state(vm) == "unlocked", 60)
    back, img = wait_screen("27b-unlocked-again.png", is_terminal) if ok else (False, None)
    res.check("unlocks again after the screen was off", ok and back,
              "state %r, app shown=%s" % (lock_state(vm), back))

    # Five wrong guesses in a row lock PIN entry out, even for the right PIN.
    outs = []
    for _ in range(5):
        rc, out = vm.run("printf '0000\\n' | tantraos-pin check", timeout=120)
        outs.append(out.strip())
    rc, out = vm.run("printf '%s\\n' | tantraos-pin check" % TEST_PIN, timeout=120)
    res.check("lockout after 5 wrong PINs", outs[-1].startswith("wait 3") and rc == 2 and out.startswith("wait"),
              "5th: %r, then right PIN: %r (exit %d)" % (outs[-1], out.strip(), rc))


def terminal_pids(vm):
    rc, out = vm.run("pidof weston-terminal")
    return out.split() if rc == 0 else []


def switcher_suite(vm, res, wait_screen, is_home, is_terminal):
    """M1.4 app switcher. Starts at home with one Terminal running (from ui_suite)."""
    # switcher: dark overlay over the wallpaper, white card in the first slot
    is_switcher = lambda img: img.brightness(WALLPAPER_BOX) < 25 and img.brightness(SW_CARD_BLANK) > 200
    is_empty_switcher = lambda img: img.brightness(WALLPAPER_BOX) < 25 and img.brightness(SW_CARD_BLANK) < 60

    def open_terminal(name):
        vm.tap(*TAP_TERMINAL)
        ok, _ = wait_screen(name, is_terminal)
        time.sleep(1)
        return ok

    # Tapping Terminal while it runs switches to it instead of starting another.
    ok = open_terminal("10-terminal-single.png")
    pids = terminal_pids(vm)
    res.check("app icon switches to running app", ok and len(pids) == 1,
              "terminal shown, %d weston-terminal process(es)" % len(pids))
    if not ok:
        return

    # Swipe up and hold opens the switcher; the app keeps running.
    vm.swipe(SCREEN_W / 2, SCREEN_H - 6, SCREEN_H * 0.70, hold=1.0)
    ok, img = wait_screen("11-switcher-hold.png", is_switcher)
    res.check("swipe up and hold opens app switcher", ok and len(terminal_pids(vm)) == 1,
              "card brightness %.0f, overlay %.0f" % (img.brightness(SW_CARD_BLANK), img.brightness(WALLPAPER_BOX)))

    # Tapping the card brings the app back.
    if ok:
        vm.tap(*SW_CARD_TAP)
        ok, img = wait_screen("12-switcher-tap.png", is_terminal)
        res.check("tapping a card switches to the app", ok, "screen brightness %.0f" % img.brightness())
    else:
        res.check("tapping a card switches to the app", False, "switcher did not open")

    # Alt+Tab opens the switcher; the close button ends the app.
    vm.chord("alt", "tab")
    ok, img = wait_screen("13-alt-tab.png", is_switcher)
    res.check("Alt+Tab opens app switcher", ok, "card brightness %.0f" % img.brightness(SW_CARD_BLANK))
    if ok:
        vm.tap(*SW_CARD_CLOSE)
        ok, img = wait_screen("14-close-button.png", lambda i: is_home(i) and not terminal_pids(vm))
        res.check("close button ends the app", ok, "home=%s, terminal pids=%s" % (is_home(img), terminal_pids(vm)))
    else:
        res.check("close button ends the app", False, "switcher did not open")

    # Swiping a card sideways ends the app.
    if open_terminal("15-terminal-swipe.png"):
        vm.chord("alt", "tab")
        ok, _ = wait_screen("16-switcher-swipe.png", is_switcher)
        if ok:
            vm.drag(SW_CARD_TAP[0], SW_CARD_TAP[1], SCREEN_W - 10, SW_CARD_TAP[1], steps=10)
            ok, img = wait_screen("17-card-swiped.png", lambda i: is_home(i) and not terminal_pids(vm))
        res.check("swiping a card away ends the app", ok, "terminal pids=%s" % terminal_pids(vm))
    else:
        res.check("swiping a card away ends the app", False, "Terminal did not open")

    # Clear all ends every app.
    if open_terminal("18-terminal-clear.png"):
        vm.chord("alt", "tab")
        ok, _ = wait_screen("19-switcher-clear.png", is_switcher)
        if ok:
            vm.tap(*SW_CLEAR_ALL)
            ok, img = wait_screen("20-cleared.png", lambda i: is_home(i) and not terminal_pids(vm))
        res.check("Clear all ends every app", ok, "terminal pids=%s" % terminal_pids(vm))
    else:
        res.check("Clear all ends every app", False, "Terminal did not open")

    # With nothing open the switcher says so, and a tap goes back home.
    vm.chord("alt", "tab")
    ok, img = wait_screen("21-switcher-empty.png", is_empty_switcher)
    if ok:
        vm.tap(SCREEN_W / 2, SCREEN_H / 3)
        ok, img = wait_screen("22-empty-back-home.png", is_home)
    res.check("empty switcher, tap returns home", ok, "wallpaper brightness %.0f" % img.brightness(WALLPAPER_BOX))


DEVD = "busctl --system %s org.tantraos.Developer /org/tantraos/Developer org.tantraos.Developer1 %s"
DEBIAN_ROOT = "/data/dev/debian"


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def dev_get(vm, prop):
    rc, out = vm.run(DEVD % ("get-property", prop))
    return out.strip().split(" ", 1)[-1].strip('"') if rc == 0 else "?"


def dev_call(vm, args, timeout=90):
    """A Developer1 method as the phone's user, as Settings calls it."""
    return vm.run(as_user(DEVD % ("--timeout=80 call", args)) + " 2>&1", timeout=timeout)


def in_debian(vm, cmd, user="user", timeout=60):
    """cmd (no single quotes) in Debian; returns (rc, output)."""
    return vm.run("systemd-run -M debian --uid=%s --pipe --wait -q /bin/sh -c '%s' 2>&1" % (user, cmd), timeout=timeout)


def banner(port, timeout=4):
    """The first line a server in the guest sends to this PC, "" if it cannot be reached."""
    try:
        with socket.create_connection(("127.0.0.1", port), timeout) as s:
            s.settimeout(timeout)
            return s.recv(100).decode(errors="replace").strip()
    except OSError:
        return ""


def wake_unlock(vm):
    """Screen on and unlocked with a swipe (no PIN set)."""
    for _ in range(4):
        if screen_state(vm) == "off":
            vm.chord("power")
            wait_for(lambda: screen_state(vm) == "on", 10)
            time.sleep(1.5)
        if lock_state(vm) == "unlocked":
            return True
        vm.swipe(SCREEN_W / 2, SCREEN_H * 0.8, SCREEN_H * 0.35)
        if wait_for(lambda: lock_state(vm) == "unlocked", 10):
            return True
    return False


def dev_suite(vm, res, fwd, results):
    """Developer mode (M10): Debian with apt, servers, open ports, SSH. vm is started with
    HOSTFWD leading fwd = {21: port, 22: port} of this PC to the guest. Needs the internet:
    apt installs ftp and vsftpd from Debian. Starts at the lock screen, without a PIN."""
    vm.login(400)
    rc, hint = vm.run("apt install ftp 2>&1")
    rc2, sets = vm.run("nft list set inet filter dev_tcp; ls /data/dev 2>&1")
    res.check("developer mode is off at first: no Debian, no open ports, apt says where it works",
              dev_get(vm, "State") == "off" and rc == 127 and "Developer mode" in hint
              and "elements" not in sets and "No such file" in sets, "%s; %s" % (dev_get(vm, "State"), hint[:60]))
    # unlock: the documents folder is encrypted until then
    wake_unlock(vm)

    rc, out = dev_call(vm, 'Enable s ""')
    t0 = time.time()
    on = wait_for(lambda: dev_get(vm, "State") == "on", 240, 1)
    took = time.time() - t0
    rc, up = vm.run("systemctl -M debian is-system-running; systemctl -M debian --failed --no-legend --plain | cat; "
                    "du -sm %s | cut -f1; ls -ld /data/dev | cut -c1-10" % DEBIAN_ROOT)
    f = up.split()
    res.check("developer mode turns on: Debian unpacked and running, nothing failed",
              on and dev_get(vm, "Error") == "" and len(f) == 3 and f[0] == "running" and f[2] == "drwx------",
              "%.0f s; %s %s" % (took, up.replace("\n", " "), out[:80]))
    if not on:
        return

    launch(vm, SETTINGS_APP_ID)
    wait_for(lambda: app_window(vm, SETTINGS_APP_ID), 60)
    vm.run(as_user("DBUS_SESSION_BUS_ADDRESS=$(tr \"\\0\" \"\\n\" < /proc/$(pidof tantraos-settings | cut -d\" \" -f1)/environ "
                   "| sed -n s/^DBUS_SESSION_BUS_ADDRESS=//p) gapplication action %s show-page \"\\\"developer\\\"\"" % SETTINGS_APP_ID))
    time.sleep(4)
    vm.screenshot(os.path.join(results, "dev-1-settings.png"))
    vm.chord("meta_l", "h")
    time.sleep(1)

    # Terminal is a shell in Debian: as the user, with a terminal of the window's size, sudo is root
    launch_and_wait(vm, TERMINAL_APP_ID, TERMINAL_APP_ID)
    time.sleep(4)
    # only keys type_keys knows: a script in the shared folder does the rest
    vm.run("printf '%s\\n' 'id -u; sudo id -u; stty size; echo $TERM; . /etc/os-release; echo $ID' "
           "> /data/user/t.sh; chown user:user /data/user/t.sh; chmod 644 /data/user/t.sh")
    vm.type_keys("sh Phone/t.sh\n")
    time.sleep(3)
    vm.screenshot(os.path.join(results, "dev-2-terminal.png"))
    vm.run("sed -i 's/^/exec > Phone\\/t.out;/' /data/user/t.sh")
    vm.type_keys("sh Phone/t.sh\n")
    got = wait_for(lambda: vm.run("cat /data/user/t.out 2>/dev/null")[1].split()[-1:] == ["debian"], 15)
    rc, out = vm.run("cat /data/user/t.out; ls -ln /data/user/t.out")
    w = out.split()
    res.check("Terminal opens in Debian: the phone's user, sudo, window size, shared documents",
              bool(got) and w[:2] == ["1000", "0"] and int(w[2]) > 10 and int(w[3]) > 20 and " 1000 " in out,
              " ".join(w[:6]))
    vm.type_keys("exit\n")
    res.check("exit closes Terminal", wait_for(lambda: not terminal_pids(vm), 15), "")

    # apt, and a server
    rc, out = in_debian(vm, "sudo apt-get -q update && sudo DEBIAN_FRONTEND=noninteractive apt-get -q install -y ftp vsftpd "
                        "&& command -v ftp && systemctl is-active vsftpd", timeout=400)
    res.check("sudo apt install ftp vsftpd", rc == 0 and out.split()[-2:] == ["/usr/bin/ftp", "active"],
              " ".join(out.split()[-12:])[-150:])
    rc, srv = dev_call(vm, "Servers")
    closed = banner(fwd[21])
    dev_call(vm, "OpenPort s 21/tcp")
    opened = wait_for(lambda: banner(fwd[21]), 10)
    dev_call(vm, "OpenPort s 40000-40010/tcp")
    dev_call(vm, "OpenPort s 40005/tcp")
    rc, sets = vm.run("nft list set inet filter dev_tcp")
    rc, bad = dev_call(vm, "OpenPort s \"70000/tcp\"")
    res.check("the FTP server is listed, and reachable only after its port is opened",
              '21 "vsftpd"' in srv and closed == "" and (opened or "").startswith("220") and "40000-40010" in sets
              and "Not a port" in bad, "%s; before %r, after %r" % (srv[:60], closed, opened))

    # SSH: with a key or a password, once there is one
    rc, _ = in_debian(vm, "ssh-keygen -q -t ed25519 -N \"\" -f /tmp/k")
    key = in_debian(vm, "cat /tmp/k.pub")[1].strip()
    rc, notkey = dev_call(vm, 'AddSshKey s "hello"')
    rc, out = dev_call(vm, 'AddSshKey s "%s"' % key)
    no_ssh = banner(fwd[22])
    rc2, out2 = dev_call(vm, "SetSsh b true")
    ssh = wait_for(lambda: banner(fwd[22]), 10)
    opts = "-o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR"
    rc3, who = in_debian(vm, "ssh %s -i /tmp/k user@127.0.0.1 \"whoami; sudo id -u\"" % opts)
    rc4, deny = in_debian(vm, "ssh %s -o BatchMode=yes user@127.0.0.1 true" % opts)
    res.check("SSH: off at first, then a login with the added key, none without it",
              no_ssh == "" and (ssh or "").startswith("SSH-2.0") and who.split() == ["user", "0"]
              and "Permission denied (publickey,password)" in deny and "not a public" in notkey,
              "%r; %s; %s %s" % (ssh, who.replace("\n", " "), deny[-60:], (out + out2)[:80]))
    ask = ("printf \"#!/bin/sh\\necho %s\\n\" > /tmp/ask; chmod 700 /tmp/ask; SSH_ASKPASS=/tmp/ask SSH_ASKPASS_REQUIRE=force "
           "ssh " + opts + " -o PubkeyAuthentication=no -o NumberOfPasswordPrompts=1 %s@127.0.0.1 whoami")
    unset = in_debian(vm, ask % ("test-Pass-1", "user"))[1]
    in_debian(vm, "echo user:test-Pass-1 | chpasswd; echo root:test-Pass-1 | chpasswd", user="root")
    right, wrong, root = [in_debian(vm, ask % a)[1].strip() for a in
                          (("test-Pass-1", "user"), ("wrong", "user"), ("test-Pass-1", "root"))]
    in_debian(vm, "passwd -l root", user="root")
    res.check("SSH: a password works once it is set, not before; never for root",
              right == "user" and all("Permission denied" in t for t in (unset, wrong, root)),
              "%s; before: %s" % (right, unset.strip()[-50:]))

    if vm.run("test -e /sys/power/wake_lock")[0] == 0:  # not in the M02's stand-in kernel
        dev_call(vm, "SetKeepRunning b true")
        held = "tantraos-dev" in wakelocks(vm)
        dev_call(vm, "SetKeepRunning b false")
        res.check("Keep running holds the phone awake", held and "tantraos-dev" not in wakelocks(vm), "held=%s" % held)
    else:
        print("SKIP  Keep running holds the phone awake: this kernel has no wakelocks")

    # root in Debian is not root of the phone
    rc, out = in_debian(vm, "mknod /tmp/d b 254 0; ls /dev/vd* /dev/mmc* /dev/block; ls /data; date -s 2020-01-01; "
                        "echo 1 > /proc/sys/kernel/sysrq; true", user="root")
    res.check("root in Debian: no disks, no phone folders, cannot set the clock",
              "mknod" in out and "not permitted" in out and out.count("No such file") >= 3
              and "cannot set date" in out, " ".join(out.split())[:200])
    wake_unlock(vm)
    launch(vm, SETTINGS_APP_ID)
    time.sleep(5)
    vm.screenshot(os.path.join(results, "dev-3-settings-servers.png"))
    rc, mem = vm.run("free -m | awk '/Mem/ {print $3}'; cat /sys/fs/cgroup/machine.slice/tantraos-debian.service/memory.current")

    # after a restart everything is back without touching the phone
    vm.send("systemctl reboot\n")
    vm.buf = b""
    vm.login(400)
    on = wait_for(lambda: dev_get(vm, "State") == "on", 180, 1)
    ftp = wait_for(lambda: banner(fwd[21]), 30)
    ssh = wait_for(lambda: banner(fwd[22]), 30)
    rc, out = vm.run("systemctl --failed --no-legend --plain | cat")
    res.check("after a restart Debian, FTP and SSH are reachable again, before unlocking",
              on and (ftp or "").startswith("220") and (ssh or "").startswith("SSH-2.0") and out == ""
              and lock_state(vm) == "locked",
              "%r %r; failed: %s; memory used, Debian: %s" % (ftp, ssh, out or "none", mem.replace("\n", " MB, ")))
    rc, out = in_debian(vm, "sudo systemctl poweroff")
    wait_for(lambda: vm.run("systemctl is-active tantraos-debian")[1] == "inactive", 60)
    dev_call(vm, "OpenShell s xterm")
    again = wait_for(lambda: vm.run("systemctl is-active tantraos-debian")[1] == "active", 90)
    res.check("Debian turned off from inside starts again with Terminal", bool(again), "")

    wake_unlock(vm)  # after the restart: opens the documents folder again
    # off: all of it goes, and with a PIN set turning it on again needs the PIN
    wait_for(lambda: dev_get(vm, "State") == "on", 60)
    rc, out = dev_call(vm, "Disable")
    off = wait_for(lambda: dev_get(vm, "State") == "off", 120, 1)
    rc, left = vm.run("command ls -A /data/dev | cat; cat /data/system/dev/config; nft list set inet filter dev_tcp | grep elements; "
                      "machinectl list --no-legend | cat; [ -e /data/user/t.sh ] && echo kept")
    res.check("turning it off deletes Debian and closes the ports; documents stay",
              off and left.split() == ["kept"] and banner(fwd[21]) == "" and banner(fwd[22]) == "",
              "%s; %s" % (left.replace("\n", " "), out[:80]))
    vm.run("echo %s | tantraos-pin set" % TEST_PIN)
    rc, wrong = dev_call(vm, 'Enable s "9999"')
    rc, none = dev_call(vm, 'Enable s ""')
    st = dev_get(vm, "State")
    vm.run("echo %s | tantraos-pin clear; rm -f /data/user/t.sh /data/user/t.out" % TEST_PIN)
    res.check("with a PIN set, developer mode needs it", "Wrong PIN" in wrong and "Wrong PIN" in none and st == "off",
              "%s; %s" % (wrong[:60], st))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--size", type=int, default=64, choices=[64, 128])
    ap.add_argument("--only", choices=["boot", "ui", "update", "dev", "web"],
                    help="one part; each has its own folders, so parts can run at the same time")
    ap.add_argument("--keep", action="store_true", help="keep the VM run directory afterwards")
    ap.add_argument("--ram", type=int, default=2048, help="guest RAM in MB (the phone targets 2048)")
    args = ap.parse_args()

    if not os.path.exists(os.path.join(ROOT, "out", "images", "tantraos-disk.img")):
        sys.exit("no image: run `make build` first")
    global RESULTS
    if args.only:
        RESULTS += "-" + args.only
    shutil.rmtree(RESULTS, ignore_errors=True)
    os.makedirs(RESULTS)
    run_dir = os.path.join(ROOT, "out", "test-run" + ("-main-" + args.only if args.only else ""))

    res = Results()
    vm = VM(args.size, run_dir, os.path.join(RESULTS, "serial.log"), args.ram)
    start = time.time()
    try:
        image_suite(res)
        if args.only not in ("update", "dev", "web"):
            vm.start()
            if args.only != "ui":
                boot_suite(vm, res, args.size)
            else:
                vm.login()
            if args.only != "boot":
                ui_suite(vm, res)
    except Exception as e:  # a hang or crash is a failure, not a traceback
        res.check("test run completed", False, "%s: %s" % (type(e).__name__, e))
    finally:
        vm.stop()
        if not args.keep:
            shutil.rmtree(run_dir, ignore_errors=True)
    if args.only in (None, "boot"):
        try:
            verity_suite(res, args.size, args.ram)
        except Exception as e:
            res.check("modified root partition does not boot", False, "%s: %s" % (type(e).__name__, e))
    if args.only in (None, "update"):
        try:
            update_suite(res, args.size, args.ram)
        except Exception as e:
            res.check("update suite completed", False, "%s: %s" % (type(e).__name__, e))
    if args.only in (None, "dev"):
        fwd = {21: free_port(), 22: free_port()}
        os.environ["HOSTFWD"] = ",".join("hostfwd=tcp:127.0.0.1:%d-:%d" % (h, g) for g, h in fwd.items())
        vm = VM(args.size, run_dir + "-dev", os.path.join(RESULTS, "serial-dev.log"), args.ram)
        try:
            vm.start()
            dev_suite(vm, res, fwd, RESULTS)
        except Exception as e:
            res.check("developer mode suite completed", False, "%s: %s" % (type(e).__name__, e))
        finally:
            vm.stop()
            if not args.keep:
                shutil.rmtree(run_dir + "-dev", ignore_errors=True)

    if args.only in (None, "web"):
        vm = VM(args.size, run_dir + "-web", os.path.join(RESULTS, "serial-web.log"), args.ram)
        try:
            vm.start()
            web_suite(vm, res, RESULTS)
        except Exception as e:
            res.check("browser suite completed", False, "%s: %s" % (type(e).__name__, e))
        finally:
            vm.stop()
            if not args.keep:
                shutil.rmtree(run_dir + "-web", ignore_errors=True)

    header = "TantraOS image test: %d GB disk, %d MB RAM, %.0f s" % (args.size, args.ram, time.time() - start)
    res.write(os.path.join(RESULTS, "summary.txt"), header)
    print("\n%s: %d passed, %d failed. Results in %s/"
          % (header, len(res.rows) - len(res.failed), len(res.failed), os.path.relpath(RESULTS, ROOT)))
    sys.exit(1 if res.failed else 0)


if __name__ == "__main__":
    main()
