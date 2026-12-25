#!/bin/sh
# Build the first-boot test images for the Galaxy M02 (inside the build
# container, after make m02-build and make m02-phone-kernel):
#   out-m02/flash/boot-test.img    our kernel + test initramfs, stock layout
#   out-m02/flash/boot-stockkernel-test.img   Samsung's kernel + the same initramfs
#   out-m02/flash/vbmeta-disabled.img
# The header fields, command line and device tree come from the stock
# boot.img (make fw-inspect ... FW_OUT=out-m02/fw).
set -e
cd /work
STOCK=out-m02/fw/boot.img
[ -f $STOCK ] || { echo "missing $STOCK: run make fw-inspect with FW_OUT=out-m02/fw" >&2; exit 1; }
T=out-m02/test-initramfs
rm -rf $T && mkdir -p $T/bin $T/lib $T/proc $T/sys $T/dev $T/tmp
cp out-m02/target/bin/busybox $T/bin/
for l in ld-linux-armhf.so.3 libc.so.6 libresolv.so.2; do
	cp -L out-m02/target/lib/$l $T/lib/
done
cp device/samsung-m02/test-boot/init $T/init
# busybox applets the init uses, as links
for a in sh mount mkdir echo ls grep tr head wc cut basename setsid sleep uname cat dmesg ps ln cp dd sync reboot stty tail less mknod chmod blkid ip ifconfig; do
	ln -sf busybox $T/bin/$a
done
mkdir -p out-m02/flash
(cd $T && find . | cpio -o -H newc --owner=0:0 2>/dev/null) | gzip -9 > out-m02/flash/test-initramfs.cpio.gz
python3 tools/bootimg.py unpack $STOCK out-m02/fw/boot-unpacked >/dev/null
python3 tools/bootimg.py pack --like $STOCK \
	--kernel out-m02/kphone/arch/arm/boot/zImage \
	--ramdisk out-m02/flash/test-initramfs.cpio.gz \
	--dtb out-m02/fw/boot-unpacked/dtb \
	-o out-m02/flash/boot-test.img
# The same initramfs with Samsung's kernel: reads what a failed boot of ours
# left in RAM (pstore), collected with device/samsung-m02/collect-usb-report.py
python3 tools/bootimg.py pack --like $STOCK \
	--kernel out-m02/fw/boot-unpacked/kernel \
	--ramdisk out-m02/flash/test-initramfs.cpio.gz \
	--dtb out-m02/fw/boot-unpacked/dtb \
	-o out-m02/flash/boot-stockkernel-test.img
python3 tools/bootimg.py vbmeta-disabled -o out-m02/flash/vbmeta-disabled.img
python3 tools/bootimg.py info out-m02/flash/boot-test.img
