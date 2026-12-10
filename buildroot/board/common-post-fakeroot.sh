#!/bin/sh
# Runs on the filesystem's copy of the target, after Buildroot has added the
# users (users.table) and the root password. $1 = that directory.
set -e
# Release build: no root login (PLAN.md M3.1)
if grep -q '^BR2_TANTRAOS_RELEASE=y' "${BR2_CONFIG:-/dev/null}"; then
	"$(dirname "$0")/common-release-lockdown.sh" "$1"
fi
