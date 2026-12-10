# Storage layout (64 or 128 GB)

GPT on the main disk:

| # | Label | FS | Size | Notes |
|---|---|---|---|---|
| 1 | boot_a | vfat | 64M | kernel Image (+ dtb on real devices) |
| 2 | boot_b | vfat | 64M | |
| 3 | rootfs_a | erofs | 768M | read-only; erofs + dm-verity hash tree (M3.2) |
| 4 | rootfs_b | erofs | 768M | |
| 5 | data | F2FS | rest of disk | grown on first boot by `tantraos-data-setup`; fscrypt/dm-crypt planned |

Image is built small; `run-qemu.sh` extends it to 64/128 GB (sparse) and the first boot grows `data`, so 64 vs 128 GB needs no rebuild.

Slot state lives outside the main disk (QEMU: a 1 MB `misc` disk; devices: bootloader env). `update/tantraos-slot`: `select` burns a try and rolls back to the other slot when an unconfirmed slot has no tries left; `tantraos-boot-ok.service` confirms a good boot; OTA writes the inactive slot then runs `set-active`.
