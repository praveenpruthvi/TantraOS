# Memory budget (2 GB device)

Measured in QEMU (`make test`, 2 GB RAM, 4 cores, December 2026, end of M2). A real device adds its own carve-outs (GPU, camera, modem firmware): on the SM-T515 the stock firmware reserves about 200 MB of fixed regions, mostly for the modem (136 MB) and the framebuffer (20 MB) (see `device/samsung-gta3xl/README.md`).

## Idle, after boot, home screen running

| Consumer | Target | Measured |
|---|---|---|
| Kernel: image, memory map and early reservations (2048 MB RAM, 1994 MB MemTotal) | | 54 MB |
| Kernel: slab, vmalloc, stacks, page tables | 150–250 MB in total for the kernel | 42 MB |
| systemd, services and D-Bus (`system.slice` without the shell; mostly page cache, udevd 22 MB of it) | 60–100 MB | 61 MB |
| Compositor + home screen (`tantraos-shell.service`) | 150–250 MB | 38 MB |
| **Idle used (MemTotal − MemAvailable, checked by `tantraos-mem-budget`)** | **≤ 600 MB** | **188 MB** |
| Left for apps | ≥ 1.2 GB | about 1.8 GB, plus zram |

`tantraos-mem-budget` prints this breakdown on every boot test.

## Apps

| | Measured |
|---|---|
| GTK 4 + libadwaita app (PSS, after opening) | Settings 34 MB, Clock 30 MB, Files 28 MB |
| From tap to window | 1.7–2.0 s (QEMU TCG emulation; much faster on hardware) |

## zram (M2.5)

`tantraos-zram.service`: 50% of RAM (1 GB), zstd, swappiness 150, page-cluster 0.

Real app memory, pushed out with `memory.reclaim` (Settings, Clock, Files, Terminal in the background):

| | Measured |
|---|---|
| App memory swapped out | 75–84 MB |
| Stored in zram | 4–5 MB (18–20:1) |
| Of which same-filled (mostly zero) pages, stored without data | about 51 MB |
| The rest | compresses 5.7:1 |
| Paged-out Settings answering again (D-Bus ping) | 0.07–0.10 s |

Idle GTK apps compress very well, so 1 GB of zram holds several GB of background apps. Incompressible data (media, the stress test's random fill) does not shrink at all: zram then only delays the moment an app has to be ended.

**Decision: no zram writeback for now.** Writeback moves idle compressed pages to a file on `/data`, freeing their RAM. With 18:1 on app memory there is little RAM to win, and every write wears the flash of a phone that is meant to last. The kernel option stays on (`CONFIG_ZRAM_WRITEBACK`) so it can be tried on hardware, where Android apps (Waydroid, M9) may compress worse. CPU cost cannot be measured in QEMU's emulated CPU; measure it on the first real device.

## Under pressure (M2.1–M2.4, M2.6)

- Each app the home screen starts runs in its own scope, `apps.slice/app-<app id>-<pid>.scope` (M2.1).
- `tantraos-home` keeps each app's state and publishes it as `org.tantraos.Apps1` on the system bus (M2.2):

  | State | Which apps | `oom_score_adj` | `memory.low` |
  |---|---|---|---|
  | foreground | in front, or just started (until its window opens, at most 10 s) | 100 | 128 MB |
  | background | the 2 most recently used others with a window | 600 | 0 |
  | cached | the rest | 900 | 0 |

- `tantraos-lmkd` (M2.3) watches memory pressure (PSI: some 70 ms or full 100 ms per second). On pressure with under 20% available, or below 6% while pressure is recent, it ends one app with `cgroup.kill`: the least recently used cached app, else the least recently used background app, never the foreground app. It waits for that app's memory to be freed before deciding on another. Each kill is logged: `journalctl -u tantraos-lmkd`.
- Protection (M2.4): `system.slice` keeps 160 MB (`MemoryLow`); the shell has `MemoryMin=48M`, `MemoryLow=96M` and `OOMScoreAdjust=-900`; services −500; `tantraos-lmkd` −1000, with its memory locked.
- Stress test (M2.6, `make test`): six memory test apps of 400 MB each (random, incompressible) opened one after another on 2 GB. Measured in three runs: `tantraos-lmkd` ended the 2 or 3 oldest, in age order; the foreground app stayed responsive (D-Bus ping 49–54 ms); the kernel OOM killer never fired; the shell kept running.
