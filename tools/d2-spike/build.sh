#!/bin/sh
# Builds the D2 spike image (PLAN.md M1.9) inside the build container, where
# out-spike/ (a copy of the product build tree) is mounted as /work/out.
#
# The first time, the spike options (Qt 6, LVGL and the three spike apps) are
# added to the configuration; tools/br-reconfigure.sh cleans the packages
# already built whose dependencies change with them.
set -e
BR="make -C dl/buildroot-2026.08.2 O=/work/out BR2_EXTERNAL=/work/buildroot BR2_DL_DIR=/work/dl/pkg"
if ! grep -q '^BR2_PACKAGE_D2_SPIKE_GTK4=y' /work/out/.config; then
	tools/br-reconfigure.sh sh -c "cat buildroot/board/qemu-arm64/d2-spike.config >> /work/out/.config && $BR olddefconfig"
fi
$BR
