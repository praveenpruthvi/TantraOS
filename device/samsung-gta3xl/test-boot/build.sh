#!/bin/sh
# Build the SM-T515 first-boot test image. Runs in the build container
# (make gta3xl-test), after `make build` (toolchain) and `make fw-inspect`
# (stock recovery image).
#
# Output in out/gta3xl/:
#   tantraos-test-recovery.img  boot image for the recovery partition: the
#                               S-Boot wrapper + mainline kernel + our device
#                               tree, packed like the stock recovery image
#   vbmeta-disabled.img         vbmeta with verification off
#   wrapper-virt.bin            the same wrapper and kernel for QEMU virt
#                               (test-qemu.py)
set -e
KVER=6.18.67
W=/work
O=$W/out/gta3xl
DEV=$W/device/samsung-gta3xl
T=$DEV/test-boot
CROSS=$W/out/host/bin/aarch64-buildroot-linux-gnu-
SRC=$O/linux-$KVER
KB=$O/kbuild
STOCK=$W/out/fw-gta3xl/recovery.img

[ -x ${CROSS}gcc ] || { echo "no toolchain: run make build first" >&2; exit 1; }
[ -f $STOCK ] || { echo "no stock recovery image: run make fw-inspect first" >&2; exit 1; }
mkdir -p $O $KB
if [ ! -d $SRC ]; then
	echo ">>> unpacking linux-$KVER"
	tar -C $O -xf $W/dl/pkg/linux/linux-$KVER.tar.xz
fi

echo ">>> test init and initramfs"
${CROSS}gcc -static -Os -Wall -Wextra -o $O/init $T/init.c
${CROSS}strip $O/init
cat > $O/initramfs.list <<EOF
dir /dev 0755 0 0
nod /dev/console 0600 0 0 c 5 1
dir /proc 0755 0 0
dir /sys 0755 0 0
file /init $O/init 0755 0 0
EOF
echo "CONFIG_INITRAMFS_SOURCE=\"$O/initramfs.list\"" > $O/initramfs.fragment

echo ">>> kernel config"
FRAGS="$W/kernel/config/base.fragment $W/kernel/config/mobile.fragment $W/kernel/config/lowmem.fragment
       $DEV/kernel.fragment $T/test.fragment $O/initramfs.fragment"
(cd $SRC && ARCH=arm64 scripts/kconfig/merge_config.sh -m -O $KB $W/kernel/config/tantraos_base_defconfig $FRAGS >/dev/null)
make -s -C $SRC O=$KB ARCH=arm64 CROSS_COMPILE=$CROSS olddefconfig
python3 $W/tools/check-kernel-config.py $KB/.config $FRAGS

echo ">>> kernel"
make -s -C $SRC O=$KB ARCH=arm64 CROSS_COMPILE=$CROSS -j"$(nproc)" Image
cp $KB/arch/arm64/boot/Image $O/Image

echo ">>> device tree"
cpp -nostdinc -undef -x assembler-with-cpp -I $DEV/dts -I $SRC/arch/arm64/boot/dts/exynos \
	-I $SRC/include -I $SRC/scripts/dtc/include-prefixes $T/test.dts > $O/gta3xl.dts.pre
$W/out/host/bin/dtc -q -I dts -O dtb -o $O/gta3xl.dtb $O/gta3xl.dts.pre

wrap() {	# wrap <dtb> <output> [cpp flags]
	${CROSS}gcc -c -o $O/wrapper.o -DDTB_FILE="\"$1\"" -DIMAGE_FILE="\"$O/Image\"" $3 $T/wrapper.S
	${CROSS}ld -Ttext=0 -o $O/wrapper.elf $O/wrapper.o
	${CROSS}objcopy -O binary $O/wrapper.elf $2
}

echo ">>> S-Boot wrapper"
wrap $O/gta3xl.dtb $O/sboot-wrapped

echo ">>> QEMU virt variant"
qemu-system-aarch64 -M virt,dumpdtb=$O/virt.dtb -cpu cortex-a72 -smp 4 -m 3G -nic none -display none
$W/out/host/bin/dtc -q -I dtb -O dts $O/virt.dtb > $O/virt.dts
printf '/ { chosen { bootargs = "console=ttyAMA0 loglevel=7 rdinit=/init"; }; };\n' >> $O/virt.dts
$W/out/host/bin/dtc -q -I dts -O dtb -o $O/virt-test.dtb $O/virt.dts
wrap $O/virt-test.dtb $O/wrapper-virt.bin -DNO_DISPLAY

echo ">>> boot images"
rm -rf $O/stock-recovery
python3 $W/tools/bootimg.py unpack $STOCK $O/stock-recovery >/dev/null
python3 $W/tools/bootimg.py pack --like $STOCK --kernel $O/sboot-wrapped \
	--dtbo $O/stock-recovery/dtbo -o $O/tantraos-test-recovery.img
python3 $W/tools/bootimg.py vbmeta-disabled -o $O/vbmeta-disabled.img
size=$(stat -c %s $O/tantraos-test-recovery.img)
part=$(stat -c %s $STOCK)
[ "$size" -le "$part" ] || { echo "image ($size) larger than the stock recovery image ($part)" >&2; exit 1; }
echo ">>> done: $(du -h $O/tantraos-test-recovery.img | cut -f1) recovery image (partition image is $((part / 1048576)) MB)"
