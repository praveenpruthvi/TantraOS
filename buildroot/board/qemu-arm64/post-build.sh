#!/bin/sh
# Runs on the target rootfs before it is packed. $1 = TARGET_DIR
set -e
TARGET_DIR="$1"
# Read-only root: state lives on /data. Make /etc/machine-id volatile-friendly.
mkdir -p "$TARGET_DIR/data" "$TARGET_DIR/boot"
cat > "$TARGET_DIR/etc/fstab" <<'EOF'
# <dev>                      <mnt>   <type> <opts>                         <dump> <pass>
/dev/disk/by-partlabel/data  /data   f2fs   noatime,compress_algorithm=zstd,nofail 0 0
tmpfs                        /tmp    tmpfs  mode=1777,size=128M            0 0
tmpfs                        /var    tmpfs  mode=0755,size=64M             0 0
EOF
