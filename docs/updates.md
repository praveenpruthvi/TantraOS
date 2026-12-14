# Updates and A/B boot (M6)

TantraOS has two system slots. Each slot is a boot partition (kernel and boot
arguments) plus a root partition (erofs + dm-verity). The phone runs one slot
while an update is written to the other. A slot that never confirms a good
boot is given up after three tries, and the phone goes back to the slot it had.

```
 Settings > System update ──D-Bus──> tantraos-updated (root, on demand)
                                        │ runs /usr/libexec/tantraos-update
                                        │   check:   GET <URL>/update.txt
                                        │   install: GET bundle -> /data/updates, rauc install
                                        v
                                     RAUC ── writes boot_X + rootfs_X (the slot not running)
                                        │   checks the bundle signature (/etc/rauc/keyring.pem)
                                        v
                                     tantraos-slot set-primary X  (misc: active=X, tries_X=3, ok_X=0)
 reboot
 U-Boot: reads misc, burns a try (or rolls back), writes misc, loads boot_X/Image
         with bootargs-X.txt (dm-verity root hash, root=, slot=X), + machine_id
 Linux:  tantraos-boot-ok.service -> tantraos-slot mark-ok  (ok_X=1, tries_X=3)
```

## Slot state

One 512-byte text block on the misc device (QEMU: the second virtio disk,
`out/run-*/misc.img`; on a phone, a misc partition):

```
active=b
tries_a=3
tries_b=2
ok_a=1
ok_b=0
machine_id=...
rolled_back=a      (only after a fall back)
```

- **U-Boot** (`buildroot/board/qemu-arm64/uboot-env.txt`, its whole default environment) imports only these names. At each boot it picks `active`. If that slot is not confirmed (`ok=0`), it takes one try. With no tries left, it records `rolled_back` and switches to the other slot. It writes the block back, then boots. A slot whose kernel cannot be loaded is marked failed, and U-Boot resets.
- **Linux**: `tantraos-slot` (`update/tantraos-slot`) edits the same block. `mark-ok` confirms the booted slot (from `slot=` on the kernel command line). `set-active` / `set-primary` chooses the next slot with three tries. It is also RAUC's custom bootloader backend (`get-primary`, `set-primary`, `get-state`, `set-state`, `get-current`).
- A kernel panic reboots after 5 s (`CONFIG_PANIC_TIMEOUT=5`), so a root that fails dm-verity costs one try, not a hung phone.

`tools/run-qemu.sh` only makes the misc disk on first use (fresh state and the disk's machine-id), as a factory would. It no longer picks the slot. QEMU starts `out/images/u-boot.bin` with `-bios`.

## Bundles

`post-image.sh` builds `out/images/update/tantraos-<IMAGE_VERSION>.raucb`. It is a RAUC bundle in verity format holding `rootfs.img` (the root partition image with its hash tree) and `boot.vfat`, and it is signed. `update.txt` beside it holds `version=`, `bundle=` and `size=`. `IMAGE_VERSION` (`0.1.<UTC build time>`) is stamped into `/usr/lib/os-release` by `post-build.sh`. The update service offers any version that differs from the running one.

To update a running QEMU phone from your last build:

```
make update-server       # serves out/images/update on port 8000
```

Then open Settings > System update on the phone. QEMU's user network shows the host as `10.0.2.2`, which `/etc/tantraos/update.conf` points at. `/data/system/update.conf` overrides it (root only).

## Keys

| File | Used for |
|---|---|
| `update/keys/dev.key.pem`, `dev.cert.pem` | development builds: signs bundles; the certificate is the phone's keyring |

The development key is in the repository on purpose. Anyone can sign a bundle that a development build accepts. **Release builds must use their own keys**, kept outside the repository:

```
BR2_PACKAGE_TANTRAOS_UPDATE_KEYRING="/secure/tantraos-ca.cert.pem"         # on the phone
BR2_PACKAGE_TANTRAOS_UPDATE_SIGNING_CERT="/secure/tantraos-signing.cert.pem"
BR2_PACKAGE_TANTRAOS_UPDATE_SIGNING_KEY="/secure/tantraos-signing.key.pem"   # or a PKCS#11 URI
```

The keyring is part of the dm-verity-protected root, so an attacker with root on a running phone still cannot change which keys updates are checked against. They could install a bundle that was already signed, including an older one: there is no downgrade protection yet.

## Limits

- **Nothing signs what U-Boot boots.** The kernel and `bootargs-X.txt` (with the root hash) on the boot partition are trusted because they are there. Verified boot needs a signed FIT image checked by the device's U-Boot against a key in its own device tree; that belongs to the device port (M7). QEMU's U-Boot takes its device tree from QEMU.
- **No downgrade protection:** any correctly signed bundle installs, older ones included. A version check in `tantraos-update`, or RAUC's `min-version` in the manifest, would close that.
- **Whole-image downloads:** 64 MB per update. Adaptive or casync bundles are M6.8.
- **Plain HTTP:** the bundle signature protects the content, but anyone on the path can see which version the phone fetches, and can withhold updates.
- **The misc state is plain text, without a checksum.** A torn write could leave U-Boot without a valid state. It then falls back to slot a, which may not be the newest working slot.
- **Settings polls nothing in the background:** the phone checks only when System update is opened.
