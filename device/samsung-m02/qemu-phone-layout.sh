#!/bin/sh
# Boot the Galaxy M02 phone image's boot path in QEMU: the QEMU stand-in's
# kernel (out-m02, virt devices) with the phone's initramfs and a disk laid
# out like the phone's eMMC (GPT partitions named metadata, super and
# userdata), super holding the phone's super.img. Tests the slot choice, the
# device-mapper root, the hand-over to systemd and the /data setup; not the
# phone's drivers. GUI=gtk scales the screen to fit the window. Suspend is off here, as in every QEMU image (QEMU's
# keyboard and mouse cannot wake it). Controls as run-qemu-m02.sh: GUI=shot|1|gtk, RUN_DIR=, APPEND= (more kernel arguments, e.g. androidboot.mode=charger).
#   device/samsung-m02/qemu-phone-layout.sh          (after make m02-build
#                                                     and make m02-phone-build)
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
# M02_BUILDS: the folder holding out-m02 and out-m02phone (default: this tree)
BUILDS="${M02_BUILDS:-$ROOT}"
OUT="$BUILDS/out-m02phone"
FLASH="$OUT/images/flash"
KERNEL="$BUILDS/out-m02/images/zImage"
RUN="${RUN_DIR:-$OUT/qemu}"
mkdir -p "$RUN"
for f in "$FLASH/super.img" "$FLASH/initramfs.cpio.gz" "$KERNEL"; do
	[ -f "$f" ] || { echo "missing $f" >&2; exit 1; }
done
if [ ! -f "$RUN/disk.img" ]; then
	# 32 MiB metadata, 3880 MiB super (as on the phone), 4 GiB userdata
	truncate -s 8G "$RUN/disk.img"
	printf 'label: gpt\nstart=2048, size=32MiB, name=metadata\nsize=3880MiB, name=super\nsize=4GiB, name=userdata\n' |
		sfdisk -q "$RUN/disk.img"
	start=$(sfdisk -d "$RUN/disk.img" | sed -n 's/.*start= *\([0-9]*\).*name="super".*/\1/p')
	dd if="$FLASH/super.img" of="$RUN/disk.img" bs=512 seek="$start" conv=notrunc,sparse status=none
fi
case "$GUI" in
	1|sdl) D="-device virtio-gpu-pci,xres=720,yres=1600 -device virtio-keyboard-pci -device virtio-tablet-pci -display sdl" ;;
	gtk)   D="-device virtio-gpu-pci,xres=720,yres=1600 -device virtio-keyboard-pci -device virtio-tablet-pci -display gtk,zoom-to-fit=on" ;;
	shot)  D="-device virtio-gpu-pci,xres=720,yres=1600 -device virtio-keyboard-pci -device virtio-tablet-pci -display none -serial stdio -monitor unix:$RUN/mon.sock,server,nowait -qmp unix:$RUN/qmp.sock,server,nowait" ;;
	*)     D="-nographic" ;;
esac
exec qemu-system-arm -M virt,highmem=off -cpu max -smp "${CPUS:-4}" -m "${RAM:-2048}" \
	-kernel "$KERNEL" -initrd "$FLASH/initramfs.cpio.gz" \
	-append "console=ttyAMA0 systemd.setenv=TANTRAOS_POWERD_SUSPEND=no ${APPEND:-}" \
	-drive file="$RUN/disk.img",if=none,format=raw,id=sys -device virtio-blk-pci,drive=sys \
	-netdev "user,id=n0${HOSTFWD:+,$HOSTFWD}" -device virtio-net-pci,netdev=n0,romfile= \
	-device virtio-rng-pci $D
