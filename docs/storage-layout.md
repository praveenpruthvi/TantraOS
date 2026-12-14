# Storage layout (64 or 128 GB)

GPT on the main disk:

| # | Label | FS | Size | Notes |
|---|---|---|---|---|
| 1 | boot_a | vfat | 64M | kernel Image (+ dtb on real devices) |
| 2 | boot_b | vfat | 64M | |
| 3 | rootfs_a | erofs | 768M | read-only; erofs + dm-verity hash tree (M3.2) |
| 4 | rootfs_b | erofs | 768M | |
| 5 | data | F2FS | rest of disk | grown on first boot by `tantraos-data-setup`; `/data/user` and `/data/appdata` encrypted with fscrypt (M3.3) |

Inside `data`:

| Path | Owner | Encrypted | Holds |
|---|---|---|---|
| `/data/user` | user, 0700 | yes | the user's files (Documents, Downloads, Music, Pictures, Videos) |
| `/data/appdata/<app id>` | user, 0700 | yes | each app's own data, its `$HOME` in the sandbox |
| `/data/home` | user, 0700 | no | the session's own home (weston, home screen); usable before the first unlock |
| `/data/apps/share/applications` | root | no | installed apps' desktop files |
| `/data/system` | root | no | PIN hash, wrapped storage key, permission decisions |

Image is built small; `run-qemu.sh` extends it to 64/128 GB (sparse) and the first boot grows `data`, so 64 vs 128 GB needs no rebuild.

Slot state lives outside the main disk (QEMU: a 1 MB `misc` disk; devices: a misc partition). U-Boot reads it at every boot: an unconfirmed slot burns a try, and with none left U-Boot rolls back to the other slot. `tantraos-boot-ok.service` confirms a good boot (`tantraos-slot mark-ok`). RAUC writes the inactive slot group (boot + rootfs) and makes it active. See [updates.md](updates.md).
