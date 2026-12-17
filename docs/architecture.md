# Architecture

```
 apps (future: Flatpak/own runtime)       <- /data/apps
 shell: Wayland compositor + launcher     <- userspace/shell (weston placeholder)
 services: powerd sensord netd telephonyd <- userspace/powerd; the others stubs, D-Bus
 systemd (trimmed), iwd, seatd, Mesa      <- Buildroot
 Linux 6.18 LTS + fragments               <- kernel/config
 bootloader (A/B slot select)             <- U-Boot (QEMU: uboot-env.txt); device-specific on phones
```

Choices and why:
- **Linux LTS, not AOSP**: AOSP needs ~2 GB+ just for the base system; this stack idles far lower.
- **glibc + systemd**: maximum driver/blob and package compatibility. musl or runit/s6 can later save RAM; revisit after measuring.
- **Read-only erofs root, F2FS data**: erofs is compact and fast to read; F2FS is flash-friendly with zstd compression.
- **zram, no disk swap**: protects flash wear and is faster; see `memory-budget.md`.
- **Hardware needs ports**: QEMU validates boot, RAM and storage logic only. GPU, modem, camera, sensors, suspend need device ports.
