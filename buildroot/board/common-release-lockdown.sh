#!/bin/sh
# Release builds (BR2_TANTRAOS_RELEASE=y, PLAN.md M3.1): nobody logs in as root.
# The root account is locked and no login prompt is started on any console;
# the phone's user has no password either. Developer builds (the default)
# keep the root login on the console, which `make test` needs.
#   release-lockdown.sh TARGET_DIR
set -e
T="$1"
[ -f "$T/etc/shadow" ] || { echo "release-lockdown: no $T/etc/shadow" >&2; exit 1; }
sed -i 's/^root:[^:]*:/root:*:/' "$T/etc/shadow"
mkdir -p "$T/etc/systemd/system"
for u in getty@.service serial-getty@.service console-getty.service container-getty@.service \
	debug-shell.service; do
	ln -sf /dev/null "$T/etc/systemd/system/$u"
done
echo "release-lockdown: root locked, console logins off"
