#!/usr/bin/env python3
"""D2 spike measurements (PLAN.md M1.9).

Boots the spike image (out/images/tantraos-disk.img, built by `make spike`)
headless in QEMU with 2 GB RAM, the same way `make test` does, and measures
the same Settings page written with GTK 4, Qt 6 Quick and LVGL
(userspace/d2-spike/):

- start time: from the process start (/proc/<pid>/stat) to the compositor
  mapping its window (the first frame), both on the time since boot; the
  map time is in tantraos-shell's "window ... pid=... boot_ms=..." log line.
  Cold (page cache dropped first) and warm (started again right away)
- memory 5 s after start: RSS, PSS and private memory of the app, and how much
  MemAvailable dropped (includes compositor buffers and kernel memory)
- CPU: CPU time used by the app to start and settle, and while idle for 10 s
- storage: files the running app maps that the product image does not have,
  and the size of every package the toolkit adds to the product image
- build time each toolkit adds (Buildroot's build-time.log)

Scrolling is not measured: QEMU here has no touchscreen, GTK does not scroll
on a mouse drag while Qt and LVGL do, and software rendering under emulation
says little about a phone with a GPU. Measure it on the first device (M7).

Results go to out/d2-spike/ (results.json, results.md, a screenshot per app);
--report rewrites results.md from results.json.
Run inside the build container; `make spike` does both build and run, with
the spike tree mounted as /work/out and the product tree as /work/product-out.
"""
import importlib.util
import json
import os
import re
import statistics
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
_spec = importlib.util.spec_from_file_location("ti", os.path.join(ROOT, "tools", "test-image.py"))
ti = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(ti)

OUT = os.path.join(ROOT, "out", "d2-spike")
TARGET = os.path.join(ROOT, "out", "target")
PRODUCT = os.path.join(ROOT, "product-out")
BR = os.path.join(ROOT, "dl", "buildroot-2026.08.2")
RUNS = 3
SETTLE_S = 5
IDLE_S = 10

APPS = [  # name, launcher, app id, process name, Buildroot package
    ("GTK 4", "spike-gtk", "org.tantraos.SpikeGtk", "settings-gtk4", "d2-spike-gtk4"),
    ("Qt 6 Quick", "spike-qt", "org.tantraos.SpikeQt", "settings-qt6", "d2-spike-qt6"),
    ("LVGL 9", "spike-lvgl", "org.tantraos.SpikeLvgl", "settings-lvgl", "d2-spike-lvgl"),
]
WESTON_LOG = "/run/tantraos/weston.log"


def kv(vm, cmd):
    rc, out = vm.run(cmd)
    if rc != 0:
        raise RuntimeError("%s: %s" % (cmd, out))
    return out.strip()


def mem_available(vm):
    return int(kv(vm, "awk '/^MemAvailable/ {print $2}' /proc/meminfo"))


def cpu_ms(vm, pid):
    """utime + stime of a process, in ms (USER_HZ = 100)."""
    f = kv(vm, "cat /proc/%d/stat" % pid).rsplit(")", 1)[1].split()
    return (int(f[11]) + int(f[12])) * 10


def smaps(vm, pid):
    out = kv(vm, "cat /proc/%d/smaps_rollup" % pid)
    v = {k: int(n) for k, n in re.findall(r"^(\w+):\s+(\d+) kB", out, re.M)}
    return {"rss_kb": v["Rss"], "pss_kb": v["Pss"],
            "private_kb": v.get("Private_Clean", 0) + v.get("Private_Dirty", 0)}


def map_info(line):
    """(pid, seconds since boot) from tantraos-shell's window log line."""
    m = re.search(r"pid=(\d+) boot_ms=(\d+)", line)
    if not m:
        raise RuntimeError("no pid/boot_ms in window log line %r (shell too old?)" % line)
    return int(m.group(1)), int(m.group(2)) / 1000


def start_time(vm, pid):
    """When a process started, in seconds since boot (USER_HZ = 100)."""
    return int(kv(vm, "cat /proc/%d/stat" % pid).rsplit(")", 1)[1].split()[19]) / 100


def measure_once(vm, app, cold, extra):
    name, launcher, app_id, proc, _ = app
    if cold:
        vm.run("sync; echo 3 > /proc/sys/vm/drop_caches")
        time.sleep(1)
    n0 = int(kv(vm, "grep -c 'app_id=%s ' %s || true" % (app_id, WESTON_LOG)))
    avail0 = mem_available(vm)
    vm.run("(%s > /tmp/%s.log 2>&1 &)" % (launcher, proc))
    if not ti.wait_for(lambda: int(kv(vm, "grep -c 'app_id=%s ' %s || true" % (app_id, WESTON_LOG))) > n0,
                       120, 0.25):
        raise RuntimeError("%s did not map a window; its log:\n%s" % (name, vm.run("cat /tmp/%s.log" % proc)[1]))
    line = kv(vm, "grep 'app_id=%s ' %s | tail -n 1" % (app_id, WESTON_LOG))
    pid, mapped = map_info(line)
    start_s = mapped - start_time(vm, pid)
    time.sleep(SETTLE_S)
    r = {"start_s": round(start_s, 3), "start_cpu_ms": cpu_ms(vm, pid)}
    r.update(smaps(vm, pid))
    r["mem_available_drop_kb"] = avail0 - mem_available(vm)
    r["threads"] = int(kv(vm, "awk '/^Threads/ {print $2}' /proc/%d/status" % pid))
    c1 = cpu_ms(vm, pid)
    time.sleep(IDLE_S)
    r["idle_cpu_ms_per_10s"] = (cpu_ms(vm, pid) - c1) * 10 // IDLE_S
    if extra:  # once per app: what it looks like and which files it maps
        vm.screenshot(os.path.join(OUT, "%s.png" % proc))
        r["mapped_files"] = kv(vm, "awk '$6 ~ /^\\// {print $6}' /proc/%d/maps | sort -u" % pid).split()
    vm.run("kill %d" % pid)
    if not ti.wait_for(lambda: vm.run("kill -0 %d 2>/dev/null" % pid)[0] != 0, 20):
        vm.run("kill -9 %d" % pid)
    time.sleep(2)
    return r


def file_size(root, path):
    p = os.path.join(root, path.lstrip("/"))
    try:
        st = os.lstat(p)
    except OSError:
        return None
    return st.st_size if not os.path.islink(p) else 0


def package_files(build_dir):
    """{package: [paths]} from Buildroot's packages-file-list.txt."""
    files = {}
    with open(os.path.join(build_dir, "build", "packages-file-list.txt")) as f:
        for line in f:
            pkg, _, path = line.rstrip("\n").partition(",")
            files.setdefault(pkg, []).append(path.lstrip("."))
    return files


def build_seconds():
    """{package: seconds} from Buildroot's build-time.log: every step, counting
    only the last run of a step when a package was rebuilt."""
    last, start = {}, {}
    with open(os.path.join(ROOT, "out", "build", "build-time.log")) as f:
        for line in f:
            ts, kind, step, pkg = [x.strip() for x in line.split(":", 3)]
            if kind == "start":
                start[(pkg, step)] = float(ts)
            elif (pkg, step) in start:
                last[(pkg, step)] = float(ts) - start.pop((pkg, step))
    t = {}
    for (pkg, _), d in last.items():
        t[pkg] = t.get(pkg, 0) + d
    return t


def storage(results):
    """Storage and build time each toolkit adds to the product image."""
    spike_files = package_files(os.path.join(ROOT, "out"))
    secs = build_seconds()
    # packages in the product image: its build directories ("name-version")
    product_pkgs = {d.rsplit("-", 1)[0] for d in os.listdir(os.path.join(PRODUCT, "build"))} \
        if os.path.isdir(PRODUCT) else set()
    for app in APPS:
        name, _, _, proc, pkg = app
        out = subprocess.run(["make", "-s", "-C", BR, "O=/work/out", "BR2_EXTERNAL=/work/buildroot",
                              "BR2_DL_DIR=/work/dl/pkg", "%s-show-recursive-depends" % pkg],
                             capture_output=True, text=True, check=True).stdout.split()
        deps = set(out) | {pkg}
        # packages that put files in the image (not headers-only or host tools)
        added = sorted(p for p in deps if not p.startswith("host-") and p not in product_pkgs
                       and spike_files.get(p))
        build_min = sum(secs.get(p, 0) for p in deps if p not in product_pkgs) / 60
        seen, total = set(), 0
        for p in added:
            for path in spike_files.get(p, []):
                if path not in seen:
                    seen.add(path)
                    total += file_size(TARGET, path) or 0
        mapped = results[name]["runs"][0].get("mapped_files", [])
        new_mapped = [m for m in mapped if not os.path.exists(os.path.join(PRODUCT, "target", m.lstrip("/")))]
        results[name]["storage"] = {
            "added_packages": added,
            "added_install_mb": round(total / 1e6, 1),
            "added_build_minutes": round(build_min, 1),
            "mapped_files": len(mapped),
            "mapped_not_in_product": len(new_mapped),
            "mapped_not_in_product_mb": round(sum(file_size(TARGET, m) or 0 for m in new_mapped) / 1e6, 1),
        }


def median(runs, key):
    return statistics.median(r[key] for r in runs)


def write_md(results, path):
    cols = [("Cold start (s)", "cold", "start_s", "%.2f"), ("Warm start (s)", "warm", "start_s", "%.2f"),
            ("CPU to start (ms)", "warm", "start_cpu_ms", "%d"),
            ("RSS (MB)", "warm", "rss_kb", "%.1f"), ("PSS (MB)", "warm", "pss_kb", "%.1f"),
            ("Private (MB)", "warm", "private_kb", "%.1f"),
            ("MemAvailable drop (MB)", "warm", "mem_available_drop_kb", "%.1f"),
            ("Threads", "warm", "threads", "%d"),
            ("Idle CPU (ms / 10 s)", "warm", "idle_cpu_ms_per_10s", "%d")]
    names = [a[0] for a in APPS]
    lines = ["| Median of %d runs | %s |" % (RUNS, " | ".join(names)), "|---|" + "---|" * len(names)]
    for label, kind, key, fmt in cols:
        vals = []
        for n in names:
            v = median([r for r in results[n]["runs"] if r["kind"] == kind], key)
            vals.append(fmt % (v / 1024 if key.endswith("_kb") else v))
        lines.append("| %s | %s |" % (label, " | ".join(vals)))
    for label, key in (("Install size added to the image (MB)", "added_install_mb"),
                       ("Mapped files not in the product image (MB)", "mapped_not_in_product_mb"),
                       ("Packages added to the image", None),
                       ("Build time added (min)", "added_build_minutes")):
        vals = [str(len(results[n]["storage"]["added_packages"])) if key is None
                else "%.1f" % results[n]["storage"][key] for n in names]
        lines.append("| %s | %s |" % (label, " | ".join(vals)))
    with open(path, "w") as f:
        f.write("\n".join(lines) + "\n")


def main():
    if "--report" in sys.argv[1:]:  # storage and table again, from the last run
        with open(os.path.join(OUT, "results.json")) as f:
            results = json.load(f)
        storage(results)
        with open(os.path.join(OUT, "results.json"), "w") as f:
            json.dump(results, f, indent=1)
        write_md(results, os.path.join(OUT, "results.md"))
        print(open(os.path.join(OUT, "results.md")).read())
        return
    if not os.path.exists(os.path.join(ROOT, "out", "images", "tantraos-disk.img")):
        sys.exit("no spike image: run `make spike`")
    os.makedirs(OUT, exist_ok=True)
    vm = ti.VM(64, os.path.join(ROOT, "out", "d2-run"), os.path.join(OUT, "serial.log"))
    results = {a[0]: {"runs": []} for a in APPS}
    try:
        vm.start()
        vm.login()
        # unlock (no PIN on a fresh image) and let the boot settle
        ti.wait_for(lambda: ti.lock_state(vm) == "locked", 120, 2)
        time.sleep(5)
        vm.swipe(ti.SCREEN_W / 2, 900, 400)
        if not ti.wait_for(lambda: ti.lock_state(vm) == "unlocked", 30):
            raise RuntimeError("could not unlock")
        sock = kv(vm, "ls /run/tantraos | grep -E '^wayland-[0-9]+$' | head -n 1")
        # the environment apps get when tantraos-home starts them
        vm.run("export XDG_RUNTIME_DIR=/run/tantraos WAYLAND_DISPLAY=%s "
               "DBUS_SESSION_BUS_ADDRESS=unix:path=/run/tantraos-bus/bus HOME=/root" % sock)
        time.sleep(20)  # boot services finish
        for kind in ("cold", "warm"):
            for i in range(RUNS):
                for app in APPS:  # interleaved, so slow drift hits every toolkit alike
                    r = measure_once(vm, app, kind == "cold", kind == "cold" and i == 0)
                    r["kind"] = kind
                    results[app[0]]["runs"].append(r)
                    print("%-11s %s %d: start %.2f s, RSS %.1f MB, PSS %.1f MB, idle %d ms/10 s"
                          % (app[0], kind, i + 1, r["start_s"], r["rss_kb"] / 1024, r["pss_kb"] / 1024,
                             r["idle_cpu_ms_per_10s"]), flush=True)
        results["_system"] = {"mem_total_kb": int(kv(vm, "awk '/^MemTotal/ {print $2}' /proc/meminfo")),
                              "kernel": kv(vm, "uname -r"), "cpus": int(kv(vm, "nproc"))}
    finally:
        vm.stop()
    storage(results)
    with open(os.path.join(OUT, "results.json"), "w") as f:
        json.dump(results, f, indent=1)
    write_md(results, os.path.join(OUT, "results.md"))
    print(open(os.path.join(OUT, "results.md")).read())


if __name__ == "__main__":
    main()
