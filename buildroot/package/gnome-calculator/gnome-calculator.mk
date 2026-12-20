################################################################################
#
# gnome-calculator
#
################################################################################

# 48: the newest series without Blueprint UI files (49 and later need
# blueprint-compiler, which needs GObject Introspection data the image does
# not build). It works with the image's GTK 4.22 and libadwaita 1.9.
GNOME_CALCULATOR_VERSION_MAJOR = 48
GNOME_CALCULATOR_VERSION = $(GNOME_CALCULATOR_VERSION_MAJOR).1
GNOME_CALCULATOR_SOURCE = gnome-calculator-$(GNOME_CALCULATOR_VERSION).tar.xz
GNOME_CALCULATOR_SITE = https://download.gnome.org/sources/gnome-calculator/$(GNOME_CALCULATOR_VERSION_MAJOR)
GNOME_CALCULATOR_LICENSE = GPL-3.0+
GNOME_CALCULATOR_LICENSE_FILES = COPYING
GNOME_CALCULATOR_DEPENDENCIES = host-pkgconf host-vala host-libglib2 libglib2 libgtk4 libadwaita \
	libgee gtksourceview libsoup3 libxml2 mpfr mpc $(TARGET_NLS_DEPENDENCIES)

GNOME_CALCULATOR_CONF_OPTS = \
	-Ddisable-introspection=true \
	-Ddoc=false \
	-Dui-tests=false

# Not built: the help pages (need itstool and a help viewer), the GNOME
# Shell search provider and the tests.
define GNOME_CALCULATOR_DROP_EXTRAS
	$(SED) "/^subdir('help')/d; /^subdir('search-provider')/d; /^subdir('tests')/d" $(@D)/meson.build
endef
GNOME_CALCULATOR_POST_PATCH_HOOKS += GNOME_CALCULATOR_DROP_EXTRAS

# Vala bindings for libadwaita and GtkSourceView. They are generated from
# GObject Introspection data, which this image does not build (it would add
# Python and QEMU to the build), so vapi/ carries the ones Ubuntu ships for
# the same versions (libadwaita-1-dev 1.9.1, libgtksourceview-5-dev 5.18.0),
# unchanged. Buildroot's valac looks in staging for them.
define GNOME_CALCULATOR_INSTALL_VAPI
	$(INSTALL) -D -m 0644 -t $(STAGING_DIR)/usr/share/vala/vapi $(GNOME_CALCULATOR_PKGDIR)/vapi/*
endef
GNOME_CALCULATOR_PRE_CONFIGURE_HOOKS += GNOME_CALCULATOR_INSTALL_VAPI

# For the TantraOS home screen: the icon's colours and glyph, no pop-up
# keyboard over its own keypad, and settings kept in a file in the app's own
# data (the image has no dconf). The AppStream file is for software centres,
# which TantraOS does not have.
GNOME_CALCULATOR_DESKTOP = $(TARGET_DIR)/usr/share/applications/org.gnome.Calculator.desktop
define GNOME_CALCULATOR_TANTRAOS_DESKTOP
	rm -f $(TARGET_DIR)/usr/share/metainfo/org.gnome.Calculator.metainfo.xml
	$(SED) 's/^Exec=gnome-calculator.*/Exec=env GSETTINGS_BACKEND=keyfile gnome-calculator/' $(GNOME_CALCULATOR_DESKTOP)
	grep -q '^X-TantraOS-Glyph=' $(GNOME_CALCULATOR_DESKTOP) || \
		printf 'X-TantraOS-Colors=#a3a3a3;#525252\nX-TantraOS-Glyph=calc\nX-TantraOS-Keyboard=no\n' >> $(GNOME_CALCULATOR_DESKTOP)
endef
GNOME_CALCULATOR_POST_INSTALL_TARGET_HOOKS += GNOME_CALCULATOR_TANTRAOS_DESKTOP

# Its settings schema: Buildroot compiles the schemas it finds in staging
# (libglib2's target-finalize hook), and this package installs to the target
# only. Without it the app stops at start.
define GNOME_CALCULATOR_STAGING_SCHEMA
	$(INSTALL) -D -m 0644 $(@D)/data/org.gnome.calculator.gschema.xml \
		$(STAGING_DIR)/usr/share/glib-2.0/schemas/org.gnome.calculator.gschema.xml
endef
GNOME_CALCULATOR_POST_INSTALL_TARGET_HOOKS += GNOME_CALCULATOR_STAGING_SCHEMA

$(eval $(meson-package))
