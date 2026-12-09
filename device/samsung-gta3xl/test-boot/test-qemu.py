#!/usr/bin/env python3
"""QEMU check of the SM-T515 first-boot test (make gta3xl-test-qemu).

Boots out/gta3xl/wrapper-virt.bin, the same wrapper code and kernel Image as the
tablet image, with a QEMU virt device tree instead of the tablet's, and checks:

  - the wrapper relocates the kernel and hands over *its* device tree (QEMU's
    own has no command line; ours has rdinit=/init),
  - the test init reports memory, partitions and input devices,
  - a misc partition saying "boot-recovery" gets its command cleared, and
    nothing else in misc changes,
  - the power key reboots (QEMU's virt power button is a gpio-keys KEY_POWER).

The display and DECON parts of the wrapper (-DNO_DISPLAY) can only be checked
on the tablet.
"""
import json
import os
import re
import socket
import subprocess
import sys
import tempfile
import time

O = "/work/out/gta3xl"
WRAPPED = O + "/wrapper-virt.bin"
MIB = 1024 * 1024
SFDISK = "/work/out/host/sbin/sfdisk"  # Buildroot host tool; the builder image has none
RECOVERY_FIELD = b"recovery\n--show_text\n"


def make_disk(path):
    """4 MiB disk, GPT with 'boot' and 'misc'; misc says boot-recovery. Returns misc's offset."""
    with open(path, "wb") as f:
        f.truncate(4 * MIB)
    script = "label: gpt\nsize=1MiB, name=boot\nsize=1MiB, name=misc\n"
    subprocess.run([SFDISK, "-q", path], input=script.encode(), check=True)
    parts = json.loads(subprocess.run([SFDISK, "-J", path], capture_output=True,
                                      check=True).stdout)["partitiontable"]["partitions"]
    off = parts[1]["start"] * 512
    with open(path, "r+b") as f:
        f.seek(off)
        f.write(b"boot-recovery".ljust(32, b"\0") + b"\0" * 32 + RECOVERY_FIELD)
    return off


def qmp(sock_path, cmd):
    s = socket.socket(socket.AF_UNIX)
    s.connect(sock_path)
    f = s.makefile("rw")
    f.readline()
    for c in ({"execute": "qmp_capabilities"}, {"execute": cmd}):
        f.write(json.dumps(c) + "\n")
        f.flush()
        f.readline()
    s.close()


def main():
    if not os.path.exists(WRAPPED):
        sys.exit("build first: make gta3xl-test")
    tmp = tempfile.mkdtemp(prefix="gta3xl-qemu-")
    disk, qsock = tmp + "/disk.img", tmp + "/qmp.sock"
    misc_off = make_disk(disk)

    # Must match the machine the device tree was dumped from (build.sh).
    q = subprocess.Popen(
        ["qemu-system-aarch64", "-M", "virt", "-cpu", "cortex-a72", "-smp", "4", "-m", "3G",
         "-nic", "none", "-display", "none", "-no-reboot", "-serial", "stdio", "-monitor", "none",
         "-qmp", "unix:%s,server,nowait" % qsock, "-kernel", WRAPPED,
         "-drive", "file=%s,if=none,format=raw,id=d" % disk, "-device", "virtio-blk-pci,drive=d"],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    os.set_blocking(q.stdout.fileno(), False)

    log = ""
    def wait_for(pattern, timeout):
        nonlocal log
        end = time.time() + timeout
        while time.time() < end:
            chunk = q.stdout.read()
            if chunk:
                log += chunk.decode(errors="replace")
            m = re.search(pattern, log, re.M)
            if m:
                return m
            if q.poll() is not None:
                return re.search(pattern, log, re.M)
            time.sleep(0.1)
        return None

    results = []
    def check(name, ok, detail=""):
        results.append(ok)
        print("%s  %s%s" % ("PASS" if ok else "FAIL", name, "  (%s)" % detail if detail and not ok else ""))

    check("kernel starts with the wrapper's device tree",
          bool(wait_for(r"Kernel command line: .*rdinit=/init", 60)))
    check("test init runs", bool(wait_for(r"TantraOS first boot test", 60)))
    m = wait_for(r"^memory\s+(\d+) MB total", 10)
    check("memory reported", bool(m) and int(m.group(1)) > 2500, m.group(0) if m else "")
    check("misc partition found", bool(wait_for(r"^\s+vda2\s+1 MB\s+misc", 30)))
    check("boot-recovery seen", bool(wait_for(r'^misc\s+/dev/vda2 command "boot-recovery"', 10)))
    check("boot-recovery cleared", bool(wait_for(r"^misc\s+cleared", 10)))
    check("power key input found", bool(wait_for(r"^input\s+/dev/input/event\d+: gpio-keys", 10)))
    ready = wait_for(r"Press Power to reboot", 10)
    check("waiting for keys", bool(ready))

    if ready:
        qmp(qsock, "system_powerdown")
    check("power key reported", bool(wait_for(r"Power \(116\) down", 10)))
    check("power key reboots", bool(wait_for(r"Power pressed: rebooting", 10)))
    try:
        q.wait(20)
        exited = True
    except subprocess.TimeoutExpired:
        exited = False
        q.kill()
        q.wait()
    check("machine reset (QEMU exits with -no-reboot)", exited)
    rest = q.stdout.read()
    if rest:
        log += rest.decode(errors="replace")

    with open(disk, "rb") as f:
        f.seek(misc_off)
        blk = f.read(64 + len(RECOVERY_FIELD))
    check("misc: command zeroed, rest unchanged",
          blk[:32] == b"\0" * 32 and blk[64:] == RECOVERY_FIELD, repr(blk[:40]))

    open(O + "/test-qemu.log", "w").write(log)
    print("log: out/gta3xl/test-qemu.log")
    print("%d/%d passed" % (sum(results), len(results)))
    sys.exit(0 if all(results) else 1)


if __name__ == "__main__":
    main()
