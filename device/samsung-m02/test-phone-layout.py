#!/usr/bin/env python3
"""Boot the Galaxy M02 phone image's boot path in QEMU and check it.

Uses device/samsung-m02/qemu-phone-layout.sh: the QEMU stand-in's kernel with
the phone's initramfs, super.img and partition names, so it tests the slot
choice, the device-mapper root, the hand-over to systemd, /data and charger
mode; not the phone's drivers. Run on the host after `make m02-build` and
`make m02-phone-build`:

    device/samsung-m02/test-phone-layout.py
    device/samsung-m02/test-phone-layout.py dev    # developer mode: Debian on 4.14 (internet needed)
    device/samsung-m02/test-phone-layout.py web    # the 32-bit Browser: pages, sign-ins, video

They have their own disks and can run at the same time.
The serial logs go to out-m02phone/qemu-test/.
"""
import importlib.util
import os
import re
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
# M02_BUILDS: the folder holding out-m02 and out-m02phone, when it is not
# this tree (e.g. this branch checked out as a worktree).
OUT = os.path.join(os.environ.get("M02_BUILDS", ROOT), "out-m02phone")
RUN = os.path.join(OUT, "qemu-test")
spec = importlib.util.spec_from_file_location("ti", os.path.join(ROOT, "tools", "test-image.py"))
ti = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ti)


class PhoneVM(ti.VM):
    """The phone's boot path; keeps the disk between starts unless fresh=True."""

    def start(self, fresh=True, append=""):
        if fresh:
            subprocess.run(["rm", "-rf", self.run_dir], check=True)
        os.makedirs(self.run_dir, exist_ok=True)
        env = dict(os.environ, GUI="shot", RUN_DIR=self.run_dir, APPEND=append)
        self.buf = b""
        self.proc = subprocess.Popen([os.path.join(ROOT, "device/samsung-m02/qemu-phone-layout.sh")],
                                     stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.STDOUT, env=env)
        os.set_blocking(self.proc.stdout.fileno(), False)


def metadata_state():
    """The A/B block, read from the disk image (metadata starts at sector 2048)."""
    with open(os.path.join(RUN, "disk.img"), "rb") as f:
        f.seek(2048 * 512)
        return f.read(512).rstrip(b"\0").decode(errors="replace")


def screen_checks(vm, res):
    """The phone's screen settings (weston-output.ini): 720x1600 at scale 2,
    which is 360x800 dp. QEMU's screen has the phone's size here."""
    ti.SCREEN_W, ti.SCREEN_H = 720, 1600      # for tap/swipe (tablet coordinates)
    dp = lambda v: int(round(v * 2))          # dp to px at scale 2
    shots = os.path.join(OUT, "qemu-test")

    def shot(name):
        return vm.screenshot(os.path.join(shots, name))

    ok = ti.wait_for(lambda: ti.lock_state(vm) == "locked", 120)
    rc, out = vm.run("journalctl -o cat -u tantraos-shell | grep -c 'tantraos-home: buffer scale 2'")
    img = None
    for _ in range(20):
        time.sleep(1)
        img = shot("screen-1-lock.png")
        if img.w == 720 and img.brightness((dp(70), dp(160), dp(290), dp(215))) > 60:
            break
    res.check("screen: 720x1600, home screen at scale 2", ok and out.strip() == "1" and img.w == 720
              and img.h == 1600, "locked=%s, scale line %s, %dx%d" % (ok, out.strip(), img.w, img.h))
    # the lock screen's clock (about 160-215 dp high, centred) is drawn in the right
    # place: so the layout is 360 dp wide, not 720
    clock = img.brightness((dp(70), dp(160), dp(290), dp(215)))
    below = img.brightness((dp(60), dp(300), dp(300), dp(350)))
    res.check("screen: lock screen laid out in dp", clock > below + 25, "clock area %.0f, below %.0f" % (clock, below))

    # input at scale 2: swipe up unlocks, a tap opens Terminal, which gets the
    # whole screen below the status bar in dp
    # the first swipe is sometimes lost in QEMU (as in make test), so up to three
    unlocked = False
    for _ in range(3):
        if ti.screen_state(vm) == "off":  # the idle timeout (120 s) may have turned it off
            vm.chord("power")
            ti.wait_for(lambda: ti.screen_state(vm) == "on", 10)
            time.sleep(1.5)
        vm.swipe(360, dp(600), dp(260))
        unlocked = ti.wait_for(lambda: ti.lock_state(vm) == "unlocked", 10)
        if unlocked:
            break
    vm.tap(dp(332 / 1.5), dp(337 / 1.5))
    opened = False
    for _ in range(20):
        time.sleep(1)
        # Terminal's black area; the on-screen keyboard comes up below it
        if shot("screen-2-terminal.png").brightness((0, dp(50), dp(360), dp(500))) < 10:
            opened = True
            break
    rc, out = vm.run("grep -h 'app_id=%s' /run/tantraos/weston.log | tail -n 1" % ti.TERMINAL_APP_ID)
    m = re.search(r"size=(\d+)x(\d+) pos=(-?\d+),(-?\d+)", out)
    got = tuple(int(v) for v in m.groups()) if m else None
    res.check("screen: touch-sized input works, apps get 360 dp above the navigation bar", unlocked and opened and got == (360, 724, 0, 28),
              "unlocked=%s opened=%s window %s" % (unlocked, opened, got))
    vm.type_keys("exit\n")

    # the apps are packages built for 32-bit ARM, installed at the first boot
    rc, out = vm.run("tantraos-app list")
    origins = [l.split()[-1] for l in out.splitlines() if len(l.split()) == 3]
    res.check("app packages installed at first boot (9)",
              origins == ["preinstall"] * 9 and "Music" in out, out)

    # the apps from master open at scale 2 on the phone's 32-bit userspace
    # (their sandbox needs kernel patch 0018); after Terminal has gone
    ti.wait_for(lambda: not ti.terminal_pids(vm), 15)
    time.sleep(1)
    opened = {}
    for desktop_id, binary in (("org.tantraos.apps.Notes", "tantraos-notes"),
                               ("org.tantraos.apps.Calendar", "tantraos-calendar"),
                               ("org.tantraos.apps.Gallery", "tantraos-gallery"),
                               ("org.gnome.Calculator", "gnome-calculator")):
        ok = ti.launch_and_wait(vm, desktop_id, desktop_id) or ti.launch_and_wait(vm, desktop_id, desktop_id)
        win = ti.app_window(vm, desktop_id)
        rc, pid = vm.run("pidof %s" % binary)
        opened[desktop_id.split(".")[-1]] = bool(ok) and win is not None and win[:4] == (360, 724, 0, 28) and rc == 0
        shot("screen-3-%s.png" % desktop_id.split(".")[-1].lower())
        vm.chord("meta_l", "h")
        time.sleep(1)
    vm.run("kill $(pidof tantraos-notes tantraos-calendar tantraos-gallery gnome-calculator) 2>/dev/null; true")
    res.check("Notes, Calendar, Gallery and Calculator open at 360 dp", all(opened.values()), str(opened))


def checklist_checks(vm, res):
    """tantraos-check in QEMU: the phone's own hardware is missing here, so its
    checks fail; the system and screen checks must pass, and the report and
    logs must be saved. The timer runs it 90 s after boot with a notification."""
    rc, out = vm.run("tantraos-check 2>&1 | tail -n 60", timeout=120)
    must = ["booted from a slot", "root file system read-only", "/data is F2FS", "memory about 2 GB",
            "zram swap on", "no failed services", "Weston running", "home screen at scale 2"]
    missing = [m for m in must if not re.search(r"^PASS  " + re.escape(m), out, re.M)]
    summary = re.search(r"^(\d+) passed, (\d+) failed", out, re.M)
    res.check("checklist: system and screen checks pass", not missing and summary is not None,
              "missing %s; %s" % (missing, summary.group(0) if summary else "no summary"))
    rc, files = vm.run("command ls $(command ls -1d /data/tantraos-check/*/ | tail -n 1) | cat")
    res.check("checklist: report and logs saved", files.split() == ["cmdline.txt", "dmesg.txt", "journal.txt",
                                                                     "report.txt", "weston.log"], files)
    timer = ti.wait_for(lambda: "Hardware check" in vm.run(ti.LIST_CALL)[1], 150)
    rc, usb = vm.run("systemctl is-active tantraos-usb-console; journalctl -o cat -u tantraos-usb-console | grep tantraos-usb-console")
    res.check("checklist after boot, with a notification; USB console skips without a controller",
              timer and usb.startswith("active") and "no USB device controller" in usb, usb.replace("\n", " "))


def main():
    res = ti.Results()
    os.makedirs(RUN, exist_ok=True)
    vm = PhoneVM(0, RUN, os.path.join(OUT, "qemu-test.log"))
    vm.start()
    try:
        vm.login(400)
        rc, slot = vm.run("cat /run/tantraos-boot/slot")
        res.check("first boot on slot a", slot == "a", slot)
        rc, out = vm.run("findmnt -no SOURCE,OPTIONS / | cat")
        res.check("root is the slot, read only", out.startswith("/dev/mapper/vroot") and "ro" in out.split()[1].split(","), out)
        rc, out = vm.run("findmnt -no SOURCE,FSTYPE /data | cat; readlink -f /dev/disk/by-partlabel/userdata")
        lines = out.splitlines()
        res.check("/data is F2FS on userdata", len(lines) == 2 and "f2fs" in lines[0] and lines[0].split()[0] == lines[1], out)
        rc, mid = vm.run("cat /etc/machine-id")
        res.check("machine-id from the metadata block", re.fullmatch(r"[0-9a-f]{32}", mid) is not None
                  and "machine_id=" + mid in metadata_state(), mid)
        ok = ti.wait_for(lambda: vm.run("systemctl is-system-running")[1] in ("running", "degraded"), 120)
        rc, failed = vm.run("systemctl --failed --no-legend --plain | cat")
        res.check("no failed units", ok and failed == "", failed or "none")
        state = metadata_state()
        res.check("slot a confirmed good", "active=a" in state and "ok_a=1" in state, state.replace("\n", " "))
        screen_checks(vm, res)
        checklist_checks(vm, res)
        vm.run("echo kept > /data/phone-test")
        vm.send("systemctl reboot\n")
        vm.buf = b""
        vm.login(400)
        rc, mid2 = vm.run("cat /etc/machine-id")
        res.check("machine-id kept across reboot", mid2 == mid, mid2)
        rc, slot = vm.run("cat /run/tantraos-boot/slot")
        res.check("slot a after reboot", slot == "a", slot)
        rc, out = vm.run("cat /data/phone-test")
        res.check("/data kept", out == "kept", out)
        ok = ti.wait_for(lambda: vm.run("systemctl is-system-running")[1] in ("running", "degraded"), 120)
        rc, failed = vm.run("systemctl --failed --no-legend --plain | cat")
        res.check("no failed units after reboot", ok and failed == "", failed or "none")
        rc, out = vm.run("systemctl is-active tantraos-powerd; busctl --system get-property org.tantraos.Power "
                         "/org/tantraos/Power org.tantraos.Power1 Level")
        res.check("powerd runs (no battery in QEMU)", out.split() == ["active", "i", "-1"], out.replace("\n", " "))
        # no PowerVR chip here: the check at start-up must leave everything on the CPU
        rc, out = vm.run("systemctl is-active tantraos-gpu-check; ls /run/tantraos-gpu | wc -l; "
                         "ls /vendor/lib/egl/libEGL_mtk.so /system/vendor/lib/hw/gralloc.rogue.so /vendor/firmware/rgx.fw | wc -l")
        res.check("graphics chip: libraries in place, and apps stay on the CPU without it",
                  out.split() == ["active", "0", "3"], out.replace("\n", " "))
        rc, conf = vm.run("grep -v '^#' /etc/tantraos/power.conf | grep . | tr '\\n' ' '; "
                          "journalctl -o cat -u tantraos-powerd | grep -c 'suspend off'")
        res.check("power.conf: suspend on, awake while plugged in; off in QEMU",
                  "suspend = yes" in conf and "stay-awake-plugged = yes" in conf
                  and conf.split()[-1] != "0", conf)
        vm.send("systemctl poweroff\n")
        vm.proc.wait(120)
    finally:
        vm.stop()

    # Charger mode: what LK does when a charger is plugged into a phone that is
    # off. With no charger in QEMU, powerd turns the phone off again; the A/B
    # state must not change (no try burnt, nothing confirmed). Start it from a
    # slot that is not confirmed yet, as after an update, with 2 tries left.
    with open(os.path.join(RUN, "disk.img"), "r+b") as f:
        state = metadata_state().replace("ok_a=1", "ok_a=0").replace("tries_a=3", "tries_a=2")
        f.seek(2048 * 512)
        f.write(state.encode().ljust(512, b"\0"))
    before = metadata_state()
    vm = PhoneVM(0, RUN, os.path.join(OUT, "qemu-test-charger.log"))
    vm.start(fresh=False, append="androidboot.mode=charger")
    try:
        reached = off = False
        try:
            vm.expect(rb"Reached target .*TantraOS charger mode", 300)
            reached = True
            end = time.time() + 120
            while vm.proc.poll() is None and time.time() < end:
                try:
                    vm._pump(1.0)
                except RuntimeError:
                    break
            off = vm.proc.poll() is not None
        except (TimeoutError, RuntimeError) as e:
            print(e)
        log = open(os.path.join(OUT, "qemu-test-charger.log"), "rb").read()
        res.check("charger mode: only the charger target", reached and b"login:" not in log
                  and b"Multi-User System" not in log, "reached=%s" % reached)
        res.check("charger mode: no charger, so it turns off", off, "QEMU exited=%s" % off)
        after = metadata_state()
        res.check("charger mode leaves the A/B state alone", after == before, after.replace("\n", " "))
    finally:
        vm.stop()

    print("%d/%d passed" % (len(res.rows) - len(res.failed), len(res.rows)))
    return 1 if res.failed else 0


def dev_main():
    """Developer mode (M10) on the phone's kernel version and 32-bit userspace."""
    run = os.path.join(OUT, "qemu-test-dev")
    fwd = {21: ti.free_port(), 22: ti.free_port()}
    os.environ["HOSTFWD"] = ",".join("hostfwd=tcp:127.0.0.1:%d-:%d" % (h, g) for g, h in fwd.items())
    ti.SCREEN_W, ti.SCREEN_H = 720, 1600
    res = ti.Results()
    vm = PhoneVM(0, run, os.path.join(OUT, "qemu-test-dev.log"))
    try:
        vm.start()
        ti.dev_suite(vm, res, fwd, run)
    except Exception as e:
        res.check("developer mode suite completed", False, "%s: %s" % (type(e).__name__, e))
    finally:
        vm.stop()
    print("%d/%d passed" % (len(res.rows) - len(res.failed), len(res.rows)))
    return 1 if res.failed else 0


def web_main():
    """The Browser built for 32-bit ARM, with master's test site. QEMU has no
    sound card here, so video without sound only."""
    sys.path.insert(0, os.path.join(ROOT, "tools"))
    import testweb
    site, host = testweb.Site, "10.0.2.2:%d" % testweb.serve()
    run = os.path.join(OUT, "qemu-test-web")
    ti.SCREEN_W, ti.SCREEN_H = 720, 1600
    ti.BROWSER_ADDRESS = (360, 1376)          # the address bar, 688 dp down
    res = ti.Results()
    vm = PhoneVM(0, run, os.path.join(OUT, "qemu-test-web.log"))

    def go(path, wait=3):
        n = len(site.hits)
        for _ in range(2):                    # a tap can come before the window is ready
            ti.browser_go(vm, host + path)
            if ti.wait_for(lambda: any(h.startswith(path) for h in site.hits[n:]), 20):
                time.sleep(wait)
                return True
        return False

    def report(name, timeout=30):
        got = ti.wait_for(lambda: site.reports.get(name), timeout)
        return got[-1] if got else {}

    try:
        vm.start()
        vm.login(400)
        ti.wait_for(lambda: ti.lock_state(vm) == "locked", 120)
        ti.wake_unlock(vm)
        time.sleep(3)
        ok = ti.launch_and_wait(vm, ti.BROWSER_APP_ID, ti.BROWSER_APP_ID, 90)
        win = ti.app_window(vm, ti.BROWSER_APP_ID)
        time.sleep(5)
        opened = go("/page.html")
        vm.screenshot(os.path.join(run, "web-1-page.png"))
        res.check("the 32-bit Browser opens a page at 360 dp", bool(ok and opened) and win[:4] == (360, 724, 0, 28),
                  "window %s, page asked for=%s" % (win, opened))
        f = go("/features.html") and report("features") or {}
        res.check("WebSocket, storage, WebAssembly; audio and video formats",
                  f.get("ws") == "pong:ping" and f.get("idb") == "true" and f.get("wasm") == "object"
                  and all(f.get(k) in ("probably", "maybe") for k in ("h264", "vp9", "vp8", "mp3", "aac")), str(f))
        go("/opener.html")
        vm.tap(360, 700)
        n = report("newtab")
        res.check("a page in a new tab has the same size and scale as in the first",
                  "dpr" in n and (n.get("dpr"), n.get("width")) == (f.get("dpr"), f.get("width")), "%s, first %s" % (n, f.get("dpr")))
        vm.tap(360, 700)                      # Allow: closes it
        time.sleep(2)
        f = go("/grow.html") and report("grow", 60) or {}
        res.check("a page with many growing objects does not crash the web process", f.get("rounds") == "20", str(f))
        for clip in ("clip-vp8.webm", "clip-h264.mp4"):
            site.reports.pop("media", None)
            go("/media.html?src=" + clip)
            vm.tap(360, 860)
            m = report("media")
            vm.screenshot(os.path.join(run, "web-2-%s.png" % clip.split(".")[0]))
            res.check("plays " + clip, "error" not in m and int(m.get("w", 0)) > 0 and int(m.get("lit", 0)) > 60, str(m))
        go("/login")
        time.sleep(3)
        vm.run("kill -9 $(pidof epiphany)")
        time.sleep(2)
        site.cookies.clear()
        ti.launch_and_wait(vm, ti.BROWSER_APP_ID, ti.BROWSER_APP_ID, 90)
        time.sleep(5)
        go("/whoami")
        kept = site.cookies.get("/whoami", "")
        res.check("a sign-in is kept when the app is killed", "sid=" in kept, kept)
        rc, out = vm.run("journalctl -b -o cat | grep -E 'segfault|Main process exited, code=(killed|dumped)|unhandled signal' | head -n 3")
        res.check("no crash on the way", out.strip() == "", out)
    except Exception as e:
        res.check("browser suite completed", False, "%s: %s" % (type(e).__name__, e))
    finally:
        vm.stop()
    print("%d/%d passed" % (len(res.rows) - len(res.failed), len(res.rows)))
    return 1 if res.failed else 0


if __name__ == "__main__":
    sys.exit({"dev": dev_main, "web": web_main}.get(" ".join(sys.argv[1:]), main)())
