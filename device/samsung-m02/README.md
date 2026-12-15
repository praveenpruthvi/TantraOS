# Samsung Galaxy M02: SM-M022G/DS

First real device for TantraOS (D7, M7) since 2026-12-15. It replaces the SM-T515 tablet (`device/samsung-gta3xl`), whose volume buttons are unreliable. Every Samsung recovery path needs those buttons.

| | |
|---|---|
| Model | SM-M022G/DS (dual SIM). SM-M022F is a variant |
| SoC | MediaTek MT6739(WW): 4× Cortex-A53, PowerVR GE8100 GPU |
| Memory, storage | 2 or 3 GB RAM (check the phone; with 3 GB boot with `mem=2G` to match the target), 32 GB eMMC |
| Screen | 6.5", 720×1600 |
| Boot | MediaTek preloader and LK, Samsung Download mode (Odin protocol, `heimdall` on Linux), Android Verified Boot |
| Firmware | latest public build M022GXXS4BWI2 (Android 11, October 2023) |

All of the above comes from public listings and is not yet checked on the phone.

## Kernel: Samsung's, not mainline

Decided with the user (2026-12-15). Mainline Linux has no MT6739 support: no SoC device tree, clocks, display, touch or USB. A mainline port would be months of driver work before a home screen. Samsung's own kernel for the M02 (vendor 4.x, from opensource.samsung.com) already drives the screen, touch, storage, USB, battery and buttons. TantraOS runs its userspace on it.

What this means:

- **The plan's mainline preference is waived for this device.** Kernel fixes come from Samsung's tree, and security fixes stop where Samsung's stopped (2023).
- **A 32-bit build:** Samsung's kernel is 32-bit ARM (confirmed from the source below), so TantraOS needs an armv7 Buildroot configuration next to the arm64 one. Everything in `userspace/` is plain C and should build for both.
- **No GPU driver:** the PowerVR GE8100 has no open driver. Weston keeps the pixman (software) renderer, as under QEMU. At 720×1600 that is usable.
- **Kernel options TantraOS needs** must be checked or added to Samsung's config: cgroup v2 with memory and PSI (M2), zram, F2FS with encryption (M3.3), dm-verity (M3.2), Landlock and seccomp (M3.4), user namespaces (bubblewrap), nftables (M3.6), loop and squashfs (M6). An old kernel may lack some of these (Landlock needs 5.13 or later). Each missing one has a fallback to choose.

## What Samsung's kernel source says (2026-12-15)

Source: `SM-M022G_SWA_RR_Opensource.zip` for build M022GXXS4BWI2 (opensource.samsung.com, 226 MB), unpacked in `dl/m02-src/` (not in git).

- **Linux 4.14.186, 32-bit ARM** (`ARCH=arm`, `a02_defconfig`; the M02 shares the Galaxy A02 board files). TantraOS needs an armv7 build for this phone.
- **Already in the config:**
  - cgroups with the memory controller and PSI (backported by Android);
  - zram, F2FS with encryption, ext4, dm-verity, loop;
  - seccomp filters, PID and network namespaces;
  - DRM and the MediaTek framebuffer, evdev input;
  - USB configfs with ACM serial and RNDIS networking.
- **Backported system calls:** `pidfd_open`, `pidfd_send_signal`, `memfd_create`, `getrandom`.
- **Can be switched on:**
  - user namespaces (bubblewrap);
  - nftables;
  - squashfs (RAUC bundles);
  - devtmpfs, autofs and fhandle (systemd);
  - `CONFIG_VT` for a console.
- **Missing in 4.14:**

  | Missing | Fallback |
  |---|---|
  | EROFS | squashfs or a read-only ext4 root |
  | `dm-mod.create` boot-time dm-verity | a small initramfs runs `veritysetup` |
  | Landlock | sandbox with namespaces and seccomp only |
  | `clone3`, `close_range`, `openat2`, the cgroup v2 freezer, `memory_recursiveprot` | C library and systemd fall back where they can |

- **systemd:** TantraOS's Buildroot ships systemd 258, which declares kernels below 5.4 unsupported. systemd 251 and later already require 4.15, so no maintained systemd officially supports this 4.14 kernel. Decided with the user (2026-12-15): keep systemd 258, and test it first in QEMU. A 32-bit TantraOS build boots on Samsung's own 4.14 tree, configured for QEMU instead of the phone, which keeps the Android backports. If that fails badly, fall back to systemd 250, the last release that supports 4.14.

## Steps

**A. Facts from the phone (no risk)**

1. Settings → About phone → Software information: build number, Android version, Knox, kernel version (the kernel version answers 4.x vs 5.x).
2. Settings → About phone: RAM and storage.
3. Developer options (tap Build number 7 times): is "OEM unlocking" there?

**B. Firmware and kernel source (downloads; nothing is flashed)**

1. The stock firmware for that exact build: AP, BL, CP and CSC. It is also the way back to Android.
2. Samsung's kernel source for SM-M022G, from opensource.samsung.com (search "SM-M022G"; pick the release matching the build).
3. Inspect: the boot image header, whether the kernel is arm or arm64, the kernel config (`/proc/config.gz` or in the source), the device tree, the display panel, and the partition layout.

**C. Unlock (needs the user's go-ahead: wipes the phone, trips Knox for good)**

The same Samsung flow as the tablet: OEM unlocking on, then Download mode (Volume Up + Volume Down while plugging in USB), then a long press of Volume Up to unlock. Afterwards, check that OEM unlocking still shows as unlocked once set up again.

**D. First boot (needs the user's go-ahead for each flash)**

Samsung's kernel, built with the TantraOS options, plus a TantraOS root on a partition that Android does not need for booting back (to be chosen from the partition layout). Android stays restorable with Odin or `heimdall` and the stock firmware.
