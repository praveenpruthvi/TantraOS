#!/bin/sh
# Fills dl/fonts/ for the tantraos-fonts package (fonts for India's scripts,
# emoji and Chinese/Japanese/Korean), from Ubuntu's packages:
#
#   sudo apt install fonts-noto-core fonts-noto-color-emoji fonts-droid-fallback
#   tools/get-fonts.sh
#
# or, without installing them, from a folder where the packages are unpacked:
#
#   apt-get download fonts-noto-core fonts-noto-color-emoji fonts-droid-fallback
#   for d in *.deb; do dpkg-deb -x $d unpacked; done
#   tools/get-fonts.sh unpacked
#
# The files are checked against buildroot/package/tantraos-fonts/SHA256SUMS.
# The Noto fonts are under the SIL Open Font License 1.1, Droid Sans Fallback
# is under the Apache License 2.0; the licence notes are copied along.
set -e
top=$(cd "$(dirname "$0")/.." && pwd)
from=$1/usr/share
sums=$top/buildroot/package/tantraos-fonts/SHA256SUMS
mkdir -p "$top/dl/fonts"
cd "$top/dl/fonts"
sed 's/^[0-9a-f]*  //' "$sums" | while read -r f; do
	case $f in
	*.copyright) src=$from/doc/${f%.copyright}/copyright ;;
	Droid*) src=$from/fonts/truetype/droid/$f ;;
	*) src=$from/fonts/truetype/noto/$f ;;
	esac
	cp "$src" "$f"
done
sha256sum -c --quiet "$sums"
echo "dl/fonts is complete"
