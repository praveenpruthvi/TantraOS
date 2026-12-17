#!/usr/bin/env python3
"""Boot the Galaxy M02 phone image's boot path in QEMU and check it.

Uses device/samsung-m02/qemu-phone-layout.sh: the QEMU stand-in's kernel with
the phone's initramfs, super.img and partition names, so it tests the slot
choice, the device-mapper root, the hand-over to systemd, /data and charger
mode; not the phone's drivers. Run on the host after `make m02-build` and
`make m02-phone-build`:

    device/samsung-m02/test-phone-layout.py

The serial logs go to out-m02phone/qemu-test/.
"""
import importlib.util
import os
import re
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
RUN = os.path.join(ROOT, "out-m02phone", "qemu-test")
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


def main():
    res = ti.Results()
    os.makedirs(RUN, exist_ok=True)
    vm = PhoneVM(0, RUN, os.path.join(ROOT, "out-m02phone", "qemu-test.log"))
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
    vm = PhoneVM(0, RUN, os.path.join(ROOT, "out-m02phone", "qemu-test-charger.log"))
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
        log = open(os.path.join(ROOT, "out-m02phone", "qemu-test-charger.log"), "rb").read()
        res.check("charger mode: only the charger target", reached and b"login:" not in log
                  and b"Multi-User System" not in log, "reached=%s" % reached)
        res.check("charger mode: no charger, so it turns off", off, "QEMU exited=%s" % off)
        after = metadata_state()
        res.check("charger mode leaves the A/B state alone", after == before, after.replace("\n", " "))
    finally:
        vm.stop()

    print("%d/%d passed" % (len(res.rows) - len(res.failed), len(res.rows)))
    return 1 if res.failed else 0


if __name__ == "__main__":
    sys.exit(main())
