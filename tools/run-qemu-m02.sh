#!/bin/sh
# Boot the QEMU stand-in for the Galaxy M02 (32-bit ARM, Samsung's Linux 4.14
# tree, out-m02/images). Same controls as run-qemu.sh: GUI=1|gtk|shot,
# RAM=2048, CPUS=4, RUN_DIR=<dir> (default out-m02/run). For kernel tests:
# KERNEL=<zImage>, APPEND=<more kernel arguments>, GPU=<QEMU display device>
# (default virtio-gpu-pci; e.g. bochs-display,xres=720,yres=1600 for an
# fbdev-style screen).
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
IMGDIR="$ROOT/out-m02/images"
RAM="${RAM:-2048}"
CPUS="${CPUS:-4}"
RUN="${RUN_DIR:-$ROOT/out-m02/run}"
mkdir -p "$RUN"
KERNEL="${KERNEL:-$IMGDIR/zImage}"
GPU="${GPU:-virtio-gpu-pci,xres=540,yres=1080}"
[ -f "$IMGDIR/tantraos-disk.img" ] || { echo "build first: make m02-build" >&2; exit 1; }
if [ ! -f "$RUN/disk.img" ]; then
	cp --sparse=always "$IMGDIR/tantraos-disk.img" "$RUN/disk.img"
	truncate -s 32G "$RUN/disk.img"   # the M02 has 32 GB
fi
[ -s "$RUN/machine-id" ] || od -An -N16 -tx1 /dev/urandom | tr -d ' \n' > "$RUN/machine-id"
case "$GUI" in
	1|sdl) DISPLAY_ARGS="-device $GPU -device virtio-keyboard-pci -device virtio-tablet-pci -display sdl" ;;
	gtk)   DISPLAY_ARGS="-device $GPU -device virtio-keyboard-pci -device virtio-tablet-pci -display gtk,zoom-to-fit=on" ;;
	shot)  DISPLAY_ARGS="-device $GPU -device virtio-keyboard-pci -device virtio-tablet-pci -display none ${VNC:+-vnc $VNC} -serial stdio -monitor unix:$RUN/mon.sock,server,nowait -qmp unix:$RUN/qmp.sock,server,nowait" ;;
	*)     DISPLAY_ARGS="-nographic" ;;
esac
echo ">>> M02 stand-in: Linux 4.14 (32-bit), ${RAM} MB RAM"
# -cpu max: an ARMv8 CPU in 32-bit mode, like the MT6739 running a 32-bit
# kernel (the userspace uses ARMv8 32-bit instructions). highmem=off keeps
# the PCI config window below 4 GB, where a 32-bit kernel can map it.
# virtio-rng stands in for the phone's hardware RNG: 4.14 has no jitter
# entropy, and without it the random pool can take minutes to fill.
exec qemu-system-arm -M virt,highmem=off -cpu max -smp "$CPUS" -m "$RAM" \
	-kernel "$KERNEL" \
	-append "root=/dev/vda3 rootfstype=ext4 ro console=ttyAMA0 slot=a systemd.machine_id=$(cat "$RUN/machine-id") $APPEND" \
	-drive file="$RUN/disk.img",if=none,format=raw,id=sys -device virtio-blk-pci,drive=sys \
	-netdev user,id=n0 -device virtio-net-pci,netdev=n0,romfile= \
	-device virtio-rng-pci \
	$DISPLAY_ARGS
