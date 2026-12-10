#!/bin/sh
# Boot TantraOS in QEMU with phone-class constraints: 2 GB RAM, 4 cores, 64 or 128 GB disk.
# usage: tools/run-qemu.sh [64|128]
# env: RAM=2048 CPUS=4 GUI=1|sdl|gtk|shot  RUN_DIR=<dir> (default out/run-<N>g)  VNC=:0 (shot mode)
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
IMGDIR="$ROOT/out/images"
SIZE="${1:-64}"
RAM="${RAM:-2048}"
CPUS="${CPUS:-4}"
RUN="${RUN_DIR:-$ROOT/out/run-${SIZE}g}"
mkdir -p "$RUN"

command -v qemu-system-aarch64 >/dev/null || { echo "qemu-system-aarch64 not found. Install: sudo apt install qemu-system-arm qemu-system-gui" >&2; exit 1; }
[ -f "$IMGDIR/tantraos-disk.img" ] || { echo "build first: make build" >&2; exit 1; }
if [ ! -f "$RUN/disk.img" ]; then
	cp --sparse=always "$IMGDIR/tantraos-disk.img" "$RUN/disk.img"
	truncate -s "${SIZE}G" "$RUN/disk.img"   # sparse: no real 64/128 GB used on host
fi
export TANTRAOS_MISC="$RUN/misc.img"
# Stable machine-id for this disk (journald keys persistent logs by it). The root
# is read-only, so like a phone bootloader we pass it on the kernel command line.
[ -s "$RUN/machine-id" ] || od -An -N16 -tx1 /dev/urandom | tr -d ' \n' > "$RUN/machine-id"
MACHINE_ID="$(cat "$RUN/machine-id")"
if [ ! -f "$TANTRAOS_MISC" ]; then
	truncate -s 1M "$TANTRAOS_MISC"
	"$ROOT/update/tantraos-slot" init
fi

# Bootloader step: pick slot a/b (burns a try, rolls back if exhausted)
SLOT="$("$ROOT/update/tantraos-slot" select)"
case "$SLOT" in a) ROOTDEV=/dev/vda3;; b) ROOTDEV=/dev/vda4;; esac
# Verified root (M3.2): the slot's partition behind dm-verity, as a device
# bootloader would pass it from the boot partition's cmdline.txt.
ROOTARGS="root=$ROOTDEV rootfstype=erofs ro"
if [ -f "$IMGDIR/rootfs.verity" ]; then
	. "$IMGDIR/rootfs.verity"
	table=$(echo "$VERITY_TABLE" | sed "s|@DEV@|$ROOTDEV|g")
	ROOTARGS="dm-mod.create=\"vroot,,,ro,$table\" dm-mod.waitfor=$ROOTDEV root=/dev/dm-0 rootfstype=erofs ro"
fi
echo ">>> booting slot $SLOT ($ROOTDEV), ${RAM} MB RAM, ${SIZE} GB disk"

# GUI=1 (or sdl): window on your desktop. GUI=gtk: GTK window.
# GUI=shot: no window; serial on stdio, HMP monitor ($RUN/mon.sock) and QMP ($RUN/qmp.sock)
# for screenshots, taps and keys (tools/screenshot.py, tools/tap.py, tools/test-image.py).
# Set VNC=:0 to also watch it with a VNC viewer.
case "$GUI" in
	1|sdl) DISPLAY_ARGS="-device virtio-gpu-pci,xres=540,yres=1080 -device virtio-keyboard-pci -device virtio-tablet-pci -display sdl" ;;
	gtk)   DISPLAY_ARGS="-device virtio-gpu-pci,xres=540,yres=1080 -device virtio-keyboard-pci -device virtio-tablet-pci -display gtk" ;;
	shot) DISPLAY_ARGS="-device virtio-gpu-pci,xres=540,yres=1080 -device virtio-keyboard-pci -device virtio-tablet-pci -display none ${VNC:+-vnc $VNC} -serial stdio -monitor unix:$RUN/mon.sock,server,nowait -qmp unix:$RUN/qmp.sock,server,nowait" ;;
	*)    DISPLAY_ARGS="-nographic" ;;
esac

# Terminals inside snap apps (e.g. VS Code snap) leak the snap's GTK/GIO settings,
# which crash QEMU's window. Restore the host values.
if [ -n "$SNAP" ]; then
	[ -n "$XDG_DATA_DIRS_VSCODE_SNAP_ORIG" ] && export XDG_DATA_DIRS="$XDG_DATA_DIRS_VSCODE_SNAP_ORIG"
	[ -n "$XDG_CONFIG_DIRS_VSCODE_SNAP_ORIG" ] && export XDG_CONFIG_DIRS="$XDG_CONFIG_DIRS_VSCODE_SNAP_ORIG"
	unset GSETTINGS_SCHEMA_DIR GTK_PATH GTK_EXE_PREFIX GTK_IM_MODULE_FILE GIO_MODULE_DIR \
	      GDK_PIXBUF_MODULE_FILE GDK_PIXBUF_MODULEDIR LOCPATH GTK_MODULES
fi

exec qemu-system-aarch64 -M virt -cpu cortex-a72 -smp "$CPUS" -m "$RAM" \
	-kernel "$IMGDIR/Image" \
	-append "$ROOTARGS console=ttyAMA0 slot=$SLOT systemd.machine_id=$MACHINE_ID" \
	-drive file="$RUN/disk.img",if=none,format=raw,id=sys -device virtio-blk-pci,drive=sys \
	-drive file="$TANTRAOS_MISC",if=none,format=raw,id=misc -device virtio-blk-pci,drive=misc \
	-netdev user,id=n0 -device virtio-net-pci,netdev=n0,romfile= \
	$DISPLAY_ARGS
