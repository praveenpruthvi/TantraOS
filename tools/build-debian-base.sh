#!/bin/sh
# Build the Debian base system that developer mode runs (docs/PLAN.md, M10):
#
#   tools/build-debian-base.sh arm64 out/images/Image
#   tools/build-debian-base.sh armhf out-m02/images/zImage
#
# 1. fetches the packages from deb.debian.org with debootstrap, which checks
#    them against Debian's signed index (only when they are not in dl/debian);
# 2. unpacks them in the builder container (no network);
# 3. finishes the installation inside a small QEMU machine running KERNEL, as
#    this needs to run ARM programs.
#
# The result is dl/debian/tantraos-debian-ARCH.tar.xz.
set -e
ARCH=$1 KERNEL=$2 SUITE=trixie
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
W="$ROOT/dl/debian"
INCLUDE=systemd-sysv,dbus,openssh-server,sudo,ca-certificates,iproute2,libpam-systemd
IMAGE="${BUILDER:-tantraos-builder}"
case "$ARCH" in
	arm64) QEMU="qemu-system-aarch64 -M virt -cpu max,pauth-impdef=on" ;;
	armhf) QEMU="qemu-system-arm -M virt,highmem=off -cpu max" ;;
	*) echo "usage: $0 arm64|armhf KERNEL" >&2; exit 2 ;;
esac
[ -f "$KERNEL" ] || { echo "no kernel at '$KERNEL'" >&2; exit 2; }
KERNEL="$(realpath "$KERNEL")"
DEBS="$W/debs-$SUITE-$ARCH.tar"
B="$W/build-$ARCH"
mkdir -p "$W" "$B"

# --- 1. fetch ---------------------------------------------------------------
fetch_tool() { # file sha256 folder
	[ -f "$W/$1" ] || wget -q -O "$W/$1" "https://deb.debian.org/debian/pool/main/d/${1%%_*}/$1"
	echo "$2  $W/$1" | sha256sum -c --quiet
	[ -d "$W/$3" ] || dpkg-deb -x "$W/$1" "$W/$3"
}
fetch_tool debootstrap_1.0.141_all.deb 8c02cb8ad712eb67afb0d23fab175c562804cc97eda70b70cb0f3bc2a21732d7 debootstrap
fetch_tool debian-archive-keyring_2025.1_all.deb 9ea7778e443144ca490668737a8ab22dd3e748bb99e805e22ec055abeb3c7fac keyring
if [ ! -f "$DEBS" ]; then
	DEBOOTSTRAP_DIR="$W/debootstrap/usr/share/debootstrap" unshare -r \
		sh "$W/debootstrap/usr/sbin/debootstrap" --arch="$ARCH" --variant=minbase \
		--keyring="$W/keyring/usr/share/keyrings/debian-archive-keyring.gpg" \
		--include="$INCLUDE" --make-tarball="$DEBS.part" "$SUITE" "$B/fetch" https://deb.debian.org/debian
	mv "$DEBS.part" "$DEBS"
fi

# --- 2. unpack ---------------------------------------------------------------
# root in the container, so files keep their owners; it only sees dl/debian and
# the script for the second stage (read-only) and the build folder.
docker run --rm --network none --memory=4g --memory-swap=4g --cpus=4 --cpu-shares=256 -u 0:0 \
	-v "$W:/w:ro" -v "$ROOT/tools/debian-base:/scripts:ro" -v "$B:/b" "$IMAGE" sh -ec "
	export DEBOOTSTRAP_DIR=/w/debootstrap/usr/share/debootstrap
	sh /w/debootstrap/usr/sbin/debootstrap --foreign --arch=$ARCH --variant=minbase \
		--keyring=/w/keyring/usr/share/keyrings/debian-archive-keyring.gpg --include=$INCLUDE \
		--unpack-tarball=/w/debs-$SUITE-$ARCH.tar $SUITE /t https://deb.debian.org/debian >/b/stage1.log 2>&1 ||
		{ tail -n 20 /b/stage1.log; exit 1; }
	# in Docker, debootstrap makes /proc a link to itself: a plain folder instead
	[ ! -L /t/proc ] || rm /t/proc; mkdir -p /t/proc
	install -m 755 /scripts/second-stage.sh /t/tantraos-second-stage
	rm -f /b/root.img /b/out.img
	truncate -s 2G /b/root.img /b/out.img
	mke2fs -q -t ext4 -O ^has_journal,^metadata_csum -d /t /b/root.img
	chown $(id -u):$(id -g) /b/*"

# --- 3. finish in QEMU ------------------------------------------------------------
echo "second stage in QEMU (log: $B/stage2.log)"
nice -n 10 timeout "${LIMIT:-3600}" $QEMU -smp 2 -m 2048 -nographic -no-reboot -kernel "$KERNEL" \
	-append "console=ttyAMA0 root=/dev/vda rw init=/tantraos-second-stage quiet panic=1" \
	-drive file="$B/root.img",if=none,format=raw,cache=unsafe,id=r -device virtio-blk-pci,drive=r,addr=5 \
	-drive file="$B/out.img",if=none,format=raw,cache=unsafe,id=o -device virtio-blk-pci,drive=o,addr=6 \
	-nic none -device virtio-rng-pci </dev/null >"$B/stage2.log" 2>&1 || true
size=$(tr -d '\r' <"$B/stage2.log" | sed -n 's/^TANTRAOS-DEBIAN-OK \([0-9]*\)$/\1/p')
[ -n "$size" ] || { tail -n 30 "$B/stage2.log"; echo "the second stage failed" >&2; exit 1; }
head -c "$size" "$B/out.img" | xz -T4 -6 >"$W/tantraos-debian-$ARCH.tar.xz.part"
mv "$W/tantraos-debian-$ARCH.tar.xz.part" "$W/tantraos-debian-$ARCH.tar.xz"
rm -f "$B/root.img" "$B/out.img"
ls -l "$W/tantraos-debian-$ARCH.tar.xz"
