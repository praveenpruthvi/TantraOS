#!/bin/sh
# Runs on the target rootfs before it is packed. $1 = TARGET_DIR
set -e
TARGET_DIR="$1"
mkdir -p "$TARGET_DIR/data" "$TARGET_DIR/boot"

# Read-only root. /var is a tmpfs; /var/log and /var/lib are bind-mounted from
# /data/system so logs and service state survive reboots (PLAN.md M4.4).
# x-systemd.before=local-fs.target: mounted before normal services start, while
# nofail keeps the phone booting if /data is damaged.
cat > "$TARGET_DIR/etc/fstab" <<'EOF'
# <dev>                      <mnt>      <type> <opts>                                                   <dump> <pass>
/dev/disk/by-partlabel/data  /data      f2fs   noatime,compress_algorithm=zstd,nofail,x-systemd.before=local-fs.target 0 0
tmpfs                        /tmp       tmpfs  mode=1777,size=128M                                      0 0
tmpfs                        /var       tmpfs  mode=0755,size=64M                                       0 0
/data/system/log             /var/log   none   bind,nofail,x-systemd.requires=tantraos-state.service,x-systemd.before=local-fs.target 0 0
/data/system/lib             /var/lib   none   bind,nofail,x-systemd.requires=tantraos-state.service,x-systemd.before=local-fs.target 0 0
EOF

# Logs: persistent on /data, capped so they cannot eat a small phone's storage
mkdir -p "$TARGET_DIR/etc/systemd/journald.conf.d"
cat > "$TARGET_DIR/etc/systemd/journald.conf.d/10-tantraos.conf" <<'EOF'
[Journal]
Storage=persistent
SystemMaxUse=32M
RuntimeMaxUse=16M
EOF

# The time zone is the user's (Settings > Date and time): tantraos-settingsd
# keeps this link's target. Until it runs, the clock shows UTC.
ln -sfn /run/tantraos-time/localtime "$TARGET_DIR/etc/localtime"
rm -f "$TARGET_DIR/etc/timezone"
mkdir -p "$TARGET_DIR/usr/lib/systemd/system/systemd-timedated.service.d"
cat > "$TARGET_DIR/usr/lib/systemd/system/systemd-timedated.service.d/tantraos.conf" <<'EOF'
[Service]
Environment=SYSTEMD_ETC_LOCALTIME=/run/tantraos-time/localtime
EOF

# Boot time: no LVM volumes on TantraOS (lvm2 comes in as a cryptsetup dependency)
mkdir -p "$TARGET_DIR/etc/systemd/system"
for u in lvm2-monitor.service lvm-devices-import.service lvm-devices-import.path lvm2-lvmpolld.socket; do
	ln -sf /dev/null "$TARGET_DIR/etc/systemd/system/$u"
done

# Name the OS (Settings > About phone, /etc/os-release). BUILD_ID is the
# git commit of this tree, "-dirty" if it had uncommitted changes.
# IMAGE_VERSION names this build for updates (M6): the update service offers a
# bundle whose version differs from it.
build=$(git -C "$2" describe --always --dirty 2>/dev/null || echo unknown)
image_version="0.1.$(date -u +%Y%m%d%H%M)"
cat > "$TARGET_DIR/usr/lib/os-release" <<EOF2
NAME=TantraOS
ID=tantraos
VERSION_ID=0.1
VERSION="0.1"
PRETTY_NAME="TantraOS 0.1"
BUILD_ID=$build
IMAGE_ID=tantraos-qemu-arm64
IMAGE_VERSION=$image_version
EOF2

# No suspend in QEMU: its virtual keyboard and mouse cannot wake a suspended
# machine, so the screen could never come back on. Phones keep the default
# (suspend = yes); make test turns it on for its suspend check.
if [ -e "$TARGET_DIR/etc/tantraos/power.conf" ]; then
	sed -i 's/^suspend = .*/suspend = no/' "$TARGET_DIR/etc/tantraos/power.conf"
fi
