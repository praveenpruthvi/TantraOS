################################################################################
#
# tantraos-sdk: what apps are built against (sdk/README.md)
#
################################################################################

TANTRAOS_SDK_VERSION = 1
TANTRAOS_SDK_SITE = $(BR2_EXTERNAL_TANTRAOS_PATH)/../sdk
TANTRAOS_SDK_SITE_METHOD = local
TANTRAOS_SDK_INSTALL_STAGING = YES
TANTRAOS_SDK_INSTALL_TARGET = NO
# the platform libraries (Config.in selects them) and the tools app builds run
TANTRAOS_SDK_DEPENDENCIES = host-pkgconf host-meson host-ninja host-vala host-libglib2 \
	libadwaita libgee gtksourceview libsoup3 libxml2 json-glib mpfr mpc

# Vala bindings for libadwaita and GtkSourceView. They are generated from
# GObject Introspection data, which the system does not build (it would add
# Python and QEMU to the build), so vapi/ carries the ones Ubuntu ships for
# the same versions (libadwaita-1-dev 1.9.1, libgtksourceview-5-dev 5.18.0),
# unchanged. Buildroot's valac looks in staging for them.
define TANTRAOS_SDK_INSTALL_STAGING_CMDS
	$(INSTALL) -D -m 0644 -t $(STAGING_DIR)/usr/include/tantraos $(@D)/include/tantraos/*.h
	$(INSTALL) -D -m 0644 -t $(STAGING_DIR)/usr/share/vala/vapi $(@D)/vapi/*
	printf 'PLATFORM=%s\n' $(TANTRAOS_SDK_VERSION) > $(STAGING_DIR)/usr/share/tantraos-sdk
endef

$(eval $(generic-package))
