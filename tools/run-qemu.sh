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
# The misc disk holds the A/B slot state, read and written by U-Boot at every
# boot (M6) and by tantraos-slot in Linux. Making it here is the factory step:
# fresh state, slot a, and this disk's machine-id (journald keys persistent
# logs by it; the root is read-only, so like a phone bootloader U-Boot passes
# it on the kernel command line).
if [ ! -f "$TANTRAOS_MISC" ]; then
	truncate -s 1M "$TANTRAOS_MISC"
	"$ROOT/update/tantraos-slot" init "$(od -An -N16 -tx1 /dev/urandom | tr -d ' \n')"
fi
# Run directories from before M6 kept the machine-id in a file
if [ -z "$("$ROOT/update/tantraos-slot" machine-id)" ]; then
	"$ROOT/update/tantraos-slot" machine-id "$(cat "$RUN/machine-id" 2>/dev/null || od -An -N16 -tx1 /dev/urandom | tr -d ' \n')"
fi
[ -f "$IMGDIR/u-boot.bin" ] || { echo "no u-boot.bin: rebuild (make build)" >&2; exit 1; }
SLOT="$("$ROOT/update/tantraos-slot" status | sed -n 's/^active=//p')"
echo ">>> U-Boot, slot $SLOT active, ${RAM} MB RAM, ${SIZE} GB disk"

# GUI=1 (or sdl): window on your desktop, at the screen's size. GUI=gtk: GTK window that
# scales the screen to fit (for desktops shorter than the phone screen).
# GUI=shot: no window; serial on stdio, HMP monitor ($RUN/mon.sock) and QMP ($RUN/qmp.sock)
# for screenshots, taps and keys (tools/screenshot.py, tools/tap.py, tools/test-image.py).
# Set VNC=:0 to also watch it with a VNC viewer.
case "$GUI" in
	1|sdl) DISPLAY_ARGS="-device virtio-gpu-pci,xres=540,yres=1080 -device virtio-keyboard-pci -device virtio-tablet-pci -display sdl" ;;
	gtk)   DISPLAY_ARGS="-device virtio-gpu-pci,xres=540,yres=1080 -device virtio-keyboard-pci -device virtio-tablet-pci -display gtk,zoom-to-fit=on" ;;
	shot) DISPLAY_ARGS="-device virtio-gpu-pci,xres=540,yres=1080 -device virtio-keyboard-pci -device virtio-tablet-pci -display none ${VNC:+-vnc $VNC} -serial stdio -monitor unix:$RUN/mon.sock,server,nowait -qmp unix:$RUN/qmp.sock,server,nowait" ;;
	*)    DISPLAY_ARGS="-nographic" ;;
esac
# Sound: Intel HD Audio with an output-only codec (the builder's QEMU 7.2 has no
# virtio-sound). A window plays through the desktop's default audio; GUI=shot
# records to $RUN/audio.wav (make test checks that Music played something).
case "$GUI" in
	1|sdl|gtk) AUDIO_ARGS="-device intel-hda -device hda-output" ;;
	shot) AUDIO_ARGS="-audiodev wav,id=snd0,path=$RUN/audio.wav -device intel-hda -device hda-output,audiodev=snd0" ;;
	*)    AUDIO_ARGS="-audiodev none,id=snd0 -device intel-hda -device hda-output,audiodev=snd0" ;;
esac

# Terminals inside snap apps (e.g. VS Code snap) leak the snap's GTK/GIO settings,
# which crash QEMU's window. Restore the host values.
if [ -n "$SNAP" ]; then
	[ -n "$XDG_DATA_DIRS_VSCODE_SNAP_ORIG" ] && export XDG_DATA_DIRS="$XDG_DATA_DIRS_VSCODE_SNAP_ORIG"
	[ -n "$XDG_CONFIG_DIRS_VSCODE_SNAP_ORIG" ] && export XDG_CONFIG_DIRS="$XDG_CONFIG_DIRS_VSCODE_SNAP_ORIG"
	unset GSETTINGS_SCHEMA_DIR GTK_PATH GTK_EXE_PREFIX GTK_IM_MODULE_FILE GIO_MODULE_DIR \
	      GDK_PIXBUF_MODULE_FILE GDK_PIXBUF_MODULEDIR LOCPATH GTK_MODULES
fi

# HOSTFWD: ports of this PC that lead into the guest, e.g. hostfwd=tcp:127.0.0.1:2222-:22
exec qemu-system-aarch64 -M virt -cpu cortex-a72 -smp "$CPUS" -m "$RAM" \
	-bios "$IMGDIR/u-boot.bin" \
	-drive file="$RUN/disk.img",if=none,format=raw,id=sys -device virtio-blk-pci,drive=sys \
	-drive file="$TANTRAOS_MISC",if=none,format=raw,id=misc -device virtio-blk-pci,drive=misc \
	-netdev "user,id=n0${HOSTFWD:+,$HOSTFWD}" -device virtio-net-pci,netdev=n0,romfile= \
	$DISPLAY_ARGS $AUDIO_ARGS
