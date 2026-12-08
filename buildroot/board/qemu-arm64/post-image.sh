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
"$HOST_DIR/bin/genimage" --rootpath "$TARGET_DIR" --tmppath "$TMP" \
    --inputpath "$BINARIES_DIR" --outputpath "$BINARIES_DIR" --config "$CFG"
