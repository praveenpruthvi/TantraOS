# Memory budget (2 GB device)

| Consumer | Target |
|---|---|
| Kernel (incl. slabs, page tables, GPU/ISP carve-outs) | 150–250 MB (carve-outs are device-specific, often the biggest item) |
| systemd + services + D-Bus | 60–100 MB |
| Compositor + launcher | 150–250 MB |
| **Idle used (enforced by `tools/mem-budget.sh`)** | **≤ 600 MB** |
| Left for apps | ≥ 1.2 GB (+ zram effective ~1.5–2x of its 1 GB) |

Mechanisms:
- zram = 50% of RAM with zstd (`tantraos-zram.service`), swappiness 150, page-cluster 0.
- PSI + cgroup v2: apps live in their own cgroups; a userspace low-memory daemon (systemd-oomd now, `tantraos-lmkd` later) kills background apps on `memory.pressure`, before the kernel OOM.
- Shell is capped (`MemoryHigh=300M`, `MemoryMax=400M`).
- MGLRU enabled, KSM off, THP madvise-only, modules off, debug off, `-Os` kernel.

Measure on every change; this budget is a target, not a measured result yet.
