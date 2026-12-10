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
printf 'dm-mod.create="vroot,,,ro,%s" root=/dev/dm-0 rootfstype=erofs ro\n' "$table" > "$BINARIES_DIR/cmdline.txt"
echo "rootfs: $data_blocks blocks, verity root hash $root_hash"
"$HOST_DIR/bin/genimage" --rootpath "$TARGET_DIR" --tmppath "$TMP" \
    --inputpath "$BINARIES_DIR" --outputpath "$BINARIES_DIR" --config "$CFG"
