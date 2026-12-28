#!/bin/sh
# make-ui.sh: makes ui/*.ui from GNOME Web's Blueprint files (.blp), with our
# patches applied. Needed only when the version of GNOME Web or
# patches/0003-*.patch changes; the result is kept in the repository.
#
#   BLUEPRINT=<blueprint-compiler> ./make-ui.sh
#
# blueprint-compiler runs on the PC and reads the PC's GObject Introspection
# data of GTK 4 and libadwaita (Ubuntu: gir1.2-gtk-4.0 and gir1.2-adw-1, of
# the same versions as TantraOS has).
set -e
cd "$(dirname "$0")"
here=$PWD
version=$(sed -n 's/^APP_VERSION *:= *//p' Makefile)
tarball=../../dl/apps/epiphany-$version.tar.xz
sha=$(sed -n 's/^SHA_epiphany *:= *//p' Makefile)
echo "$sha  $tarball" | sha256sum -c --quiet
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
tar -xJf "$tarball" -C "$tmp"
src=$tmp/epiphany-$version
for p in patches/*.patch; do patch -s -d "$src" -p1 < "$p"; done
mkdir -p ui
rm -f ui/*.ui
cd "$src/src/resources/gtk"
"${BLUEPRINT:-blueprint-compiler}" batch-compile "$here/ui" . ./*.blp
echo "$(ls "$here/ui" | wc -l) interface files in $here/ui"
