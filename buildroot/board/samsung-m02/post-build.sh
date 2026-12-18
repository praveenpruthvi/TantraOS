#!/bin/sh
# Galaxy M02 post-build, after board/qemu-arm64/post-build.sh: the phone's
# screen in weston.ini. The [output] block of the general weston.ini is
# replaced by weston-output.ini.
set -e
TARGET_DIR="$1"
INI="$TARGET_DIR/etc/xdg/weston/weston.ini"
OUT="$(dirname "$0")/weston-output.ini"
[ -f "$INI" ] || exit 0
awk -v out="$OUT" '
	/^\[output\]/ { skip = 1; if (!done) { while ((getline l < out) > 0) print l; print ""; done = 1 } next }
	/^\[/ { skip = 0 }
	!skip { print }
	END { if (!done) { print ""; while ((getline l < out) > 0) print l } }
' "$INI" > "$INI.new"
mv "$INI.new" "$INI"

# Suspend: on, as everywhere but QEMU (board/qemu-arm64/post-build.sh, which
# runs first, turns it off). For now the phone stays awake while plugged in:
# the first boots are debugged over the USB console, which suspend would drop.
CONF="$TARGET_DIR/etc/tantraos/power.conf"
if [ -e "$CONF" ]; then
	sed -i -e 's/^suspend = .*/suspend = yes/' -e 's/^stay-awake-plugged = .*/stay-awake-plugged = yes/' "$CONF"
fi
