TANTRAOS_NOTIFYD_VERSION = 0.1
TANTRAOS_NOTIFYD_SITE = $(BR2_EXTERNAL_TANTRAOS_PATH)/../userspace/notifyd
TANTRAOS_NOTIFYD_SITE_METHOD = local
TANTRAOS_NOTIFYD_DEPENDENCIES = host-pkgconf systemd dbus
TANTRAOS_NOTIFYD_UNITS = $(BR2_EXTERNAL_TANTRAOS_PATH)/../userspace/init

define TANTRAOS_NOTIFYD_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D) \
		CC="$(TARGET_CC)" CFLAGS="$(TARGET_CFLAGS)" LDFLAGS="$(TARGET_LDFLAGS)" \
		PKG_CONFIG="$(PKG_CONFIG_HOST_BINARY)"
endef

define TANTRAOS_NOTIFYD_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/tantraos-notifyd $(TARGET_DIR)/usr/bin/tantraos-notifyd
	$(INSTALL) -D -m 0755 $(@D)/tantraos-notify $(TARGET_DIR)/usr/bin/tantraos-notify
	for u in tantraos-session-bus.socket tantraos-session-bus.service tantraos-notifyd.service; do \
		$(INSTALL) -D -m 0644 $(TANTRAOS_NOTIFYD_UNITS)/$$u $(TARGET_DIR)/usr/lib/systemd/system/$$u; \
	done
	mkdir -p $(TARGET_DIR)/usr/lib/systemd/system/sockets.target.wants \
		$(TARGET_DIR)/usr/lib/systemd/system/multi-user.target.wants
	ln -sf ../tantraos-session-bus.socket \
		$(TARGET_DIR)/usr/lib/systemd/system/sockets.target.wants/tantraos-session-bus.socket
	ln -sf ../tantraos-notifyd.service \
		$(TARGET_DIR)/usr/lib/systemd/system/multi-user.target.wants/tantraos-notifyd.service
endef

$(eval $(generic-package))
