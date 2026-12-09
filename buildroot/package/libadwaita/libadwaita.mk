################################################################################
#
# libadwaita
#
################################################################################

# 1.9 is the newest series that builds against Buildroot's GLib 2.88 and our
# GTK 4.22 (1.10 needs GLib >= 2.89.3 and GTK >= 4.23.1).
LIBADWAITA_VERSION_MAJOR = 1.9
LIBADWAITA_VERSION = $(LIBADWAITA_VERSION_MAJOR).4
LIBADWAITA_SOURCE = libadwaita-$(LIBADWAITA_VERSION).tar.xz
LIBADWAITA_SITE = https://download.gnome.org/sources/libadwaita/$(LIBADWAITA_VERSION_MAJOR)
LIBADWAITA_LICENSE = LGPL-2.1+
LIBADWAITA_LICENSE_FILES = COPYING
LIBADWAITA_INSTALL_STAGING = YES
LIBADWAITA_DEPENDENCIES = host-pkgconf libglib2 libgtk4 libfribidi $(TARGET_NLS_DEPENDENCIES)

LIBADWAITA_CONF_OPTS = \
	-Dappstream=disabled \
	-Dintrospection=disabled \
	-Dvapi=false \
	-Ddocumentation=false \
	-Dtests=false \
	-Dexamples=false

$(eval $(meson-package))
