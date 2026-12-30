# Samsung Galaxy M02: SM-M022G/DS

First real device for TantraOS (D7, M7) since 2026-12-15. It replaces the SM-T515 tablet (`device/samsung-gta3xl`), whose volume buttons are unreliable. Every Samsung recovery path needs those buttons.

| | |
|---|---|
| Model | SM-M022G/DS (dual SIM). SM-M022F is a variant |
| SoC | MediaTek MT6739(WW): 4× Cortex-A53, PowerVR GE8100 GPU |
| Memory, storage | 2 GB RAM (the TantraOS target, so no `mem=` limit is needed), 32 GB eMMC; checked on the phone |
| Screen | 6.5", 720×1600 |
| Boot | MediaTek preloader and LK, Samsung Download mode (Odin protocol, `heimdall` on Linux), Android Verified Boot |
| Firmware | M022GXXS4BWI2 (Android 11, October 2023), the latest public build; on the phone (checked 2026-12-16) |
| Kernel on the phone | 4.14.186-24267853, built Sep 27 2023: the same changelist (CL24267853) as the stock firmware files, and the same build as the kernel source in `dl/m02-src` |

Checked on the phone (2026-12-16): build, kernel version, RAM and storage, and OEM unlocking (offered and turned on). The SoC and screen come from public listings.

## Kernel: Samsung's, not mainline

Decided with the user (2026-12-15). Mainline Linux has no MT6739 support: no SoC device tree, clocks, display, touch or USB. A mainline port would be months of driver work before a home screen. Samsung's own kernel for the M02 (vendor 4.x, from opensource.samsung.com) already drives the screen, touch, storage, USB, battery and buttons. TantraOS runs its userspace on it.

What this means:

- **The plan's mainline preference is waived for this device.** Kernel fixes come from Samsung's tree, and security fixes stop where Samsung's stopped (2023).
- **A 32-bit build:** Samsung's kernel is 32-bit ARM (confirmed from the source below), so TantraOS needs an armv7 Buildroot configuration next to the arm64 one. Everything in `userspace/` is plain C and should build for both.
- **No GPU driver:** the PowerVR GE8100 has no open driver. Weston keeps the pixman (software) renderer, as under QEMU. At 720×1600 that is usable.
  The web engine draws with Mesa's llvmpipe and decodes video with libvpx's NEON code, both on the CPU. A 360p clip is nearly smooth; YouTube's 480p reaches the screen only about 7 times a second, because every frame redraws the whole window on the CPU (2026-12-29). H.264 is decoded in hardware ([userspace/vdec](../../userspace/vdec/README.md)); drawing is still on the CPU.
- **The display reports a size of 0 mm** (Samsung's framebuffer driver does not tell it). Software that works out a density from it gets infinity: new Browser tabs were blank until `gtk-xft-dpi` was set (`userspace/apps/gtk-settings.ini`).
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

  **Result (2026-12-16): systemd 258 works on 4.14** with one kernel backport (0010) and three small systemd patches (below). Samsung's tree already has Android's backports of `pidfd_open`, `pidfd_send_signal` and pidfd polling. No fallback to 250 is needed.

## QEMU stand-in

`tantraos_qemu_arm_m02_defconfig` builds 32-bit TantraOS on Samsung's kernel, configured for the QEMU `virt` machine instead of the phone:

- **Source:** `Kernel.tar.gz` from Samsung's zip (`SM-M022G_SWA_RR_Opensource.zip`, release M022GXXS4BWI2), unpacked into `dl/m02-src/`. It is not in git: the zip comes from opensource.samsung.com after accepting Samsung's terms.
- **Patches:** `kernel-patches/` makes the tree build with Buildroot's GCC 15 and with the vendor drivers turned off:

  | Patch | Why |
  |---|---|
  | 0001 | the Makefile hardcodes Google's clang-r383902; use `$(CROSS_COMPILE)gcc` |
  | 0002 | `#alloc` section flags in ARM `.S` files, which newer binutils reject |
  | 0003 | a duplicate `set_selection()` left by a merge |
  | 0004 | `mt_get_uartlog_status()` declared twice |
  | 0005 | two prototypes GCC 15 rejects |
  | 0006 | `-Werror` in `mm/` (GCC 15 array-compare and format warnings) |
  | 0007 | weak fallbacks for MediaTek/Samsung symbols that generic code calls unconditionally |
  | 0008 | `mt6739.dtb` built only for the MT6739 |
  | 0009 | printk dropped all console output without MediaTek's UART console driver |
  | 0010 | `waitid(P_PIDFD)`, backported from Linux 5.4; systemd 258 waits on every child this way |
  | 0011 | `ksm_flock()`/`blk_crypto_flock()`: the same `extern inline` problem as 0005 (phone config) |
  | 0012 | ignore the `-Werror` that vendor Makefiles add: GCC 15 warns about much of MediaTek's code |
  | 0013 | a missing `(void)` in `sec_debug_softdog.c` (phone config) |
  | 0014 | `net_speed_monitor.c`: 64-bit division with `div_u64()`; GCC wanted a libgcc helper, and the old 32-bit branch kept the remainder instead of the quotient |
  | 0015 | kbuild adds `-I$(src)` in in-tree builds too, as it does with `O=`: MediaTek's `ComboA/mt6739/autok_dvfs.h` includes `autok.h` from the directory above (Buildroot builds in tree) |
  | 0016 | `fbdrm`, a small KMS driver over a legacy fbdev (below) |
  | 0017 | the touch follows the fbdev's blank events (below) |
  | 0018 | `proc_mount()` records a pid namespace's own user namespace, as mainline 4.14 does: with the caller's, bubblewrap could not mount `/proc` in an app sandbox (EBUSY), so no sandboxed app started (December 2026; found when `test-phone-layout.py` first opened apps other than Terminal) |
  | 0019 | `MEDIATEK_SOLUTION` no longer selects the firmware loader's user-helper fallback: with it, a missing optional file (the WMT driver's `WMT_STEP.cfg`) waited 60 s for a helper TantraOS does not have (December 2026, D2) |
  | 0020 | fbdrm copies frames faster: a write-combined mapping of mtkfb's memory (mtkfb maps it uncached) and a direct red/blue swap for its XBGR8888 layout; `fbdrm.copy_us` and `fbdrm.frames` for measuring (December 2026, D2) |
  | 0021 | the Wi-Fi driver's PMKID cache functions (`rsnFlushPmkid` and three more) read an uninitialised `prStaRec` to pick the BSS: iwd's PMKSA flush oopsed the kernel and the watchdog reset the phone. They use the station's BSS now (December 2026, D2) |
  | 0022 | playing through PCM 7 (`I2S0DL1`) runs the AW8896 speaker amplifier, with the 64-bit frame clock it needs, and takes 24-bit samples (December 2026, M5.3; see Sound) |
  | 0023 | fbdrm copies only what changed since the page was last shown, from the compositor's `FB_DAMAGE_CLIPS`; `fbdrm.damage=0` copies whole frames again, `fbdrm.copy_px` counts the pixels copied. In an emulator, 920 random updates on one and two pages gave the right pixels each time and copied 12–22 % of them (December 2026) |
  | 0024 | `/dev/ion` buffers are handed over between the CPU and the graphics chip (`DMA_BUF_IOCTL_SYNC` cleans or drops the CPU's cache; it did nothing, and the CPU read old pixels) |
  | 0025 | A program's cache request to `/dev/ion` goes through the buffer's own pages: for memory that was mapped but not yet touched it stopped the kernel and restarted the phone |

- **Config:** `multi_v7` plus `board/qemu-arm-m02/linux.fragment`. The fragment turns off every SoC but `virt` and the Samsung/MediaTek drivers, which default on in this tree.
- **systemd patches** (`board/qemu-arm-m02/patches/systemd/`, only in this build, through `BR2_GLOBAL_PATCH_DIR`):

  | Patch | Missing in 4.14 | Without it |
  |---|---|---|
  | 0001 | `clone3()` (5.3), which glibc's `pidfd_spawn()` needs | no service starts; falls back to `posix_spawn()` |
  | 0002 | nexthop objects (5.3) | networkd exits; now ignored, as for qdiscs |
  | 0003 | `SO_BINDTOIFINDEX` (5.0) | resolved cannot listen; falls back to `SO_BINDTODEVICE` |
  | 0004 | (the phone's kernel) a link message with ifindex 0 while Wi-Fi comes up | resolved stops on an assertion once per boot and is restarted; now ignored, as networkd does |
  | 0005 | `open_tree()`, `move_mount()` (5.2) | systemd-nspawn cannot share folders with a container, so Debian (developer mode) did not start; now a plain bind mount |

- **Run:** `make m02-build`, then `make m02-run` or `tools/run-qemu-m02.sh` (`qemu-system-arm -M virt,highmem=off`, 2 GB, virtio-rng). `highmem=off` keeps the PCI config window where a 32-bit kernel can map it.

**Result (2026-12-16):** TantraOS boots to the lock screen and home screen in 9.3 s with no failed units. Networking, DNS, the firewall, the encrypted `/data` and touch input all work. `free` shows 76 MB used just after login (not the same measure as the arm64 suite's idle-memory check). The arm64 test suite has not been run against this build; it assumes EROFS, dm-verity and U-Boot.

**Phone kernel (2026-12-16):** the phone's own `a02_defconfig`, with every vendor driver on, builds with Buildroot's GCC 15 after 0011–0014, plus `CONFIG_SECTION_MISMATCH_WARN_ONLY=y` (GCC inlines differently from Samsung's clang). The zImage is 10.3 MB; the stock one is 10.6 MB. So Samsung's clang is not needed. It is not booted yet, and the TantraOS options are not added yet.

Earlier plan: on the phone, Samsung's clang and the vendor drivers come back. Patches 0002–0005 and 0007–0010 are probably still needed there, and so are the systemd patches.

## Steps

**A. Facts from the phone (no risk)**

1. Settings → About phone → Software information: build number, Android version, Knox, kernel version (the kernel version answers 4.x vs 5.x).
2. Settings → About phone: RAM and storage.
3. Developer options (tap Build number 7 times): is "OEM unlocking" there?

Done on 2026-12-16: build M022GXXS4BWI2, kernel 4.14.186-24267853, 2 GB RAM, 32 GB storage, OEM unlocking offered and on. The phone was then reset.

**B. Firmware and kernel source (downloads; nothing is flashed)**

1. The stock firmware for that exact build: AP, BL, CP and CSC. It is also the way back to Android.
2. Samsung's kernel source for SM-M022G, from opensource.samsung.com (search "SM-M022G"; pick the release matching the build).
3. Inspect: the boot image header, whether the kernel is arm or arm64, the kernel config (`/proc/config.gz` or in the source), the device tree, the display panel, and the partition layout.

Done on 2026-12-16. The stock firmware is `SAMFW.COM_SM-M022G_INS_M022GXXS4BWI2_fac.zip` from samfw.com (2,876,068,717 bytes; MD5 `f6d8b723eaeb9c74fe370e65c1bf2d45`, which matches the site). It holds AP and BL M022GXXS4BWI2, CP M022GXXS4BWI1 and CSC `OMC_ODM` M022GODM4BWI1. It is unpacked in `dl/fw/m02/`, which is not in git. `make fw-inspect FW="dl/fw/m02/AP_… dl/fw/m02/BL_…" FW_OUT=out/fw-m02` reads it:

- **Boot image:** header v2, page size 2048, board `SRPTL03A004`.
  - Kernel at 0x40008000 (base 0x40000000), tags and DTB at 0x44000000, ramdisk at 0x45000000.
  - cmdline `bootopt=64S3,32S1,32S1`: LK starts the kernel in 32-bit mode.
  - Samsung footer.
- **Kernel:** a plain 32-bit ARM zImage with no MediaTek header, the same format Buildroot builds.
- **DTB:** in the boot image, `mediatek,mt6739`.
  - The memory node is a 512 MB placeholder that LK fills in (the phone has 2 GB).
  - Stock bootargs: `vmalloc=340M swiotlb=noforce cgroup.memory=nosocket,nokmem androidboot.hardware=mt6739 maxcpus=4 …`.
  - The board overlays are in `dtbo` (3 entries, "Samsung,A02 EUR OPEN 00/01").
- **AVB:** `vbmeta`, `vbmeta_samsung` and `vbmeta_vendor`, with verification on (flags 0). Booting our own image will need a `vbmeta` with verification turned off, as on the tablet.
- **Partitions** (PIT `A02_EUR_OPEN.pit` in the CSC, 55 entries), the ones that matter here:

  | Partition | Size | Note |
  |---|---|---|
  | `boot` | 24 MB | Android's kernel |
  | `recovery` | 24 MB | first TantraOS kernel goes here, so Android keeps booting |
  | `vbmeta`, `vbmeta_samsung`, `vbmeta_vendor` | 64 KB each | AVB |
  | `misc` | 512 KB | |
  | `metadata` | 32 MB | |
  | `super` | 3,880 MB | Android's dynamic partitions (system, vendor, product) |
  | `prism`, `optics`, `cache`, `carrier`, `omr`, `spu` | 24–400 MB | Samsung extras |
  | `userdata` | rest of the 32 GB | Android's data |

  No free partition is big enough for a 768 MB TantraOS root without touching Android's partitions. The phone has a **dedicated microSD slot**, so the first boot can keep Android intact: kernel in `recovery`, root on a microSD card. Using `super` or `userdata` instead means giving up Android, which the stock firmware can restore. That choice is for the user, at step D.

**C. Unlock (needs the user's go-ahead: wipes the phone, trips Knox for good)**

The same Samsung flow as the tablet: OEM unlocking on, then Download mode (Volume Up + Volume Down while plugging in USB), then a long press of Volume Up to unlock. Afterwards, check that OEM unlocking still shows as unlocked once set up again.

Done on 2026-12-16 by the user. The first try only switched on OEM unlocking: Download mode still showed `OEM LOCK: ON (U)`. After the Volume Up long press and the wipe it shows `OEM LOCK: OFF`. Download mode has no `KG STATE` line. Knox is tripped.

**D. First boot (needs the user's go-ahead for each flash)**

Samsung's kernel, built with the TantraOS options, plus a TantraOS root on a partition that Android does not need for booting back (to be chosen from the partition layout). Android stays restorable with Odin or `heimdall` and the stock firmware.

**D1. Test boot: does our kernel start?** Only `boot` and `vbmeta` change.

- Build:
  - `make m02-phone-kernel`;
  - `make fw-inspect FW="dl/fw/m02/AP_… dl/fw/m02/BL_…" FW_OUT=out-m02/fw`;
  - then `device/samsung-m02/test-boot/make.sh` in the build container.
- **`out-m02/flash/boot-test.img`:**
  - our kernel plus `test-boot/init`, a busybox initramfs that touches no storage;
  - packed with the stock header, command line and device tree.

  It prints the kernel version, memory, CPUs and framebuffers on the screen. It offers a shell over USB: the configfs ACM gadget appears as `/dev/ttyACM0` on the PC.
- **`out-m02/flash/vbmeta-disabled.img`:** an empty vbmeta with verification off (flags 2).
- **Flash, from Download mode** (needs the user's go-ahead):

  `heimdall flash --boot out-m02/flash/boot-test.img --vbmeta out-m02/flash/vbmeta-disabled.img`
- **Back to Android:** `heimdall flash --boot out-m02/flash/stock-boot.img --vbmeta out-m02/flash/stock-vbmeta.img`. These are the stock images from `fw-inspect`. The full stock firmware in `dl/fw/m02` restores everything else.
- If the screen stays black, hold Volume Down + Power for about 10 s to restart. Volume Up + Volume Down while plugging in USB reaches Download mode.

**Result of D1 (2026-12-16): Download mode refuses the images.** `heimdall` uploads `boot` and `vbmeta`, then the phone shows "Only official released binaries are allowed to be flashed : boot" (and `: vbmeta` when vbmeta is sent alone), and heimdall reports "Failed to receive session end confirmation". Nothing was written: Android still boots, with the stock kernel and `veritymode enforcing`. Android reports `flash.locked=0`, `verifiedbootstate=orange` and `sys.oem_unlock_allowed=1`. The KnoxGuard state cannot be read without root.

The likely cause, not yet confirmed, is the waiting period after an unlock (RMM/KG "Prenormal"): Download mode refuses custom binaries until the phone has been online for about 7 days. The plan:

- keep the phone online, with no factory reset;
- try a `vbmeta`-only flash once a day, each time with the user's go-ahead (it is harmless while refused);
- if it is still refused after 7–8 days, look at other ways (for example Thor).

**Result of D1, second try (2026-12-25): our kernel starts.**

- **The lock was gone:** Download mode no longer showed KG STATUS, and took the `vbmeta`-only flash. Android then stopped at "Can't load Android system" until a factory data reset; after it, Android starts with verification off.
- **First flash of `boot-test.img`: a black screen and nothing on USB.** `boot-stockkernel-test.img`, Samsung's own kernel with our initramfs, read the log that boot left in RAM (pstore): every kernel message took 17-35 ms. It was the framebuffer console drawing each line in software (Samsung's kernel has none and finishes booting in 2.5 s). Our kernel was still probing drivers at 8.7 s when the hardware watchdog reset it (`reboot reason=wdt`), again and again. The panel shows only what the display driver sends, so fbcon's text never appeared. The phone fragment now leaves fbcon out (the VT stays, with the dummy console).
- **With that fix, our kernel boots:** the test init starts at 4.65 s and reports 1.92 GB of memory, 4 CPUs, `fb0`, 87 block devices and the USB device controller `musb-hdrc`.
- **USB serial carries no data:** the ACM port appears on the PC as `/dev/ttyACM0` (with either kernel), but nothing reaches it either way; not yet understood. The test init therefore also sends its report in the USB device's strings: page i/N in the manufacturer string, the text in the product and serial number strings, the next page every 2 s, round and round. `device/samsung-m02/collect-usb-report.py > report.txt` puts the pages back together (no root needed: Linux shows the strings in sysfs). Its first 4 pages may be missed; the next pass has them. The report holds the phone's serial number and other identifiers: keep it out of the repository.

**D2. The TantraOS image (phone storage, Android is replaced)**

The phone has no microSD card, so TantraOS takes Android's partitions. The stock firmware restores Android.

- **Build:** `make m02-phone-build` (`tantraos_m02_defconfig`, output in `out-m02phone/`). `board/samsung-m02/post-image.sh` writes `out-m02phone/images/flash/`:
  - `boot.img`: the phone kernel, the TantraOS initramfs and the stock device tree (from Samsung's `boot.img`, taken by `make m02-firmware`; see the D2 result), packed as LK expects (header v2, page 2048, the stock offsets and board name, `bootopt=64S3,32S1,32S1 console=tty0`, Samsung footer). It must fit the 24 MB `boot` partition;
  - `super.img`: 1 MiB reserved, then the root filesystem (ext4) for slot A;
  - `vbmeta.img`: verification off;
  - `FLASHING.txt`: the heimdall command and SHA-256 sums.
- **Layout:**

  | Partition | TantraOS use |
  |---|---|
  | `boot` | kernel, initramfs, device tree |
  | `super` (3,880 MB) | `rootfs_a` at 1 MiB and `rootfs_b` at 1 MiB + 1 GiB, 1 GiB each, mapped with device-mapper `linear` |
  | `metadata` | the A/B state, a text block in its first 512 bytes (U-Boot's role on the QEMU builds) |
  | `userdata` | `/data`, F2FS, formatted by `tantraos-data-setup` on first boot |

- **Initramfs** (`board/samsung-m02/initramfs/init`, busybox and `dmsetup`):
  - finds partitions by their names in `/sys/class/block/*/uevent`;
  - picks the slot with U-Boot's rules: tries counters and fallback to the other slot; a blank state block means first boot on slot A;
  - maps the slot from `super` read-only and mounts it;
  - writes `/run/tantraos-boot/slot` and the machine ID, then `switch_root`s to systemd.

  If the root cannot be mounted, it marks the slot bad and offers a shell over USB (ACM gadget).
- **Overlay** (`board/samsung-m02/overlay`):
  - `slot.conf` points `tantraos-slot` at `metadata`;
  - `storage.conf` sets `DATA_GROW=0`: the phone keeps its partition table;
  - a udev rule names `userdata` as `data`.
- **Display:** the kernel has the DRM core but the panel has only MediaTek's fbdev driver, `mtkfb` (32 bpp, red at bit 0, blue at bit 16, several pages of `yres`). Weston 15 has no fbdev backend. Kernel patch 0016 adds `fbdrm`:
  - one CRTC, plane and connector (`DSI-1`) with the fbdev's mode;
  - dumb buffers in vmalloc memory, so no CMA is needed;
  - each frame is copied into the fbdev page that is not on screen, converting XRGB8888 to the fbdev's channel order, and the fbdev is panned to it.

  `fbdrm.fb=N` picks the fbdev; the default is the first one that is not DRM's own emulation.

  Tested in QEMU (2026-12-16) on the stand-in kernel, using `tools/run-qemu-m02.sh` with `KERNEL=`, `GPU=` and `APPEND=`:
  - over `vfb` at 720×1600 with mtkfb's channel order, Weston 15 (pixman) draws the lock screen in the right colours, and with two pages it alternates between them and pans;
  - over the `bochs-display` fbdev, the lock screen shows on screen.
- **Wi-Fi** (2026-12-17, investigated from the kernel source and the stock `vendor` partition; not yet tried on the phone):
  - **Hardware:** Wi-Fi, Bluetooth, GPS and FM sit in the MT6739's connectivity block (CONSYS). It is driven by MediaTek's WMT driver over BTIF and the `wlan_drv_gen2` Wi-Fi driver. Both are built into the phone kernel.
  - **How Android starts it** (`init_connectivity.rc`):
    - `wmt_loader` uses `/dev/wmtdetect`: it reads the SoC chip ID, takes down the detect driver (`MODULE_CLEANUP`), then runs `DO_MODULE_INIT`, which registers the BT, GPS, FM and Wi-Fi drivers.
    - `wmt_launcher -p /vendor/firmware/` uses `/dev/stpwmt`: it sets `WMT_SOC.cfg` and the transport (BTIF, FM over COMM, value `0x23`), then answers the kernel's text requests. At power-on the kernel asks `srh_patch`, and the launcher replies with the patch files, their order and their load address.
    - Wi-Fi is switched on by writing to `/dev/wmtWifi`: first `WR-BUF:NVRAM` plus the calibration data, then `1`.
  - **Patch order and address:** these are taken from the 4 bytes at offset 24 of each patch header:
    - the high nibble of byte 0 is the number of patches;
    - the low nibble is the patch's place in the order;
    - bytes 1–3 are the address.

    The kernel never decodes these bytes; the rule was read from Android's `wmt_launcher` (disassembled). For this phone, `ROMv2_lm_patch_1_1_hdr.bin` loads first, at `00000af0`, and `ROMv2_lm_patch_1_0_hdr.bin` second, at `00000600`.
  - **Files the drivers need:**
    - the WMT patches and `WMT_SOC.cfg` come through `request_firmware()`, from `/lib/firmware`;
    - the Wi-Fi driver opens `/vendor/firmware/WIFI_RAM_CODE_6755` by a fixed path, so the image has `/vendor/firmware` → `/lib/firmware`;
    - `WIFI` is the factory-default calibration.
  - **Calibration and MAC address:** the phone's own calibration is in `APCFG/APRDEB/WIFI` on the `nvdata` partition. Samsung keeps the MAC address in `wifi/.mac.info` on `efs`, which Android's `macloader` writes to `/sys/wifi/mac_addr`. TantraOS never flashes, formats or writes these partitions. It mounts them read-only without journal replay (`noload`), only to read those two files.
  - **TantraOS replacement:** `connectivity/tantraos-wmt.c`, package `tantraos-m02-wmt`. It is written from the kernel interface only; no Android binary runs.
    - `tantraos-wmt.service` (`tantraos-wmt daemon`) does the loader's and the launcher's jobs.
    - `tantraos-wifi-power.service` (`tantraos-wmt wifi-on`/`wifi-off`) passes the calibration and MAC address to the driver, then powers Wi-Fi on before iwd starts.
    - `tantraos-wmt list-patches` prints the patch plan without the device. On the stock files it gives the order above.
  - **Firmware:** `make m02-firmware` takes the files (five for Wi-Fi, three for the speaker amplifier) from the stock AP archive in `dl/fw/m02` (AP → `super` → `vendor` → `/firmware`, with `tools/android-super.py` and debugfs) into `dl/fw/m02-firmware`. Their SHA-256 sums are checked. They are MediaTek's and Awinic's binaries, so they stay out of git, and `make m02-phone-build` needs them.
  - **Open questions for the phone:**
    - whether iwd works with `wlan_drv_gen2`'s cfg80211 support (wpa_supplicant is the fallback);
    - whether the driver offers rfkill for the quick-settings tile;
    - Bluetooth (`soc3_0`/ROMv2 BT patches, `/dev/stpbt`) comes later.
- **Touch** (2026-12-17, from the kernel source; not yet tried on the phone):
  - **Hardware:** the touch is part of the panel's display driver chip. Depending on the panel this is a Novatek NT36525 or NT36575 (`novatek,NVT-ts-spi`) or an ILITEK ILI9881X or ILI9882Q (`iliteck,ili9882x-spi`), on SPI. Both drivers are built in and report standard multitouch (`INPUT_PROP_DIRECT`), so libinput and Weston use them as they are. The bootloader's `lcdtype=` tells the driver which panel it has.
  - **Firmware:** the chip has no flash. The driver loads the firmware at start-up, before the root file system is mounted, and again after every screen-on. All six files for the M02's panels come with Samsung's source (`firmware/tsp_novatek`, `firmware/tsp_ilitek`) and are built into the kernel (`CONFIG_EXTRA_FIRMWARE` in `buildroot/board/samsung-m02/linux.fragment`). `a02_defconfig` built in only one, so the other panels would have waited 60 s and had no touch.
  - **Screen off and on:** the device tree selects Samsung's "sysinput" scheme, where Android writes `/sys/class/sec/tsp/enabled` (`1,0` before the screen goes off; `2,0` and then `2,1` around screen-on). Without Android nothing writes it. Kernel patch 0017 makes both drivers follow the fbdev's blank events in the same order. When the shell turns the screen off (power key, idle), Weston turns the output off, fbdrm blanks mtkfb, which powers the panel down, and the touch chip sleeps before it. On the way back it wakes and reloads its firmware. The sysinput file still works.
- **Keys** (from the device tree; not yet tried on the phone): the `mtk-kpd` input device gives power `KEY_POWER` (116, from the PMIC), volume up `KEY_VOLUMEUP` (115) and volume down `KEY_VOLUMEDOWN` (114). The key map is in the board overlay in the phone's own `dtbo` partition, which TantraOS does not change. The image has no systemd-logind, so nothing powers off on a key press. The shell's power key locks and turns the screen off, and turns it on again. The volume keys do nothing yet: they wait for audio (M5).
- **Sound** (2026-12-28; the speaker plays on the phone, the patched kernel is not yet tried):
  - The speaker hangs on an Awinic AW8896 (I2C 4-0034), an amplifier with its own processor. At the first playback the driver loads `aw8896_reg.bin`, `aw8896_fw_e.bin` and `aw8896_cfg.bin`; `make m02-firmware` takes them from the stock `vendor` partition too.
  - Its sound and clock come from I2S3, which only PCM 7 (`I2S0DL1_PLayback`) drives; the amplifier itself sat on PCM 30 (`Speaker_PLayback`), which carries no data. It starts only while the clock runs at 64 bits a frame, so 16-bit playback failed with `dsp working wdt, dsp fw&cfg update failed`.
  - Tried from the USB console with a small test program: PCM 7 with 24-bit samples in 32-bit frames, and PCM 30 prepared next to it, gave `init ok`, a running watchdog (register 0x42) and status 0x1311. The user heard the test beeps (quarter level, 660 Hz). Kernel patch 0022 makes plain playback do this, and `/etc/asound.conf` (overlay) makes PCM 7 the default device, with conversion to 24 bits at 48 kHz.
  - Not done: volume keys, the headphone jack (PCM 0, `Audio_Amp_L/R_Switch`), the earpiece, the microphone, one app's sound over another's (PipeWire, M5.3).
- **Battery and charging** (2026-12-17, from the kernel source; not yet tried on the phone):
  - Samsung's battery driver (`sec_battery`, with the S2MU005 charger and fuel gauge) gives `/sys/class/power_supply/battery` (type `Battery`, `capacity`, `status`) and the chargers `usb`, `ac`, `wireless` and `pogo` (`online`). The S2MU005's own supplies are type `Unknown`. `tantraos-powerd` (master, M5.4) reads these as they are: the status bar, the low-battery warnings and the shutdown at 0 % need nothing for this phone.
  - **Charger mode:** when a charger is plugged into a phone that is off, LK boots `boot` with `androidboot.mode=charger`. Samsung's kernel then runs in "lpcharge" mode, and the touch driver, for one, goes to sleep at once. The initramfs starts `tantraos-charger.target` instead of the normal system: only `tantraos-powerd --charger` runs, and the screen is turned off. Holding power for a second reboots into the normal system; unplugging turns the phone off. The A/B state is left alone, so a slot that is not confirmed yet does not use up a try. `tantraos-charger-ui` (master) shows the battery and its level for 10 s; a power key press shows it again.
- **Suspend** (master, M5.4): powerd suspends to RAM when the screen is off and no wakelock is held. The phone's kernel has `PM_WAKELOCKS` but not `PM_AUTOSLEEP`, which is all powerd needs. `board/samsung-m02/post-build.sh` turns suspend back on after the QEMU board's script turns it off, and sets `stay-awake-plugged = yes` in `/etc/tantraos/power.conf`: while a charger or the PC's USB is connected the phone stays awake, so the USB console stays up for the first boots. The VT stays (with the dummy console: fbcon made the kernel so slow that the watchdog reset it, see D1); seatd runs with `SEATD_VTBOUND=0`, so the console switch around a suspend does not take the screen from Weston. Not yet tried on the phone: whether the power key and the charger wake it, and the sleep current. `qemu-phone-layout.sh` turns suspend off, as in every QEMU image.
- **Backlight:** each panel driver (`smcdsd`) registers the backlight `panel`, 0–306, set over DSI through a brightness table. Values 256–306 are Samsung's outdoor boost (only for auto-brightness in sunlight); Android's slider stops at 255, about 83 % of the panel's maximum. `/etc/tantraos/backlight.conf` (`panel 255`) makes that settingsd's 100 %. The panel keeps its level across screen off and on.
- **Screen** (2026-12-17): fbdrm gives Weston one DSI connector (`DSI-1`) with one mode, 720×1600 at 60 Hz, portrait, so no rotation is needed. `buildroot/board/samsung-m02/weston-output.ini` sets `scale=2`, which makes it 360×800 dp: the width the home screen is designed for, and GTK apps follow the same scale. `board/samsung-m02/post-build.sh` puts it in place of the general `[output]` block in `weston.ini`. The same file has a `Virtual-1` block for the QEMU check, whose screen is 720×1600 too. The home screen draws its four surfaces at the output's scale, which it reads from `wl_output` (Weston 15 has no `preferred_buffer_scale`), so text stays sharp.
- **QEMU check of the boot path:** `device/samsung-m02/test-phone-layout.py` (on the host) boots the phone's boot path with `qemu-phone-layout.sh`. That makes a GPT disk with `metadata`, `super` and `userdata`, writes `super.img` into it and boots the stand-in kernel with the phone initramfs (`APPEND=` adds kernel arguments). Result (2026-12-19, 21/21):
  - slot A is picked, and the root is the `linear` map of `super`, ext4, read-only;
  - `/data` is F2FS on `userdata`;
  - there are no failed units, userspace starts in 8.7 s, and powerd runs, with suspend on and awake while plugged in in `power.conf` (turned off by `qemu-phone-layout.sh`);
  - after a reboot, the machine ID, the slot and the files in `/data` are all kept;
  - at 720×1600, scale 2: the home screen draws at scale 2, the lock screen is laid out in dp, a swipe unlocks, a tap opens Terminal, and Terminal gets 360×772 dp below the 28 dp status bar;
  - with `androidboot.mode=charger`, only the charger target starts; with no charger it turns itself off; and a slot that is not yet confirmed keeps its tries.
- **First-boot check** (package `tantraos-m02-check`, files in `device/samsung-m02/check/`):
  - `tantraos-check` prints PASS, FAIL or INFO for each part of the phone:
    - system: slot, read-only root, `/data`, memory, zram, failed services, start-up time;
    - display: mtkfb, fbdrm's `DSI-1` at 720×1600, Weston, scale 2;
    - touch: `sec_touchscreen` and the driver's log;
    - keys: `mtk-kpd` with power and both volume keys;
    - battery and chargers, as seen by the kernel and by powerd;
    - backlight: the panel and settingsd's capped brightness;
    - Wi-Fi: WMT, power, `wlan0`, the MAC address, iwd and a scan;
    - for information: modem, audio, sensors and cameras.
  - `--interactive` asks for both volume keys, two power presses, three touches, and a touch after the screen was off and on.
  - The report, with `dmesg`, the journal, `weston.log` and the kernel command line, is saved in `/data/tantraos-check/<time>/`. The last five are kept.
  - `tantraos-check.timer` runs it 90 s after each boot and shows the summary as a notification.
  - In QEMU (`test-phone-layout.py`) the system and screen checks pass, and the phone's own hardware fails, as expected.
- **USB console** (developer builds): `tantraos-usb-console.service` sets up a configfs ACM gadget in the running system, like the initramfs's rescue shell. With the phone on a PC's USB port, `screen /dev/ttyACM0` gives a root login (the developer password). Release builds mask `serial-getty@`, so there is no login there.
- **First boot, step by step** (after the flash):
  1. Watch the screen: kernel messages, then the lock screen. If it stops in the initramfs, the rescue shell is on `/dev/ttyACM0`.
  2. Connect the phone to the PC and log in on `/dev/ttyACM0`.
  3. Run `tantraos-check --interactive` and follow the prompts.
  4. Copy `/data/tantraos-check/` off the phone (over the console, or with `adb`-free tools such as `base64` and a terminal log).
- **Flash** (when Download mode accepts it, and with the user's go-ahead): `heimdall flash --vbmeta vbmeta.img --boot boot.img --super super.img`.

**Result of D2 (2026-12-25): TantraOS runs on the phone.**

- **First flash: a boot loop on the Samsung logo.** The kernel died before it could leave a log in pstore. The device tree built from Samsung's source describes a Trusty secure OS ("nebula"), but this phone runs TEEGRIS, so the kernel could not reach the secure world. `boot.img` now carries the device tree from the stock `boot.img`. `make m02-firmware` extracts it to `dl/fw/m02-firmware/boot-dtb.img` and checks its SHA-256; it is Samsung's file, so it stays out of git. With it, the phone shows the TantraOS lock screen.
- **`/data` did not mount.** Android's `userdata` was already F2FS with the label `data`, so `tantraos-data-setup` took it for ours and skipped the format. TantraOS mounts `/data` with compression, which that file system did not have, and the kernel refused the mount. `tantraos-data-setup` (master) now also checks the compression bit in the F2FS superblock (feature word at byte 3204, bit `0x2000`), and formats anything without it. After the fixed `super.img`, `/data` is a 24.2 GB F2FS with TantraOS's features.
- **What works:** boot, the lock screen on the panel, touch (swipe to unlock), the USB console login on `/dev/ttyACM0` (unlike in the test init), `/data`, the battery and charging.
- **`tantraos-check`: 18 passed, 6 failed** (on a run after the system had settled; an earlier one also failed the two display checks).
  - **Display:** `DSI-1` is `connected` at 720x1600, and the home screen draws at scale 2. A connector without a `detect` callback reads `unknown` until its first probe and `connected` after it (4.14's probe helper), and Weston probes at start. Why the earlier run saw `unknown` is not known; to watch on the next runs.
  - **Wi-Fi (all six failures):** the connectivity drivers never registered, so there was no `/dev/wmtWifi` and no `wlan0`.
    - **The cause:** `tantraos-wmt` went straight to `DO_MODULE_INIT`. The detect driver still held the SDIO driver name `mtk_sdio_client`, so the common driver's own registration failed with EBUSY (`common driver init finish:-16`), and the init stopped before Wi-Fi, Bluetooth, GPS and FM. The kernel runs that init only once per boot, so the service's restart reported success without doing anything. Android's `wmt_loader` (disassembled) sends `MODULE_CLEANUP` first; `tantraos-wmt` now does the same.
    - The kernel had no rfkill, and iwd exits without it ("Module rfkill failed to start: -2"). `CONFIG_RFKILL=y`.
    - The firmware loader's user-mode helper fallback was on (`MEDIATEK_SOLUTION` selects it, so kernel patch 0019 drops that; the fragment turns it off). The WMT driver asks for `WMT_STEP.cfg`, an optional file this phone does not have (Android's `vendor` has none either), and the kernel waited 60 s for a helper. `DO_MODULE_INIT` took 63 s. With the fallback off, a missing file fails at once.
  - Not yet tried again with these fixes: the kernel options are in `boot.img`, the `tantraos-wmt` fix in `super.img`.

**Why the phone felt slow (2026-12-25, measured over the USB console):**

- **A modem interface took one core.** `ccmni-lan`, the modem's LAN interface, is Ethernet-type, so `20-wired.network` made networkd bring it up and send DHCP. With the modem not running, its driver refuses every packet (`NETDEV_TX_BUSY`). The kernel requeued the packet and tried again about 860,000 times a second (`NET_TX` in `/proc/softirqs`), keeping `ksoftirqd/2` busy for good: a quarter of the phone's CPU. While that goes on, `ip link set ccmni-lan down` cannot finish (it waits for the queue to go idle) and hangs the shell. `board/samsung-m02/overlay/etc/systemd/network/10-modem.network` now keeps networkd away from `ccmni*` and `rmnet*`.
- **Each frame was expensive to copy.** A kworker (the DRM commit, where fbdrm copies the frame) used about a fifth of the CPU. mtkfb maps its memory uncached, and its channel order sent every pixel through fbdrm's generic conversion. Kernel patch 0020 maps the memory write-combined and swaps red and blue directly; `/sys/module/fbdrm/parameters/copy_us` shows the last copy's time.
- **Not a problem:** the load average (about 23) counts some 21 vendor kernel threads (TEE, modem, display, watchdog) that sleep in state D and use no CPU. Memory (115 MB used of 1.9 GB, zram unused), CPU frequency (schedutil, 962 MHz to 1.5 GHz) and temperatures (40-44 °C) were all fine.

**Wi-Fi after the fixes above (2026-12-25, second flash):**

- `MODULE_CLEANUP` worked: the common driver, Bluetooth, FM and Wi-Fi drivers start, `/dev/wmtWifi` appears, and the missing `WMT_STEP.cfg` costs nothing. The GPS driver returns `-EBUSY`, which the kernel adds to the result, so `tantraos-wmt` still exited with an error on its first start and `tantraos-wifi-power` failed on the dependency. Like `wmt_loader`, it now logs that and goes on.
- Started by hand, `tantraos-wifi-power` powered Wi-Fi on and `wlan0` appeared. iwd then flushed the PMKSA cache, and the Wi-Fi driver oopsed on an uninitialised pointer (`rsnFlushPmkid`; read from `/proc/last_kmsg` after the watchdog reset): kernel patch 0021.
- With the slowness fixes, the phone is 97% idle after boot, `NET_TX` is 0 a second, and fbdrm reports `swapping red and blue, write-combined`: 14 ms to copy a frame.
