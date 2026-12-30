#!/bin/sh
# Take the Galaxy M02's connectivity firmware (Wi-Fi), speaker
# amplifier files (AW8896) and device tree from the stock firmware
# the user downloaded (dl/fw/m02/AP_*.tar.md5), into dl/fw/m02-firmware/,
# which the tantraos-m02-wmt package installs into the image, and the video
# decoder's and graphics chip's libraries into dl/fw/m02-hybris/, for the tantraos-vdec and tantraos-gpu packages. These are
# MediaTek's, Awinic's, Samsung's and Android's binaries: they stay out of git, like the stock firmware itself.
# Runs in the build container (`make m02-firmware`): needs lz4 and debugfs,
# which Buildroot builds as host tools.
#
#   AP tar -> super.img.lz4 -> super (sparse) -> vendor (ext4) -> /firmware/*, /lib/*
#                                             -> system (ext4) -> /system/lib/*
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
AP="$(ls "$ROOT"/dl/fw/m02/AP_M022G*.tar.md5 2>/dev/null | head -1)"
WORK="$ROOT/dl/fw/m02-super"
OUT="$ROOT/dl/fw/m02-firmware"
tool() {
	for d in "$ROOT/out-m02phone/host/bin" "$ROOT/out-m02phone/host/sbin" \
		"$ROOT/out/host/bin" "$ROOT/out/host/sbin" /usr/sbin /usr/bin; do
		[ -x "$d/$1" ] && { echo "$d/$1"; return; }
	done
	echo "missing tool: $1 (build an image first)" >&2; exit 1
}
[ -n "$AP" ] || { echo "no stock AP_M022G*.tar.md5 in dl/fw/m02 (see device/samsung-m02/README.md, step B)" >&2; exit 1; }
LZ4="$(tool lz4)"; DEBUGFS="$(tool debugfs)"
mkdir -p "$WORK" "$OUT"
if [ ! -f "$WORK/vendor.img" ] || [ ! -f "$WORK/system.img" ]; then
	echo ">>> unpacking super from $(basename "$AP") (about 3.7 GB, a few minutes)"
	tar xOf "$AP" super.img.lz4 | "$LZ4" -d -q > "$WORK/super.sparse"
	python3 "$ROOT/tools/android-super.py" extract "$WORK/super.sparse" "$WORK" vendor system
	rm -f "$WORK/super.sparse"
fi
# Firmware for build M022GXXS4BWI2. A different build would have different
# files: check them before changing these sums.
while read -r sum f; do
	"$DEBUGFS" -R "dump /firmware/$f $OUT/$f" "$WORK/vendor.img" 2>/dev/null
	echo "$sum  $OUT/$f" | sha256sum -c --quiet || { echo "$f: unexpected contents" >&2; exit 1; }
done <<'EOF'
ab42f5f3615333d4b8feb5fb7f761ebd6e9cd8f6af1821fe12e21d64811a19dc WIFI_RAM_CODE_6755
e4a817739196d9948092a634ea020c9dfef1bacccb4bb7dc2496adc262bd5d12 ROMv2_lm_patch_1_0_hdr.bin
f13aabffde33ac93f2b15574ddcbb69970d3c287fd6ca26d81d901ace8c6c6c7 ROMv2_lm_patch_1_1_hdr.bin
fa55ae02db7413703c9f97f076a04d09752edbd8a60f84f1a3577c9941f2f59e WMT_SOC.cfg
4e39ca4ebec09926468890b59b2572d1c8483f49d669ebedab0f4c3f2a86f65b WIFI
4b1028062e3d858aff79b00f8e0dd01a1a636040781bd22462ceac462edf5d6a aw8896_reg.bin
91c19687543fb999bbbdd233e30e0af841538b26c0fc1ecd8f8d18b5dde504d2 aw8896_fw_e.bin
dcbaede6dcf43d48eecf32e58767aca789921449ff4835589de0aa2017826728 aw8896_cfg.bin
EOF
# The libraries of the hardware video decoder (userspace/vdec) and of the graphics
# chip (userspace/gpu). Android's libc, libm
# and libdl are in an APEX package; the copies it starts with are plain files.
HYB="$ROOT/dl/fw/m02-hybris"
mkdir -p "$HYB/vendor/lib/egl" "$HYB/vendor/lib/hw" "$HYB/vendor/etc" "$HYB/vendor/firmware" "$HYB/system/lib"
cat "$ROOT/userspace/vdec/firmware.sha256" "$ROOT/userspace/gpu/firmware.sha256" > "$HYB/firmware.sha256"
while read -r _ f; do
	case "$f" in
		vendor/*) img=vendor; from="${f#vendor}";;
		system/lib/libc.so | system/lib/libm.so | system/lib/libdl.so | system/lib/libdl_android.so)
			img=system; from="/system/lib/bootstrap/${f##*/}";;
		*) img=system; from="/$f";;
	esac
	"$DEBUGFS" -R "dump $from $HYB/$f" "$WORK/$img.img" 2>/dev/null
done < "$HYB/firmware.sha256"
(cd "$HYB" && sha256sum -c --quiet firmware.sha256) ||
	{ echo "$HYB: unexpected contents" >&2; exit 1; }
# The device tree, from the stock boot.img: Samsung builds it from sources that
# are not in the kernel release (TEEGRIS, the modem, the PMIC as this phone has
# them). The one built from the released source describes MediaTek's Trusty
# instead, and the phone dies before the kernel's first message with it (D2,
# 2026-12-25). post-image.sh packs this one into boot.img.
tar xOf "$AP" boot.img.lz4 | "$LZ4" -d -q > "$WORK/boot.img"
python3 "$ROOT/tools/bootimg.py" unpack "$WORK/boot.img" "$WORK/boot-unpacked" >/dev/null
cp "$WORK/boot-unpacked/dtb" "$OUT/boot-dtb.img"
echo "9b6c8fc2981ce24acba845f88852a49f6db9b1aaff99322fc91cc357e04b0b0c  $OUT/boot-dtb.img" | sha256sum -c --quiet ||
	{ echo "boot-dtb.img: unexpected contents" >&2; exit 1; }
echo ">>> firmware and device tree in $OUT:"
ls -l "$OUT"
