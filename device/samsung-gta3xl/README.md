# Samsung Galaxy Tab A 10.1 (2019): SM-T515 ("gta3xl")

> **Replaced (2026-12-15)** as the first device by the Galaxy M02 ([../samsung-m02](../samsung-m02/README.md)): the volume buttons, which every Samsung recovery path needs, are unreliable. Kept for reference.

First real-hardware experiment (PLAN.md, M7 preview). The tablet is a spare, so it may be wiped.

| | |
|---|---|
| Model | SM-T515 (LTE); SM-T510 is the Wi-Fi model with the same board |
| SoC | Samsung Exynos 7904: 2× Cortex-A73 1.8 GHz + 6× Cortex-A53 1.6 GHz, Mali-G71 MP2 GPU. A variant of the Exynos 7885 |
| Memory, storage | 2 GB RAM (the TantraOS target), 32 GB eMMC (below the 64/128 GB the plan assumed) |
| Screen | 10.1", 1200×1920 |
| Boot | Samsung S-Boot; Download mode (Odin protocol, `heimdall` on Linux); Android Verified Boot |

## The test tablet

- Firmware T515XXU8CWD2 (bootloader binary 8), CSC INS (India), Android 11 / One UI 3.1, security patch December 2022.
- OEM unlocking is enabled in Developer options.
- **The volume buttons were broken** (the plastic button caps, not the switches). Download mode and recovery can be reached without them (`adb reboot download`, `adb reboot recovery`), but the bootloader unlock itself needs a long press of Volume Up on the Download mode screen, and the usual escape from a hung kernel (Volume Down + Power held) needs them too. They have a temporary fix since 2026-12-09; check them with `adb shell getevent -l /dev/input/event10` before step B.

## Kernel: mainline 6.18

Decided with the user (December 2026): mainline Linux, as the plan prefers, not Samsung's 4.4 kernel.

What mainline 6.18 has for the Exynos 7885 family (`arch/arm64/boot/dts/exynos/exynos7885*.dts*`, used by the Galaxy A8 2018):

| Works in mainline | Missing in mainline |
|---|---|
| CPUs (PSCI), timer, interrupt controller | Display controller (DECON) and panel |
| Clocks, pin control, chip id | USB (so no USB serial or USB networking yet) |
| eMMC (dw-mmc) | Touchscreen, PMIC (S2MPU), battery, charger |
| UART, I2C | GPU (Mali-G71 is Bifrost, so Panfrost could drive it once clocks and power domains exist) |
| Volume and power keys (GPIO) | Wi-Fi, Bluetooth, modem, audio, sensors, cameras, watchdog |

So the first boots show their console on the framebuffer the bootloader leaves on (`simple-framebuffer`) and use the buttons for input. Getting to the TantraOS home screen needs at least display or framebuffer, touch and USB, written or ported for mainline. That is driver work measured in weeks, and is the real content of this experiment.

## Plan

**A. Read the firmware (no risk; nothing is flashed)**

1. On the tablet: Settings → About tablet → Software information. Note the build number (for example `T515XXU8CWA1`). In Developer options, check that "OEM unlocking" exists.
2. Download the stock firmware matching that build (AP, BL, CP and CSC files). Keep it: it is also the way back to Android.
3. `make fw-inspect FW="path/AP_....tar.md5 path/BL_....tar.md5"` writes `out/fw-gta3xl/summary.txt`. It gives the boot image header (version, load addresses, whether the device tree is in the boot image or a separate `dtb` partition), the memory map, the framebuffer's reserved memory, the panel resolution and the button pins.
4. Fill the `FROM-FIRMWARE` values in `dts/exynos7904-gta3xl.dts` from it.

Done on 2026-12-09 with T515XXU8CWD2 (AP and BL from the multi-CSC `OMC_ODM` package). What the stock firmware says:

| | |
|---|---|
| Boot images | header v1, page 2048, kernel at 0x10008000 (base 0x10000000), tags at 0x10000100; device tree in the separate `dt` partition (one entry), board overlays in `dtbo` (GTA3XL EUR OPEN 02 and 03). Recovery carries its own dtbo (178140 bytes). |
| Memory | 0x80000000 + 0x3da00000 and 0xc0000000 + 0x40000000 (2 GB, minus what the bootloader keeps) |
| Framebuffer | 0xec000000, 20 MB reserved; panel HX8279D over DSI (4 lanes), 1200x1920 at 60 Hz, 135 x 216 mm. The pixel format is not named; `a8r8g8b8` is assumed. |
| Fixed reserved memory | TIMA 0xb8000000, Wi-Fi/BT 0xe9000000, ABOX 0xe9400000, modem 0xf5400000 (136 MB), CP logging 0xfdc00000, GNSS 0xffc00000, plus two small debug regions. All `no-map` in our tree for now. |
| Keys | `gpa1-5` Volume Up, `gpa1-6` Volume Down, `gpa1-7` Power (the same as the Galaxy A8) |
| Serial | the debug UART is `uart@13820000` (serial2), reachable only with Samsung's debug cable mode |

**B. Unlock the bootloader (needs the user's go-ahead: wipes the tablet, trips Knox for good)**

1. Developer options → OEM unlocking → on. Power off.
2. Hold Volume Up + Volume Down and plug in USB: Download mode warning. Long-press Volume Up: the unlock screen. Confirm. The tablet wipes and reboots.
3. Set up Android again with a network connection, then check that OEM unlocking still shows as unlocked. Some Samsung firmware keeps a "KG/RMM" lock for 7 days and refuses custom images until then.

**C. First boot, kernel only (needs the user's go-ahead for each flash)**

Built and checked in QEMU; not yet run on the tablet.

1. `make gta3xl-test` builds `out/gta3xl/tantraos-test-recovery.img` (14 MB) and `out/gta3xl/vbmeta-disabled.img` (sources in `test-boot/`):
   - The mainline 6.18 kernel from the shared fragments, `kernel.fragment` and `test-boot/test.fragment`, with the test `init` built in as the initramfs.
   - `test-boot/wrapper.S` sits where S-Boot expects the kernel. S-Boot builds its device tree from the `dt` and `dtbo` partitions for the 4.4 kernel; the wrapper replaces it with ours, so those partitions stay as they are and Android keeps booting. It switches the display controller to refresh the panel continuously (the register write uniLoader's gta3xl board does), paints a green band with the wrapper's load address in 32 squares (white 1, grey 0), copies the kernel to 0x90000000 and starts it.
   - Packed with `tools/bootimg.py pack --like` the stock recovery image, keeping its header fields and its recovery dtbo.
2. `make gta3xl-test-qemu` boots the same wrapper code and kernel in QEMU virt (with QEMU's device tree, display steps left out) and checks the device-tree handoff, the test init, the misc clearing and the power-key reboot: 12/12.
3. Flash to **recovery**, not boot, from Download mode (`adb reboot download`):
   `heimdall flash --RECOVERY out/gta3xl/tantraos-test-recovery.img --VBMETA out/gta3xl/vbmeta-disabled.img`
   Android stays bootable. Start our kernel with `adb reboot recovery`.
4. What the screen should show:
   - Green band only, nothing after it: the wrapper ran, the kernel did not reach its console. Note the squares (the load address).
   - Kernel messages, then the test report: memory (about 1.9 GB), the eMMC partitions by name, the `misc` check and the input devices. Key presses are listed as they happen.
   - Power reboots to Android; so does the init after 10 minutes. If `misc` asked for recovery, the test init clears that command first: it is the only write it makes.
5. Black screen, no band: S-Boot refused the image or the wrapper did not run. Hold Power (and Volume Down) to restart, or wait for the battery; Android is untouched. The way back from anything is the stock firmware (`dl/fw/`): flash the stock `recovery.img` and `vbmeta.img` with heimdall.

**D. Then, one at a time:** root filesystem on Samsung's `system` partition (erofs) and `/data` on `userdata` (F2FS), buttons, the 2 GB memory measurement with `tools/mem-budget.sh`, then display, touch and USB drivers.

## Storage on 32 GB

The first port keeps Samsung's partition table (rewriting it can brick the tablet) and uses existing partitions:

| TantraOS | Samsung partition |
|---|---|
| boot (kernel + device tree) | `recovery` while testing, then `boot` |
| rootfs (erofs, 69 MB today) | `system` |
| data (F2FS, rest of the disk) | `userdata` (about 25 GB) |
| A/B slots | later: second slot in `vendor`/`product` or a new table once the port is stable |

25 GB of data is enough for the 2 GB target. The plan's 64/128 GB sizes only change the data partition, so nothing else changes.

## Files

- `kernel.fragment`: SoC options for this tablet, merged after `kernel/config/*.fragment`.
- `dts/exynos7904-gta3xl.dts`: device tree, from the mainline Galaxy A8 board plus the stock firmware's values. Compiles against 6.18; not yet booted.
- `partitions.conf`: sizes, mapped onto Samsung's partitions as above.
- `test-boot/`: the first-boot test (step C): `wrapper.S`, `init.c`, `test.dts`, `test.fragment`, `build.sh`, `test-qemu.py`.
- Tools: `tools/samsung-fw.py` (read stock firmware), `tools/bootimg.py` (Android boot images, vbmeta).

## Risks

- Samsung's bootloader may leave the watchdog running; mainline has no Exynos 7885 watchdog node yet, so the tablet may reset after a fixed time. The first test will show it; the fix is a watchdog node or a `nowatchdog`-style workaround in the boot chain.
- The framebuffer address may differ between bootloader versions: always read it from the firmware actually on the tablet (0xec000000 for T515XXU8CWD2).
- Without USB, logs only come from the screen. A UART needs a USB-C breakout and Samsung's debug mode, so it is a later option.
