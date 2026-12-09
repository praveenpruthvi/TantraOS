# Memory and storage management plan

Status: **planned, not started.** This is milestone M8 in [PLAN.md](PLAN.md). It builds on M2 (`tantraos-lmkd`, per-app cgroups) and M3 (sandbox, encrypted data), and must also cover Android apps running in Waydroid (M9).

Targets stay the same as the rest of the plan: 2 GB RAM, 64 or 128 GB of flash, idle system at most 600 MB, at least 1.2 GB left for apps.

## What we have today

| Area | Today |
|---|---|
| Swap | zram, zstd, 50% of RAM (~970 MB), no writeback |
| Pressure signals | PSI in the kernel, nothing reads it yet |
| Page reclaim | MGLRU enabled, default settings |
| Per-app control | None: apps are children of the shell's cgroup |
| Storage layout | erofs A/B root slots, one F2FS `data` partition that fills the disk; `/data/system/{log,lib}` |
| Storage limits | journald capped at 32 MB; nothing else |

## Part 1: Memory

### 1.1 App lifecycle states

The shell (M1.4 already tracks every window) becomes the single source of truth for app state:

| State | Meaning | cgroup settings |
|---|---|---|
| Foreground | Visible and focused | `memory.low` = app's measured working set (capped), not frozen |
| Visible | On screen but not focused (later: split screen, picture-in-picture) | `memory.low` smaller |
| Background | Not visible, used in the last N minutes, or holding a "keep running" permission (music, navigation, calls) | No protection; `memory.high` set to its current usage plus a margin |
| Cached | Not visible and idle | Frozen with `cgroup.freeze=1`, then `memory.reclaim` asks the kernel to push its pages to zram |
| Killed | Removed by lmkd or the user | The app restarts on next launch; it should save state (see 1.5) |

Every app runs in its own cgroup, `apps.slice/app-<id>-<instance>.scope` (M2.1). The shell writes state changes to a small daemon (`tantraos-appd` or part of `tantraos-lmkd`), which owns the cgroup files; the shell itself stays unprivileged.

### 1.2 Freezing cached apps

- Use the cgroup v2 freezer (`cgroup.freeze`). Frozen apps use no CPU and their memory can be reclaimed without them touching it again.
- Freeze after about 10 s in the background, except apps with a keep-running permission.
- Thaw before the app is shown again, and briefly when the app must handle something (a notification action, an alarm).
- Waydroid: when no Android window is visible, freeze the whole Waydroid container cgroup the same way.

### 1.3 `tantraos-lmkd`, version 2

M2.3 gives a first lmkd. Version 2 refines it:

- PSI triggers on `memory.pressure` at several levels (for example `some 50ms/1s`, `some 150ms/1s`, `full 50ms/1s`), plus a check of `MemAvailable` and free zram space.
- Kill order: cached apps by least recently used, then background apps, then visible; never the foreground app, the shell, or system services.
- Choose within a level by a score: time since last use, memory used (PSS from `memory.stat`), and whether the app can restore its state.
- Before killing at the mildest level, first try reclaim: write to `memory.reclaim` on the largest cached app.
- Count kills and the pressure that caused them; expose them over D-Bus for Settings → Memory, and write them to the journal.
- Waydroid: treat the container as one app on the host. Android's own lmkd runs inside the container and handles Android apps; the host kills or stops the container only as a last resort, after all native cached apps.

### 1.4 Kernel and zram tuning

| Setting | Plan |
|---|---|
| zram size | Keep 50% of RAM as a start; test 75% and 100% (compressed pages take about a third of their size) |
| zram algorithm | zstd as the main algorithm; try lz4 primary with zstd recompression (`recomp_algorithm`) of idle pages |
| zram writeback | Write idle, hard-to-compress pages to a backing file on `/data` (`CONFIG_ZRAM_WRITEBACK` is already on). Limit writes per day (`writeback_limit`) to protect the flash; off on devices with poor flash |
| `vm.swappiness` | Raise (100–180) so anonymous pages go to zram before file pages are dropped; measure app start times |
| `vm.page-cluster` | 0 for zram (no readahead from swap) |
| MGLRU | Set `min_ttl_ms` (around 1000) so the working set of the foreground app is not thrashed |
| `vm.watermark_scale_factor` | Raise a little so kswapd starts reclaim earlier and apps stall less |
| THP | Keep `madvise`; check that no daemon asks for it |

Each change is kept only if the M2.6 stress test and app start-time measurements improve.

### 1.5 Telling apps to free memory

- A D-Bus signal (`org.tantraos.Memory.Trim`, with a level: background, moderate, critical), like Android's `onTrimMemory`, sent before freezing and when pressure rises.
- Apps built with the D2 toolkit drop caches and save state when they get it; the app template from M1.10 includes this.
- Apps that ignore it are not trusted with background time.

### 1.6 GPU and shared buffers

- Count dmabuf and GPU memory per app (`/sys/kernel/dmabuf`, DRM fdinfo) and add it to lmkd's score; graphics memory is often the largest part of an app on a phone.
- Cap the compositor's buffer pool; free thumbnails of cached apps (once the switcher has thumbnails).

### 1.7 Measuring and enforcing

- `tantraos-mem-budget` grows a per-app report: PSS, swap (zram) use, dmabuf, state.
- CI gates in `make test`: idle memory, shell memory, and memory with N test apps open; fail if they exceed the budget in `docs/memory-budget.md`.
- Stress tests: open apps until lmkd kills; check the order of kills, that the foreground app stays responsive (frame or input latency), and that the kernel OOM killer never runs.
- Waydroid test: start the container, open one Android app, check total memory and that stopping the container returns it.

## Part 2: Storage

### 2.1 `/data` layout

```
/data
  system/       logs, /var/lib, settings, PIN hash, slot state copies     (device key)
  apps/<id>/    per-app private data, one directory per app                (user key, M3.3)
  user/         Documents, Pictures, Music, Downloads, shared between apps (user key)
  media/        thumbnails and media index                                 (user key)
  cache/        per-app caches, safe to delete at any time
  updates/      downloaded OTA bundles (M6)
  android/      Waydroid images and Android data (M9)
  swap/         zram writeback file (1.4)
```

`tantraos-state.service` creates this layout on first boot; each directory gets owner, mode and (M3) encryption policy.

### 2.2 F2FS tuning

| Setting | Plan |
|---|---|
| Compression | Enable `compress_algorithm=zstd` for chosen directories (apps, Android images); keep media uncompressed |
| Space for the system | `reserve_root` so root services keep working when user data fills the disk |
| Garbage collection | Background GC when the screen is off and the phone is charging (`gc_urgent` via sysfs), not during use |
| TRIM | Weekly `fstrim` timer, or `discard` mount option if the device's flash handles it well; measure both |
| Checkpoints | `checkpoint_merge`; test behaviour after power loss |
| Mount options | `noatime`, `lazytime`; `fsync_mode=posix` |

### 2.3 Quotas and limits

- F2FS project quotas: each app directory and its cache get a project ID, so Settings can show storage per app without walking files, and runaway apps can be limited.
- Low-storage thresholds: at 10% free, warn and clear caches; at 5%, stop installs and downloads; at 2%, only system writes are allowed (`reserve_root`).
- Cache cleaning: a daemon clears `/data/cache` oldest first when free space is low, and apps are told first (like the memory trim signal).
- journald stays capped; coredumps off in release builds or capped.

### 2.4 Flash health

- Read the device's wear indicators (eMMC `life_time`, UFS health descriptors) and F2FS write statistics; show them in Settings and log them.
- Keep a daily write budget for system writes (logs, zram writeback, GC) and track it in tests.

### 2.5 Factory reset

- Erase by destroying keys: wipe the encryption keys (M3.3), then reformat `data` with `mkfs.f2fs` (and `blkdiscard` where supported). Fast, and data cannot be recovered.
- Triggered from Settings or recovery; implemented as a flag that `tantraos-data-setup` handles on the next boot.

### 2.6 Space for updates and apps

- OTA bundles download to `/data/updates` (M6); check free space before downloading, delete after install.
- App packages: the native app format is still open (Flatpak is too heavy for 2 GB as its runtimes are large; a simple signed archive with a `.desktop` file is more likely). Record the decision as a new D-item. M1.11 did not need it: whatever the format, installing an app puts its `.desktop` file in `/data/apps/share/applications`, and the home screen picks it up from there.
- Waydroid images (about 1–1.5 GB unpacked) live under `/data/android`, never in the root slots.

### 2.7 Removable storage

- SD cards: mount as portable storage (exFAT or F2FS) under `/media/sdcard`, shared with the Files app and, optionally, with Waydroid.
- Not used for app data or swap on 0.1.

### 2.8 Storage tests

- Fill-disk test: fill `/data/user` to 100% and check the system still boots, logs, unlocks and can delete files.
- Power-loss test: kill QEMU during heavy writes, reboot, check F2FS recovers and the system is fine (repeat in a loop).
- Quota test: an app writing past its quota is stopped; Settings shows correct per-app numbers.
- 128 GB: run the storage tests on both disk sizes.

## Order of work

1. Per-app cgroups and lifecycle states (with M2), freezer for cached apps.
2. lmkd version 2 and trim signals.
3. `/data` layout, quotas and low-storage handling.
4. zram, MGLRU and F2FS tuning, each kept only if measurements improve.
5. Flash health, factory reset, removable storage.
6. Waydroid integration of all the above (with M9).

**Done when:** the stress tests pass at 2 GB with native apps and with Waydroid running, kills happen in the planned order, the fill-disk and power-loss tests pass on 64 and 128 GB, and Settings shows per-app memory and storage.
