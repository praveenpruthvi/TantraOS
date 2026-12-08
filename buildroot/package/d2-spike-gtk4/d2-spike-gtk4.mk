D2_SPIKE_GTK4_VERSION = 0.1
D2_SPIKE_GTK4_SITE = $(BR2_EXTERNAL_TANTRAOS_PATH)/../userspace/d2-spike/gtk4
D2_SPIKE_GTK4_SITE_METHOD = local
D2_SPIKE_GTK4_DEPENDENCIES = host-pkgconf libgtk4

define D2_SPIKE_GTK4_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D) CC="$(TARGET_CC)" CFLAGS="$(TARGET_CFLAGS)" \
		LDFLAGS="$(TARGET_LDFLAGS)" PKG_CONFIG="$(PKG_CONFIG_HOST_BINARY)"
endef

define D2_SPIKE_GTK4_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/settings-gtk4 $(TARGET_DIR)/usr/libexec/d2-spike/settings-gtk4
	$(INSTALL) -D -m 0755 $(@D)/spike-gtk $(TARGET_DIR)/usr/bin/spike-gtk
endef

$(eval $(generic-package))
