#!/bin/sh
# Renders genimage.cfg from partitions.conf and builds the disk image.
# BINARIES_DIR, TARGET_DIR, HOST_DIR come from Buildroot; $2 = board dir (set via BR2_ROOTFS_POST_SCRIPT_ARGS).
set -e
BOARD_DIR="$2"
. "$BOARD_DIR/partitions.conf"
CFG="$BINARIES_DIR/genimage.cfg"
sed -e "s/@BOOT_SIZE@/$BOOT_SIZE/" -e "s/@ROOTFS_SIZE@/$ROOTFS_SIZE/" \
    -e "s/@DATA_SEED_SIZE@/$DATA_SEED_SIZE/" "$BOARD_DIR/genimage.cfg.in" > "$CFG"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

# M3.2 dm-verity: the root partitions hold the erofs image followed by its hash
# tree (no verity superblock). The root hash, salt and sizes go to
# rootfs.verity and, as the kernel command line, to cmdline.txt in the boot
# partitions: the bootloader passes them with dm-mod.create=, and the kernel
# then refuses any block of the root that does not match.
V="$BINARIES_DIR/rootfs-verity.img"
cp "$BINARIES_DIR/rootfs.erofs" "$V"
data_bytes=$(stat -c %s "$V")
[ $((data_bytes % 4096)) -eq 0 ] || { echo "rootfs.erofs is not 4096-byte aligned" >&2; exit 1; }
data_blocks=$((data_bytes / 4096))
out=$("$HOST_DIR/sbin/veritysetup" format --no-superblock --data-block-size=4096 --hash-block-size=4096 \
	--hash-offset="$data_bytes" "$V" "$V")
root_hash=$(echo "$out" | awk -F':[ \t]*' '/^Root hash/ { print $2 }')
salt=$(echo "$out" | awk -F':[ \t]*' '/^Salt/ { print $2 }')
[ -n "$root_hash" ] && [ -n "$salt" ] || { echo "veritysetup failed: $out" >&2; exit 1; }
# dm table; @DEV@ is the slot's partition, filled in by the bootloader
table="0 $((data_blocks * 8)) verity 1 @DEV@ @DEV@ 4096 4096 $data_blocks $data_blocks sha256 $root_hash $salt 1 panic_on_corruption"
{
	echo "# dm-verity parameters of rootfs-verity.img (written by post-image.sh)"
	echo "ROOT_HASH=$root_hash"
	echo "SALT=$salt"
	echo "DATA_BLOCKS=$data_blocks"
	echo "VERITY_TABLE=\"$table\""
} > "$BINARIES_DIR/rootfs.verity"
# M6: U-Boot imports bootargs-<slot>.txt from the slot's boot partition
# (uboot-env.txt). Both files are in both boot partitions; each names its own
# root partition (rootfs_a = vda3, rootfs_b = vda4).
for slot in a b; do
	case $slot in a) dev=/dev/vda3;; b) dev=/dev/vda4;; esac
	t=$(echo "$table" | sed "s|@DEV@|$dev|g")
	printf 'bootargs=dm-mod.create="vroot,,,ro,%s" dm-mod.waitfor=%s root=/dev/dm-0 rootfstype=erofs ro console=ttyAMA0 slot=%s rauc.slot=%s\n' \
		"$t" "$dev" "$slot" "$slot" > "$BINARIES_DIR/bootargs-$slot.txt"
done
rm -f "$BINARIES_DIR/cmdline.txt"
echo "rootfs: $data_blocks blocks, verity root hash $root_hash"
"$HOST_DIR/bin/genimage" --rootpath "$TARGET_DIR" --tmppath "$TMP" \
    --inputpath "$BINARIES_DIR" --outputpath "$BINARIES_DIR" --config "$CFG"

# M6: the update bundle (RAUC, verity format): both partitions of a slot
# group, signed. update/update.txt describes it for tantraos-update; serve
# out/images/update over HTTP (make update-server) to update a running phone.
cfg() { sed -n "s/^$1=\"\(.*\)\"$/\1/p" "$BR2_CONFIG"; }
KEYS="$(cd "$BOARD_DIR/../../../update/keys" && pwd)"
cert=$(cfg BR2_PACKAGE_TANTRAOS_UPDATE_SIGNING_CERT); cert=${cert:-$KEYS/dev.cert.pem}
key=$(cfg BR2_PACKAGE_TANTRAOS_UPDATE_SIGNING_KEY); key=${key:-$KEYS/dev.key.pem}
keyring=$(cfg BR2_PACKAGE_TANTRAOS_UPDATE_KEYRING); keyring=${keyring:-$KEYS/dev.cert.pem}
version=$(sed -n 's/^IMAGE_VERSION=//p' "$TARGET_DIR/usr/lib/os-release")
[ -n "$version" ] || { echo "no IMAGE_VERSION in os-release" >&2; exit 1; }
B="$TMP/bundle"
mkdir -p "$B" "$BINARIES_DIR/update"
cp "$V" "$B/rootfs.img"
cp "$BINARIES_DIR/boot.vfat" "$B/boot.vfat"
printf '[update]\ncompatible=TantraOS qemu-arm64\nversion=%s\n\n[bundle]\nformat=verity\n\n[image.rootfs]\nfilename=rootfs.img\n\n[image.boot]\nfilename=boot.vfat\n' \
	"$version" > "$B/manifest.raucm"
bundle="tantraos-$version.raucb"
rm -f "$BINARIES_DIR"/update/*.raucb
"$HOST_DIR/bin/rauc" bundle --cert="$cert" --key="$key" --keyring="$keyring" "$B" "$BINARIES_DIR/update/$bundle"
printf 'version=%s\nbundle=%s\nsize=%s\n' "$version" "$bundle" "$(stat -c %s "$BINARIES_DIR/update/$bundle")" \
	> "$BINARIES_DIR/update/update.txt"
echo "update bundle: update/$bundle ($version)"
