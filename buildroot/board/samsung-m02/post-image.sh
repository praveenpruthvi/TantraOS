#!/bin/sh
# Galaxy M02 images (output/images/flash), for heimdall from Download mode:
#   boot.img     our kernel + initramfs (board/samsung-m02/initramfs/init) +
#                our mt6739 device tree, laid out like the stock boot image
#   super.img    1 MiB reserved, then rootfs_a (the ext4 root); slot b stays
#                empty until the first update
#   vbmeta.img   empty vbmeta with verification off
# /data (Android's userdata) is formatted by tantraos-data-setup on first
# boot. FLASHING.txt has the commands.
set -e
BOARD_DIR="$2"
OUT="$BINARIES_DIR/flash"
TOOLS="$BR2_EXTERNAL_TANTRAOS_PATH/../tools"
mkdir -p "$OUT"

# --- initramfs: busybox, dmsetup and the libraries they need, from the target
T="$BUILD_DIR/tantraos-m02-initramfs"
rm -rf "$T"
mkdir -p "$T/bin" "$T/sbin" "$T/lib" "$T/proc" "$T/sys" "$T/dev" "$T/tmp" "$T/newroot"
READELF="$HOST_DIR/bin/arm-buildroot-linux-gnueabihf-readelf"
add_libs() {
	for lib in $("$READELF" -d "$1" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'); do
		[ -e "$T/lib/$lib" ] && continue
		src=$(find "$TARGET_DIR/lib" "$TARGET_DIR/usr/lib" -maxdepth 1 -name "$lib" | head -n 1)
		[ -n "$src" ] || { echo "initramfs: $lib (for $1) not found" >&2; exit 1; }
		cp -L "$src" "$T/lib/$lib"
		add_libs "$T/lib/$lib"
	done
}
cp "$TARGET_DIR/bin/busybox" "$T/bin/"
cp "$TARGET_DIR/usr/sbin/dmsetup" "$T/sbin/" 2>/dev/null || cp "$TARGET_DIR/sbin/dmsetup" "$T/sbin/"
cp -L "$TARGET_DIR/lib/ld-linux-armhf.so.3" "$T/lib/"
add_libs "$T/bin/busybox"
add_libs "$T/sbin/dmsetup"
for a in sh mount umount mkdir echo ls grep sed tr head cat dd sync sleep setsid ln \
         switch_root find wc uname dmesg reboot ps; do
	ln -sf busybox "$T/bin/$a"
done
install -m 0755 "$BOARD_DIR/initramfs/init" "$T/init"
(cd "$T" && find . | cpio -o -H newc --owner=0:0 2>/dev/null) | gzip -9 > "$OUT/initramfs.cpio.gz"

# --- boot.img: the stock image's layout (header v2, page 2048, base
# 0x40000000; kernel +0x8000, tags and DTB +0x4000000, ramdisk +0x5000000;
# board SRPTL03A004, Android 11, patch level 2023-09, Samsung footer).
# bootopt=: LK starts the kernel in 32-bit mode.
# The device tree is Samsung's, from the stock boot.img (make m02-firmware):
# the one built from the released kernel source is not this phone's (it
# describes MediaTek's Trusty, not Samsung's TEEGRIS) and the kernel dies before
# its first message with it.
STOCK_DTB="$BR2_EXTERNAL_TANTRAOS_PATH/../dl/fw/m02-firmware/boot-dtb.img"
[ -f "$STOCK_DTB" ] || { echo "missing $STOCK_DTB: run make m02-firmware" >&2; exit 1; }
cp "$STOCK_DTB" "$OUT/dtb.img"
python3 "$TOOLS/bootimg.py" pack --header-version 2 --pagesize 2048 \
	--base 0x40000000 --kernel-offset 0x8000 --ramdisk-offset 0x05000000 \
	--tags-offset 0x04000000 --dtb-offset 0x04000000 \
	--board SRPTL03A004 --os-version 11.0.0 --os-patch-level 2023-09 --samsung-footer \
	--cmdline "bootopt=64S3,32S1,32S1 console=tty0" \
	--kernel "$BINARIES_DIR/zImage" --ramdisk "$OUT/initramfs.cpio.gz" --dtb "$OUT/dtb.img" \
	-o "$OUT/boot.img"
size=$(stat -c %s "$OUT/boot.img")
[ "$size" -le $((24 * 1024 * 1024)) ] || { echo "boot.img is $size bytes, the partition 24 MiB" >&2; exit 1; }

# --- super.img: reserved MiB, then slot a's root
root="$BINARIES_DIR/rootfs.ext4"
[ "$(stat -L -c %s "$root")" -le $((1024 * 1024 * 1024)) ] || { echo "rootfs over 1 GiB slot" >&2; exit 1; }
{ printf 'TantraOS super: rootfs_a at sector 2048, rootfs_b at sector 2099200, 1 GiB each\n'; } > "$OUT/super.img"
truncate -s 1M "$OUT/super.img"
cat "$root" >> "$OUT/super.img"

python3 "$TOOLS/bootimg.py" vbmeta-disabled -o "$OUT/vbmeta.img"

cat > "$OUT/FLASHING.txt" <<EOF
TantraOS for the Galaxy M02 (SM-M022G). Phone in Download mode
(Volume Up + Volume Down while plugging in USB), then:

  heimdall flash --vbmeta vbmeta.img --boot boot.img --super super.img

This replaces Android: /data (userdata) is formatted on the first boot.
Back to Android: flash the stock firmware (dl/fw/m02) with all of
BL, AP, CP and CSC (Odin, or heimdall with each partition).

$(cd "$OUT" && sha256sum boot.img super.img vbmeta.img)
EOF
ls -la "$OUT"
