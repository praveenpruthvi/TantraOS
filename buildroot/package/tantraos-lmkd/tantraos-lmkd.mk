TANTRAOS_LMKD_VERSION = 0.1
TANTRAOS_LMKD_SITE = $(BR2_EXTERNAL_TANTRAOS_PATH)/../userspace/lmkd
TANTRAOS_LMKD_SITE_METHOD = local
TANTRAOS_LMKD_DEPENDENCIES = host-pkgconf systemd dbus
TANTRAOS_LMKD_UNITS = $(BR2_EXTERNAL_TANTRAOS_PATH)/../userspace/init

define TANTRAOS_LMKD_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D) \
		CC="$(TARGET_CC)" CFLAGS="$(TARGET_CFLAGS)" LDFLAGS="$(TARGET_LDFLAGS)" \
		PKG_CONFIG="$(PKG_CONFIG_HOST_BINARY)"
endef

define TANTRAOS_LMKD_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/tantraos-lmkd $(TARGET_DIR)/usr/bin/tantraos-lmkd
	$(INSTALL) -D -m 0644 $(TANTRAOS_LMKD_UNITS)/tantraos-lmkd.service \
		$(TARGET_DIR)/usr/lib/systemd/system/tantraos-lmkd.service
	mkdir -p $(TARGET_DIR)/usr/lib/systemd/system/multi-user.target.wants
	ln -sf ../tantraos-lmkd.service \
		$(TARGET_DIR)/usr/lib/systemd/system/multi-user.target.wants/tantraos-lmkd.service
endef

$(eval $(generic-package))
