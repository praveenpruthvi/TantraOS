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

`tantraos-zram.service`: 50% of RAM on 2 GB (1 GB; see the memory profile), zstd, swappiness 150, page-cluster 0.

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

## Memory profile: settings by RAM size

The phone targets 2 GB, but the same image runs on devices with more memory and should use it. `tantraos-memory-generator`, a systemd generator, reads the RAM size at every boot and writes the settings below as drop-ins (`/run/systemd/generator/*.d/70-tantraos-memory-profile.conf`): `MemoryLow` for `system.slice`, `MemoryMin`/`MemoryLow` for the shell, the home screen's and `tantraos-lmkd`'s values as environment variables, and the zram size. `tantraos-memory-generator --print [MB]` shows the profile for this device, or for any RAM size.

| Class (MemTotal up to) | Background apps kept | Foreground `memory.low` | `system.slice` keeps | Shell min / low | lmkd kills below (pressure / polled) | zram |
|---|---|---|---|---|---|---|
| 1 GB (1100 MB) | 1 | 64 MB | 112 MB | 32 / 64 MB | 25% / 8% | 50%, max 1 GB |
| **2 GB (2200 MB)** | **2** | **128 MB** | **160 MB** | **48 / 96 MB** | **20% / 6%** | **50%, max 2 GB** |
| 3 GB (3300 MB) | 3 | 192 MB | 192 MB | 64 / 128 MB | 15% / 5% | 50%, max 2 GB |
| 4 GB (4400 MB) | 4 | 256 MB | 224 MB | 64 / 160 MB | 12% / 4% | 40%, max 2 GB |
| 6 GB (6600 MB) | 6 | 384 MB | 256 MB | 96 / 192 MB | 10% / 3% | 33%, max 3 GB |
| 8 GB and more | 8 | 512 MB | 320 MB | 128 / 256 MB | 8% / 3% | 25%, max 4 GB |

With more RAM, more apps stay ready in the background, the app in front and the system get larger guarantees, and lmkd waits until a smaller share of memory is left (a percentage of a larger RAM is still more memory). zram is a smaller share as RAM grows: there is less need to trade CPU for memory.

A device port can change any value in `/etc/tantraos/memory.conf` (for example `BACKGROUND_SLOTS=3`), for instance when its firmware reserves a large share of RAM. `make test` checks that the profile matches the RAM and is applied (also run with `--ram 4096`: class 4GB, 4 background apps, 1.5 GB zram, idle 222 MB used).

## Under pressure (M2.1–M2.4, M2.6)

- Each app the home screen starts runs in its own scope, `apps.slice/app-<app id>-<pid>.scope` (M2.1).
- `tantraos-home` keeps each app's state and publishes it as `org.tantraos.Apps1` on the system bus (M2.2):

  | State | Which apps | `oom_score_adj` | `memory.low` |
  |---|---|---|---|
  | foreground | in front, or just started (until its window opens, at most 10 s) | 100 | 128 MB (2 GB profile) |
  | background | the 2 most recently used others with a window (2 GB profile) | 600 | 0 |
  | cached | the rest | 900 | 0 |

- `tantraos-lmkd` (M2.3) watches memory pressure (PSI: some 70 ms or full 100 ms per second). On pressure with under 20% available, or below 6% while pressure is recent, it ends one app with `cgroup.kill`: the least recently used cached app, else the least recently used background app, never the foreground app. It waits for that app's memory to be freed before deciding on another. Each kill is logged: `journalctl -u tantraos-lmkd`.
- Protection (M2.4), 2 GB profile: `system.slice` keeps 160 MB (`MemoryLow`); the shell has `MemoryMin=48M`, `MemoryLow=96M` and `OOMScoreAdjust=-900`; services −500; `tantraos-lmkd` −1000, with its memory locked.
- Stress test (M2.6, `make test`): six memory test apps of 400 MB each (random, incompressible) opened one after another on 2 GB. Measured in three runs: `tantraos-lmkd` ended the 2 or 3 oldest, in age order; the foreground app stayed responsive (D-Bus ping 49–54 ms); the kernel OOM killer never fired; the shell kept running.
