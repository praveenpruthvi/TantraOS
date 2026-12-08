#!/bin/sh
# Builds the D2 spike image (PLAN.md M1.9) inside the build container, where
# out-spike/ (a copy of the product build tree) is mounted as /work/out.
#
# The first time, the spike options (GTK 4, Qt 6, LVGL) are added to the
# configuration. Packages already built for the product image whose
# dependencies change with them (cairo gains GObject support once GLib is
# there, for example) are cleaned so they are rebuilt as a clean build of
# this configuration would build them.
set -e
BR="make -C dl/buildroot-2026.08.2 O=/work/out BR2_EXTERNAL=/work/buildroot BR2_DL_DIR=/work/dl/pkg"
if ! grep -q '^BR2_PACKAGE_D2_SPIKE_GTK4=y' /work/out/.config; then
	$BR -s show-info > /tmp/before.json
	cat buildroot/board/qemu-arm64/d2-spike.config >> /work/out/.config
	$BR olddefconfig
	$BR -s show-info > /tmp/after.json
	for p in $(python3 - <<'PY'
import json, os
a, b = json.load(open("/tmp/before.json")), json.load(open("/tmp/after.json"))
for k, v in sorted(a.items()):
    if k.startswith("host-") or k not in b:
        continue
    if set(b[k].get("dependencies", [])) != set(v.get("dependencies", [])) and \
            os.path.isdir("/work/out/build/%s-%s" % (k, v.get("version", ""))):
        print(k)
PY
	); do
		echo "d2-spike: rebuilding $p (its dependencies change)"
		$BR "$p-dirclean"
	done
fi
$BR
