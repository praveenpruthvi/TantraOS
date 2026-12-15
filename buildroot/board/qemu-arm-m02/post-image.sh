#!/bin/sh
# Disk image for the QEMU stand-in of the Galaxy M02 (tools/run-qemu-m02.sh).
set -e
BOARD_DIR="$2"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
"$HOST_DIR/bin/genimage" --rootpath "$TARGET_DIR" --tmppath "$TMP" \
    --inputpath "$BINARIES_DIR" --outputpath "$BINARIES_DIR" --config "$BOARD_DIR/genimage.cfg"
