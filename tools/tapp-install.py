#!/usr/bin/env python3
"""tapp-install.py: installs app packages on a phone over its USB serial console.

  tapp-install.py [--tty /dev/ttyACM0] [--defconfig FILE] PKG.tapp...

For development images, whose USB console takes a root login (release images
have none: apps come from the phone itself there). The package is sent
base64-encoded in pieces, then installed with tantraos-app, which checks its
signature on the phone.

The root password is read from the image's defconfig
(BR2_TARGET_GENERIC_ROOT_PASSWD), or from $TANTRAOS_ROOT_PW, and never
printed. The serial device needs the dialout group: run it with
sg dialout -c "..." if the session does not have it yet.
"""
import argparse
import base64
import errno
import os
import re
import select
import sys
import termios
import time
import tty

HERE = os.path.dirname(os.path.abspath(__file__))


class Console:
    def __init__(self, dev):
        self.fd = os.open(dev, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        tty.setraw(self.fd)
        termios.tcflush(self.fd, termios.TCIOFLUSH)
        self.buf = b""

    def write(self, text):
        data = text.encode()
        while data:
            try:
                data = data[os.write(self.fd, data):]
            except OSError as e:
                if e.errno != errno.EAGAIN:
                    raise
                time.sleep(0.02)

    def read_until(self, pattern, timeout):
        rx = re.compile(pattern)
        end = time.time() + timeout
        while time.time() < end:
            m = rx.search(self.buf)
            if m:
                out, self.buf = self.buf[:m.end()], self.buf[m.end():]
                return out
            if select.select([self.fd], [], [], 0.2)[0]:
                try:
                    self.buf += os.read(self.fd, 65536)
                except OSError as e:
                    if e.errno != errno.EAGAIN:
                        raise
        out, self.buf = self.buf, b""
        return out

    def run(self, cmd, timeout=30):
        """Runs cmd; returns (exit status, output)."""
        self.write("%s; echo __RC=$?__\n" % cmd)
        out = self.read_until(rb"__RC=(\d+)__", timeout)
        m = re.search(rb"__RC=(\d+)__", out)
        text = out.decode(errors="replace").replace("\r", "")
        # drop the echoed command line and the marker
        lines = [l for l in text.splitlines() if "__RC=" not in l]
        return (int(m.group(1)) if m else -1), "\n".join(lines).strip()

    def login(self, password):
        """A root shell without echo, checked with a command: the prompt found
        first may be stale (the login prompt restarts when it times out)."""
        for _ in range(3):
            self.buf = b""
            self.write("\n")
            first = self.read_until(rb"login: |# $|# \x1b", 5)
            if b"login: " in first:
                self.write("root\n")
                if b"Password: " not in self.read_until(rb"Password: ", 10):
                    continue  # never type the password at anything else
                self.write(password + "\n")
                if b"Login incorrect" in self.read_until(rb"# |Login incorrect", 15):
                    sys.exit("tapp-install.py: root login failed")
            self.write("stty -echo\n")
            self.read_until(rb"# ", 3)
            if self.run("test $(id -u) = 0", 5)[0] == 0:
                return
            time.sleep(2)
        sys.exit("tapp-install.py: no root shell on the console")


def password(defconfig):
    pw = os.environ.get("TANTRAOS_ROOT_PW")
    if pw:
        return pw
    for path in [defconfig] if defconfig else []:
        m = re.search(r'^BR2_TARGET_GENERIC_ROOT_PASSWD="(.*)"', open(path).read(), re.M)
        if m:
            return m.group(1)
    sys.exit("tapp-install.py: give --defconfig of the phone's image, or set TANTRAOS_ROOT_PW")


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("--tty", default="/dev/ttyACM0")
    p.add_argument("--defconfig", default=os.path.join(HERE, "..", "buildroot", "configs", "tantraos_m02_defconfig"))
    p.add_argument("packages", nargs="+")
    a = p.parse_args()
    defconfig = a.defconfig if os.path.exists(a.defconfig) else None
    con = Console(a.tty)
    con.login(password(defconfig))
    failed = 0
    for pkg in a.packages:
        name = os.path.basename(pkg)
        b64 = base64.b64encode(open(pkg, "rb").read()).decode()
        remote = "/tmp/" + re.sub(r"[^A-Za-z0-9._-]", "_", name)
        con.run("rm -f %s.b64" % remote)
        step = 3000
        for i in range(0, len(b64), step):
            rc, out = con.run("printf %%s %s >> %s.b64" % (b64[i:i + step], remote))
            if rc != 0:
                sys.exit("tapp-install.py: sending %s failed: %s" % (name, out))
            print("\r%s: sent %d%%" % (name, min(100, (i + step) * 100 // len(b64))), end="", flush=True)
        print()
        rc, out = con.run("base64 -d %s.b64 > %s && rm -f %s.b64 && tantraos-app install %s 2>&1; "
                          "s=$?; rm -f %s; (exit $s)" % (remote, remote, remote, remote, remote), timeout=120)
        print(out)
        failed += rc != 0
    con.write("stty echo\n")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
