#!/bin/sh
# Runs as the first process of the build machine (tools/build-debian-base.sh):
# finishes the Debian installation, sets it up for developer mode and writes it
# as a tar archive to the second disk. The last line it prints is
# "TANTRAOS-DEBIAN-OK <size of the archive>".
export PATH=/usr/sbin:/usr/bin:/sbin:/bin HOME=/root LC_ALL=C.UTF-8 DEBIAN_FRONTEND=noninteractive
fail() { echo "second stage: $1"; tail -n 40 /debootstrap/debootstrap.log 2>/dev/null; sync; halt_now; }
halt_now() { [ -e /proc/sysrq-trigger ] || mount -t proc proc /proc; echo 1 >/proc/sys/kernel/sysrq; echo o >/proc/sysrq-trigger; sleep 60; }

mount -t proc proc /proc || { echo 'second stage: no /proc'; exit 1; }
mount -t sysfs sys /sys
[ -e /dev/vdb ] || mount -t devtmpfs dev /dev
mount -t tmpfs tmpfs /run
uname -a

# the packages are on a disk that is thrown away: no need to sync each file
echo force-unsafe-io >/etc/dpkg/dpkg.cfg.d/tantraos-build
/debootstrap/debootstrap --second-stage || fail "debootstrap failed"
rm /etc/dpkg/dpkg.cfg.d/tantraos-build

# --- apt: the release, its updates and its security fixes
rm -f /etc/apt/sources.list
cat >/etc/apt/sources.list.d/debian.sources <<'END'
Types: deb
URIs: https://deb.debian.org/debian
Suites: trixie trixie-updates
Components: main
Signed-By: /usr/share/keyrings/debian-archive-keyring.gpg

Types: deb
URIs: https://security.debian.org/debian-security
Suites: trixie-security
Components: main
Signed-By: /usr/share/keyrings/debian-archive-keyring.gpg
END

# --- the phone's user, with the same number as outside (uid 1000). It has no
# password, so nobody can log in as it over the network until one is set with
# "passwd" or a key is added; sudo asks for none, as on the phone itself the
# lock screen protects it.
useradd -m -u 1000 -U -s /bin/bash -G sudo user || fail "useradd failed"
echo 'user ALL=(ALL:ALL) NOPASSWD: ALL' >/etc/sudoers.d/tantraos
chmod 440 /etc/sudoers.d/tantraos
echo 'LANG=C.UTF-8' >/etc/default/locale
echo tantraos >/etc/hostname
printf '127.0.0.1\tlocalhost\n127.0.1.1\ttantraos\n::1\tlocalhost ip6-localhost ip6-loopback\n' >/etc/hosts

# --- services: SSH is off until it is turned on in Settings; the network, the
# clock and the screen consoles belong to the system outside.
systemctl disable ssh.service ssh.socket >/dev/null 2>&1
rm -f /etc/ssh/ssh_host_*
printf '%s\n' '# TantraOS: a password (set with: sudo passwd user) or a key, added in' \
	'# Settings > Developer mode or ~/.ssh/authorized_keys. No root login.' \
	'PasswordAuthentication yes' 'KbdInteractiveAuthentication no' 'PermitRootLogin no' \
	>/etc/ssh/sshd_config.d/tantraos.conf
mkdir -p /etc/systemd/system/ssh.service.d
printf '[Service]\n# each phone makes its own keys, at the first start\nExecStartPre=\nExecStartPre=/usr/bin/ssh-keygen -A\nExecStartPre=/usr/sbin/sshd -t\n' \
	>/etc/systemd/system/ssh.service.d/tantraos.conf
systemctl mask systemd-networkd.service systemd-resolved.service systemd-timesyncd.service \
	getty.target console-getty.service >/dev/null 2>&1
systemctl set-default multi-user.target >/dev/null 2>&1

# --- leave nothing of this machine behind
: >/etc/machine-id
rm -f /var/lib/dbus/machine-id /etc/resolv.conf /var/log/bootstrap.log /var/log/dpkg.log /var/log/alternatives.log
rm -rf /debootstrap /var/lib/apt/lists/* /var/cache/apt/*.bin /tmp/* /var/tmp/*
apt-get clean
[ "$(dpkg -l | grep -c '^ii')" -gt 100 ] && ! dpkg -l | grep -E '^(iU|iF|iH)' || fail "packages not configured"

mkdir /run/root && mount --bind / /run/root || fail "bind mount"
rm -f /run/root/tantraos-second-stage
rm -rf /run/root/lost+found
# the device files are made by the container; proc, sys and run are empty here
rm -rf /run/root/dev/*
size=$(tar -C /run/root --numeric-owner --xattrs -cf - . | tee /dev/vdb | wc -c)
sync
echo "TANTRAOS-DEBIAN-OK $size"
halt_now
