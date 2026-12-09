#!/bin/sh
# Changes the Buildroot configuration of /work/out (inside the build container)
# by running the command given as arguments, then cleans every package that is
# already built but whose dependencies changed with the new configuration.
#
# Buildroot never rebuilds a built package by itself. When a configuration adds
# a package, such as GLib for GTK, packages built before it keep the features
# they were configured without (cairo without GObject support, for example),
# and a later package that needs them fails or ends up different from a clean
# build. Cleaning those packages makes the incremental build match a clean one.
#
#   tools/br-reconfigure.sh make -C ... tantraos_qemu_arm64_defconfig
set -e
BR="make -C dl/buildroot-2026.08.2 O=/work/out BR2_EXTERNAL=/work/buildroot BR2_DL_DIR=/work/dl/pkg"
if [ ! -f /work/out/.config ]; then
	exec "$@"
fi
tmp=$(mktemp -d)
$BR -s show-info > "$tmp/before.json"
"$@"
$BR -s show-info > "$tmp/after.json"
for p in $(python3 - "$tmp/before.json" "$tmp/after.json" <<'PY'
import json, os, sys
a, b = (json.load(open(f)) for f in sys.argv[1:3])
for k, v in sorted(a.items()):
    if k.startswith("host-") or k not in b:
        continue
    built = os.path.isdir("/work/out/build/%s-%s" % (k, v.get("version", "")))
    if built and set(b[k].get("dependencies", [])) != set(v.get("dependencies", [])):
        print(k)
PY
); do
	echo "br-reconfigure: rebuilding $p (its dependencies changed)"
	$BR "$p-dirclean"
done
rm -rf "$tmp"
