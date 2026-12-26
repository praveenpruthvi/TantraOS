#!/usr/bin/env python3
"""Tests tantraos-app on a PC, as a fake root in a user namespace (unshare -r).

  test-host.py TANTRAOS_APP_BINARY ROOT

The binary must be built for this PC with -DROOT_PREFIX='"ROOT"' (make
test-host does both). Packages are made with tools/tapp.py and a throwaway
key; the hostile ones are put together by hand.
"""
import gzip
import io
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "tools"))
import tapp  # noqa: E402

BIN, ROOT = sys.argv[1], sys.argv[2]
APPS = ROOT + "/data/apps"
passed = failed = 0


def check(name, ok, detail=""):
    global passed, failed
    print("%s  %-60s %s" % ("PASS" if ok else "FAIL", name, "" if ok else detail))
    passed, failed = passed + bool(ok), failed + (not ok)


def run(*args):
    r = subprocess.run(["unshare", "-r", BIN] + list(args), stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       text=True)
    return r.returncode, r.stdout.strip()


def app_tree(d, app_id, version, extra=None):
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(d + "/bin")
    os.makedirs(d + "/share/applications")
    with open(d + "/bin/hello", "w") as f:
        f.write("#!/bin/sh\necho hello %s\n" % version)
    os.chmod(d + "/bin/hello", 0o4755)  # set-uid: the installer must drop it
    with open(d + "/share/applications/%s.desktop" % app_id, "w") as f:
        f.write("[Desktop Entry]\nType=Application\nName=Hello\nExec=hello\nTryExec=hello\n"
                "X-TantraOS-Access=system-bus\nX-TantraOS-Permissions=network\n")
    os.symlink("bin/hello", d + "/hello-link")
    for path, text in (extra or {}).items():
        os.makedirs(os.path.dirname(d + "/" + path), exist_ok=True)
        with open(d + "/" + path, "w") as f:
            f.write(text)


def pack(tmp, key, app_id, version, arch="x86_64", platform=1, extra=None):
    d = os.path.join(tmp, "tree")
    app_tree(d, app_id, version, extra)
    out = os.path.join(tmp, "%s-%s-%s.tapp" % (app_id, version, os.path.basename(key)))
    subprocess.run([sys.executable, os.path.join(HERE, "..", "..", "tools", "tapp.py"), "pack", "--id", app_id,
                    "--name", "Hello", "--version", version, "--arch", arch, "--platform", str(platform),
                    "--key", key, d, out], check=True, stdout=subprocess.DEVNULL)
    return out


def hostile(tmp, key, app_id, entries, name):
    """A correctly signed package whose payload holds the given tar entries."""
    buf = io.BytesIO()
    with gzip.GzipFile(fileobj=buf, mode="wb", mtime=0) as gz:
        with tarfile.open(fileobj=gz, mode="w", format=tarfile.USTAR_FORMAT) as t:
            for e in entries:
                info = tarfile.TarInfo(e["name"])
                info.type = e.get("type", tarfile.REGTYPE)
                info.linkname = e.get("link", "")
                data = e.get("data", b"")
                info.size = len(data) if info.type == tarfile.REGTYPE else 0
                info.mode = 0o755 if info.type == tarfile.DIRTYPE else 0o644
                t.addfile(info, io.BytesIO(data) if info.size else None)
    payload = buf.getvalue()
    manifest = ("Format=1\nId=%s\nName=Bad\nVersion=1\nArch=x86_64\nPlatform=1\nKey=%s\n" % (
        app_id, tapp.public_key_hex(key))).encode()
    sig = tapp.sign(key, tapp.signed_text(manifest, payload))
    out = os.path.join(tmp, name + ".tapp")
    with tarfile.open(out, "w", format=tarfile.USTAR_FORMAT) as t:
        tapp.member(t, "manifest", manifest)
        tapp.member(t, "payload.tar.gz", payload)
        tapp.member(t, "signature", sig)
    return out


def desktop_entry(app_id):
    return [{"name": "share", "type": tarfile.DIRTYPE},
            {"name": "share/applications", "type": tarfile.DIRTYPE},
            {"name": "share/applications/%s.desktop" % app_id,
             "data": b"[Desktop Entry]\nType=Application\nName=Bad\nExec=x\n"}]


def main():
    shutil.rmtree(ROOT, ignore_errors=True)
    os.makedirs(ROOT + "/usr/share/applications")
    os.makedirs(ROOT + "/usr/share/tantraos/preinstall")
    os.makedirs(ROOT + "/data/appdata")
    with open(ROOT + "/usr/share/applications/org.tantraos.apps.Settings.desktop", "w") as f:
        f.write("[Desktop Entry]\n")
    tmp = tempfile.mkdtemp(prefix="tapp-test-")
    key, other = os.path.join(tmp, "dev.pem"), os.path.join(tmp, "other.pem")
    for k in (key, other):
        subprocess.run(["openssl", "genpkey", "-algorithm", "ed25519", "-out", k], check=True)
    hid = "org.example.Hello"

    p1 = pack(tmp, key, hid, "1.0")
    rc, out = run("info", p1)
    check("info shows the manifest and a good signature", rc == 0 and "signature: good" in out and hid in out, out)
    rc, out = run("install", p1)
    st = os.lstat(APPS + "/%s/bin/hello" % hid)
    desk = open(APPS + "/share/applications/%s.desktop" % hid).read()
    check("install: files under /data/apps/<id>", rc == 0 and out == "installed %s 1.0" % hid, out)
    check("install: no set-uid bit, mode 0755", st.st_mode & 0o7777 == 0o755, oct(st.st_mode))
    check("install: links inside the app are kept", os.readlink(APPS + "/%s/hello-link" % hid) == "bin/hello")
    check("install: .desktop exported without system-only keys",
          "Exec=hello" in desk and "X-TantraOS-Access" not in desk and "TryExec" not in desk
          and "X-TantraOS-Permissions=network" in desk, desk)
    rc, out = run("list")
    check("list: id, version, origin", rc == 0 and hid in out and "1.0" in out and "user" in out, out)

    rc, out = run("install", pack(tmp, key, hid, "1.1"))
    check("update to a newer version", rc == 0 and out == "updated %s 1.1" % hid and
          "1.1" in open(APPS + "/%s/bin/hello" % hid).read(), out)
    rc, out = run("install", p1)
    check("an older version is refused", rc != 0 and "older" in out, out)
    rc, out = run("install", pack(tmp, other, hid, "2.0"))
    check("an update with another key is refused", rc != 0 and "another developer" in out, out)
    rc, out = run("install", pack(tmp, key, "org.tantraos.apps.Settings", "1"))
    check("a system app's id is refused", rc != 0 and "system app" in out, out)
    rc, out = run("install", pack(tmp, key, "org.example.Arm", "1", arch="arm"))
    check("another CPU's package is refused", rc != 0 and "is for arm" in out, out)
    rc, out = run("install", pack(tmp, key, "org.example.Future", "1", platform=2))
    check("a newer platform level is refused", rc != 0 and "needs platform 2" in out, out)

    # tampering: change one byte of the payload
    tampered = os.path.join(tmp, "tampered.tapp")
    data = bytearray(open(pack(tmp, key, "org.example.T", "1"), "rb").read())
    data[512 + 512 + 600] ^= 1  # inside payload.tar.gz (after the manifest member)
    open(tampered, "wb").write(data)
    rc, out = run("install", tampered)
    check("a changed payload fails the signature", rc != 0 and "signature" in out and
          not os.path.exists(APPS + "/org.example.T"), out)

    for name, entries, want in (
            ("escape-dotdot", [{"name": "../../evil", "data": b"x"}], "bad path"),
            ("escape-abs", [{"name": "/etc/evil", "data": b"x"}], "bad path"),
            ("escape-link", [{"name": "out", "type": tarfile.SYMTYPE, "link": "/etc"}], "cannot unpack"),
            ("escape-uplink", [{"name": "out", "type": tarfile.SYMTYPE, "link": "../.."}], "cannot unpack"),
            ("through-link", [{"name": "d", "type": tarfile.SYMTYPE, "link": "share"},
                              {"name": "d/x", "data": b"x"}], "no folder"),
            ("device", [{"name": "dev", "type": tarfile.CHRTYPE}], "only files"),
            ("hardlink", [{"name": "h", "type": tarfile.LNKTYPE, "link": "share"}], "only files")):
        app_id = "org.example." + name.replace("-", "")
        rc, out = run("install", hostile(tmp, key, app_id, desktop_entry(app_id) + entries, name))
        check("hostile payload refused: %s" % name, rc != 0 and want in out and
              not os.path.exists(APPS + "/" + app_id) and
              not os.path.exists(APPS + "/share/applications/%s.desktop" % app_id) and
              not os.path.exists(ROOT + "/evil") and not os.path.exists(APPS + "/evil"), out)
    rc, out = run("install", hostile(tmp, key, "org.example.NoDesktop", [{"name": "x", "data": b"x"}], "nodesk"))
    check("a package without its .desktop file is refused", rc != 0 and "no share/applications" in out, out)

    os.makedirs(ROOT + "/data/appdata/" + hid)
    open(ROOT + "/data/appdata/%s/state" % hid, "w").write("x")
    rc, out = run("remove", hid)
    check("remove: files, .desktop, record and data go", rc == 0 and not os.path.exists(APPS + "/" + hid) and
          not os.path.exists(APPS + "/share/applications/%s.desktop" % hid) and
          not os.path.exists(APPS + "/db/" + hid) and not os.path.exists(ROOT + "/data/appdata/" + hid), out)
    run("install", p1)
    os.makedirs(ROOT + "/data/appdata/" + hid)
    rc, out = run("remove", "--keep-data", hid)
    check("remove --keep-data keeps the app's data", rc == 0 and os.path.isdir(ROOT + "/data/appdata/" + hid), out)
    rc, out = run("remove", "org.tantraos.apps.Settings")
    check("a system app cannot be removed", rc != 0 and "system app" in out, out)

    pre = ROOT + "/usr/share/tantraos/preinstall/"
    pid = "org.example.Pre"
    shutil.copy(pack(tmp, key, pid, "1"), pre + "pre.tapp")
    rc, out = run("preinstall")
    rec = open(APPS + "/db/" + pid).read() if os.path.exists(APPS + "/db/" + pid) else ""
    check("preinstall installs the system's packages", rc == 0 and "Origin=preinstall" in rec, out)
    rc, out = run("preinstall")
    check("preinstall again: nothing to do", rc == 0 and out == "", out)
    shutil.copy(pack(tmp, key, pid, "2"), pre + "pre.tapp")
    rc, out = run("preinstall")
    check("preinstall updates to the system's newer copy", rc == 0 and out == "updated %s 2" % pid, out)
    rc, out = run("remove", pid)
    rc2, out2 = run("preinstall")
    check("a preinstalled app the user removed stays removed", rc == 0 and rc2 == 0 and out2 == "" and
          os.path.exists(APPS + "/db/%s.removed" % pid) and not os.path.exists(APPS + "/" + pid), out + out2)
    rc, out = run("install", pre + "pre.tapp")
    check("the user can install it again, as preinstalled", rc == 0 and
          not os.path.exists(APPS + "/db/%s.removed" % pid) and "Origin=preinstall" in open(APPS + "/db/" + pid).read(),
          out)
    rc, out = run("install", p1)
    check("a package from elsewhere is the user's", rc == 0 and "Origin=user" in open(APPS + "/db/" + hid).read(), out)

    shutil.rmtree(tmp)
    print("%d passed, %d failed" % (passed, failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
