#!/usr/bin/env python3
"""tapp.py: makes, reads and checks TantraOS app packages (.tapp).

A .tapp file is a plain (uncompressed) tar archive with exactly three files,
in this order:

  manifest         text, one Key=Value per line (see below)
  payload.tar.gz   the app's files, laid out as they appear under /app
                   (bin/, share/applications/<Id>.desktop, share/..., lib/)
  signature        64 bytes: an Ed25519 signature by the key in the manifest

The signature covers this text (UTF-8, three lines):

  TantraOS app package 1
  <sha256 of manifest, hex>
  <sha256 of payload.tar.gz, hex>

Manifest keys (all required):
  Format=1
  Id=org.example.App      reverse-DNS app id; the .desktop file has the same name
  Name=App
  Version=1.2.3           dot-separated numbers; an update needs a higher one
  Arch=aarch64 | arm      the CPU the binaries are for (x86_64 for tests)
  Platform=1              the TantraOS platform level the app needs (its libraries)
  Key=<64 hex digits>     the developer's Ed25519 public key

The installer on the phone (tantraos-app) accepts a package signed by any key
(as Linux and Android do), but an update must be signed by the same key as
the installed app. See apps/README.md.

  tapp.py pack --id ID --name NAME --version V --arch A --key KEY.pem DIR OUT.tapp
  tapp.py info PKG.tapp           print the manifest and check the signature
  tapp.py genkey KEY.pem          make a new Ed25519 developer key
Signing uses the openssl command (3.0 or later).
"""
import argparse
import hashlib
import io
import os
import re
import subprocess
import sys
import tarfile
import tempfile

PLATFORM = 1
MAGIC = "TantraOS app package 1"
ID_RE = re.compile(r"^[A-Za-z][A-Za-z0-9_]*(\.[A-Za-z0-9_][A-Za-z0-9_-]*)+$")
VERSION_RE = re.compile(r"^[0-9]+(\.[0-9]+){0,3}$")
ARCHES = ("aarch64", "arm", "x86_64")  # x86_64: the installer's tests on a PC


def signed_text(manifest, payload):
    return ("%s\n%s\n%s\n" % (MAGIC, hashlib.sha256(manifest).hexdigest(),
                              hashlib.sha256(payload).hexdigest())).encode()


def openssl(*args, data=None):
    return subprocess.run(["openssl"] + list(args), input=data, stdout=subprocess.PIPE,
                          check=True).stdout


def public_key_hex(key):
    der = openssl("pkey", "-in", key, "-pubout", "-outform", "DER")
    return der[-32:].hex()  # an Ed25519 SubjectPublicKeyInfo ends with the raw key


def sign(key, text):
    with tempfile.NamedTemporaryFile() as msg:
        msg.write(text)
        msg.flush()
        sig = openssl("pkeyutl", "-sign", "-inkey", key, "-rawin", "-in", msg.name)
    if len(sig) != 64:
        sys.exit("tapp.py: %s is not an Ed25519 key" % key)
    return sig


def verify(key_hex, text, sig):
    # SubjectPublicKeyInfo for Ed25519: a fixed 12-byte prefix, then the key
    der = bytes.fromhex("302a300506032b6570032100") + bytes.fromhex(key_hex)
    with tempfile.TemporaryDirectory() as d:
        paths = {}
        for name, blob in (("key.der", der), ("msg", text), ("sig", sig)):
            paths[name] = os.path.join(d, name)
            with open(paths[name], "wb") as f:
                f.write(blob)
        r = subprocess.run(["openssl", "pkeyutl", "-verify", "-pubin", "-keyform", "DER", "-inkey",
                            paths["key.der"], "-rawin", "-in", paths["msg"], "-sigfile", paths["sig"]],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return r.returncode == 0


def reset(info):
    # reproducible and owner-free: the installer owns everything it installs
    info.uid = info.gid = 0
    info.uname = info.gname = ""
    info.mtime = 0
    if info.isfile() or info.isdir():
        info.mode = 0o755 if info.isdir() or info.mode & 0o111 else 0o644
    return info


def payload_of(root, app_id):
    desktop = os.path.join(root, "share", "applications", app_id + ".desktop")
    if not os.path.isfile(desktop):
        sys.exit("tapp.py: %s has no share/applications/%s.desktop" % (root, app_id))
    for d, dirs, files in os.walk(root):
        for n in dirs + files:
            p = os.path.join(d, n)
            if os.path.islink(p):
                t = os.readlink(p)
                if t.startswith("/") or ".." in t.split("/"):
                    sys.exit("tapp.py: %s: links may only point inside the app" % p)
            elif not (os.path.isfile(p) or os.path.isdir(p)):
                sys.exit("tapp.py: %s: only files, folders and links" % p)
    buf = io.BytesIO()
    # gzip by hand, with mtime 0, so the same files give the same package
    import gzip
    with gzip.GzipFile(fileobj=buf, mode="wb", mtime=0, compresslevel=9) as gz:
        with tarfile.open(fileobj=gz, mode="w", format=tarfile.USTAR_FORMAT) as t:
            for name in sorted(os.listdir(root)):
                t.add(os.path.join(root, name), arcname=name, filter=reset, recursive=False)
                for d, dirs, files in sorted(os.walk(os.path.join(root, name))):
                    dirs.sort()
                    for n in sorted(dirs + files):
                        p = os.path.join(d, n)
                        t.add(p, arcname=os.path.relpath(p, root), filter=reset, recursive=False)
    return buf.getvalue()


def member(t, name, data):
    info = tarfile.TarInfo(name)
    info.size = len(data)
    info.mode = 0o644
    t.addfile(info, io.BytesIO(data))


def pack(a):
    if not ID_RE.match(a.id) or len(a.id) > 100:
        sys.exit("tapp.py: bad app id %r (reverse-DNS, like org.example.App)" % a.id)
    if not VERSION_RE.match(a.version):
        sys.exit("tapp.py: bad version %r (numbers and dots)" % a.version)
    if a.arch not in ARCHES:
        sys.exit("tapp.py: arch must be one of %s" % ", ".join(ARCHES))
    if "\n" in a.name or not a.name:
        sys.exit("tapp.py: bad name")
    manifest = ("Format=1\nId=%s\nName=%s\nVersion=%s\nArch=%s\nPlatform=%d\nKey=%s\n" % (
        a.id, a.name, a.version, a.arch, a.platform, public_key_hex(a.key))).encode()
    payload = payload_of(a.dir, a.id)
    sig = sign(a.key, signed_text(manifest, payload))
    tmp = a.out + ".tmp"
    with tarfile.open(tmp, "w", format=tarfile.USTAR_FORMAT) as t:
        member(t, "manifest", manifest)
        member(t, "payload.tar.gz", payload)
        member(t, "signature", sig)
    os.replace(tmp, a.out)
    print("%s: %s %s for %s, %d KB" % (a.out, a.id, a.version, a.arch, (os.path.getsize(a.out) + 1023) // 1024))


def read(path):
    with tarfile.open(path, "r:") as t:
        names = t.getnames()
        if names != ["manifest", "payload.tar.gz", "signature"]:
            sys.exit("tapp.py: %s: not a TantraOS app package (has %s)" % (path, names))
        return [t.extractfile(n).read() for n in names]


def info(a):
    manifest, payload, sig = read(a.pkg)
    fields = dict(l.split("=", 1) for l in manifest.decode().splitlines() if "=" in l)
    sys.stdout.write(manifest.decode())
    ok = verify(fields.get("Key", ""), signed_text(manifest, payload), sig)
    print("signature: %s" % ("good" if ok else "BAD"))
    with tarfile.open(fileobj=io.BytesIO(payload), mode="r:gz") as t:
        print("files: %d, %d KB unpacked" % (len(t.getnames()), sum(m.size for m in t.getmembers()) // 1024))
    return 0 if ok else 1


def genkey(a):
    if os.path.exists(a.key):
        sys.exit("tapp.py: %s exists" % a.key)
    old = os.umask(0o077)
    openssl("genpkey", "-algorithm", "ed25519", "-out", a.key)
    os.umask(old)
    print("%s: public key %s" % (a.key, public_key_hex(a.key)))


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = p.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("pack")
    s.add_argument("--id", required=True)
    s.add_argument("--name", required=True)
    s.add_argument("--version", required=True)
    s.add_argument("--arch", required=True)
    s.add_argument("--platform", type=int, default=PLATFORM)
    s.add_argument("--key", required=True)
    s.add_argument("dir")
    s.add_argument("out")
    s = sub.add_parser("info")
    s.add_argument("pkg")
    s = sub.add_parser("genkey")
    s.add_argument("key")
    a = p.parse_args()
    return {"pack": pack, "info": info, "genkey": genkey}[a.cmd](a) or 0


if __name__ == "__main__":
    sys.exit(main())
