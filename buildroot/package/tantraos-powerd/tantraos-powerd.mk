TANTRAOS_POWERD_VERSION = 0.1
TANTRAOS_POWERD_SITE = $(BR2_EXTERNAL_TANTRAOS_PATH)/../userspace/powerd
TANTRAOS_POWERD_SITE_METHOD = local
TANTRAOS_POWERD_DEPENDENCIES = host-pkgconf systemd dbus libdrm cairo
TANTRAOS_POWERD_UNITS = $(BR2_EXTERNAL_TANTRAOS_PATH)/../userspace/init

define TANTRAOS_POWERD_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D) \
		CC="$(TARGET_CC)" CFLAGS="$(TARGET_CFLAGS)" LDFLAGS="$(TARGET_LDFLAGS)" \
		PKG_CONFIG="$(PKG_CONFIG_HOST_BINARY)"
endef

define TANTRAOS_POWERD_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/tantraos-powerd $(TARGET_DIR)/usr/bin/tantraos-powerd
	$(INSTALL) -D -m 0755 $(@D)/tantraos-charger-ui $(TARGET_DIR)/usr/bin/tantraos-charger-ui
	rm -f $(TARGET_DIR)/usr/lib/systemd/system/tantraos-charger-screen-off.service
	$(INSTALL) -D -m 0644 $(TANTRAOS_POWERD_UNITS)/tantraos-power.tmpfiles \
		$(TARGET_DIR)/usr/lib/tmpfiles.d/tantraos-power.conf
	[ -e $(TARGET_DIR)/etc/tantraos/power.conf ] || \
		$(INSTALL) -D -m 0644 $(@D)/power.conf $(TARGET_DIR)/etc/tantraos/power.conf
	$(INSTALL) -D -m 0644 $(@D)/org.tantraos.Power.conf \
		$(TARGET_DIR)/usr/share/dbus-1/system.d/org.tantraos.Power.conf
	for u in tantraos-powerd.service tantraos-powerd-charger.service \
		 tantraos-charger-ui.service tantraos-charger.target; do \
		$(INSTALL) -D -m 0644 $(TANTRAOS_POWERD_UNITS)/$$u \
			$(TARGET_DIR)/usr/lib/systemd/system/$$u || exit 1; \
	done
	mkdir -p $(TARGET_DIR)/usr/lib/systemd/system/multi-user.target.wants
	ln -sf ../tantraos-powerd.service \
		$(TARGET_DIR)/usr/lib/systemd/system/multi-user.target.wants/tantraos-powerd.service
endef

$(eval $(generic-package))
