# Device port template

Copy this directory to `device/<codename>/` and fill in:

1. `kernel.fragment`: SoC/board drivers (display, touch, modem, Wi-Fi, PMIC, GPU). Merged after `kernel/config/*.fragment`.
2. `dts/`: device tree (or use the vendor/mainline one); list it in the Buildroot defconfig.
3. `partitions.conf`: BOOT_SIZE / ROOTFS_SIZE / DATA_SEED_SIZE. Use the same A/B names: `boot_a/b`, `rootfs_a/b`, `data`.
4. Bootloader glue: read slot via `tantraos-slot select` semantics (see `update/tantraos-slot`); implement the same state block in U-Boot env, ABL/LK or a misc partition, and pass `root=` for the chosen slot.
5. A `buildroot/configs/tantraos_<codename>_defconfig` copying the QEMU one, swapping toolchain CPU, kernel tree/version, GPU stack (Mesa driver) and firmware blobs.
6. Fill the checklist in `docs/porting.md` and measure with `tools/mem-budget.sh`.
