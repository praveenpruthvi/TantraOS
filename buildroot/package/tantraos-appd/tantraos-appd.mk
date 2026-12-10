TANTRAOS_APPD_VERSION = 0.1
TANTRAOS_APPD_SITE = $(BR2_EXTERNAL_TANTRAOS_PATH)/../userspace/appd
TANTRAOS_APPD_SITE_METHOD = local
TANTRAOS_APPD_DEPENDENCIES = host-pkgconf systemd dbus
TANTRAOS_APPD_UNITS = $(BR2_EXTERNAL_TANTRAOS_PATH)/../userspace/init

define TANTRAOS_APPD_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D) \
		CC="$(TARGET_CC)" CFLAGS="$(TARGET_CFLAGS)" LDFLAGS="$(TARGET_LDFLAGS)" \
		PKG_CONFIG="$(PKG_CONFIG_HOST_BINARY)"
endef

define TANTRAOS_APPD_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/tantraos-appd $(TARGET_DIR)/usr/bin/tantraos-appd
	$(INSTALL) -D -m 0644 $(@D)/org.tantraos.AppScopes.conf \
		$(TARGET_DIR)/usr/share/dbus-1/system.d/org.tantraos.AppScopes.conf
	$(INSTALL) -D -m 0644 $(TANTRAOS_APPD_UNITS)/tantraos-appd.service \
		$(TARGET_DIR)/usr/lib/systemd/system/tantraos-appd.service
	mkdir -p $(TARGET_DIR)/usr/lib/systemd/system/multi-user.target.wants
	ln -sf ../tantraos-appd.service \
		$(TARGET_DIR)/usr/lib/systemd/system/multi-user.target.wants/tantraos-appd.service
endef

$(eval $(generic-package))
