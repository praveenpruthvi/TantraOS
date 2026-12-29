TANTRAOS_SETTINGSD_VERSION = 0.1
TANTRAOS_SETTINGSD_SITE = $(BR2_EXTERNAL_TANTRAOS_PATH)/../userspace/settingsd
TANTRAOS_SETTINGSD_SITE_METHOD = local
TANTRAOS_SETTINGSD_DEPENDENCIES = host-pkgconf alsa-lib systemd dbus libsoup3 tzdata ca-certificates glib-networking
TANTRAOS_SETTINGSD_UNITS = $(BR2_EXTERNAL_TANTRAOS_PATH)/../userspace/init

define TANTRAOS_SETTINGSD_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D) \
		CC="$(TARGET_CC)" CFLAGS="$(TARGET_CFLAGS)" LDFLAGS="$(TARGET_LDFLAGS)" \
		PKG_CONFIG="$(PKG_CONFIG_HOST_BINARY)"
endef

define TANTRAOS_SETTINGSD_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/tantraos-settingsd $(TARGET_DIR)/usr/bin/tantraos-settingsd
	$(INSTALL) -D -m 0644 $(@D)/org.tantraos.Settings.conf \
		$(TARGET_DIR)/usr/share/dbus-1/system.d/org.tantraos.Settings.conf
	$(INSTALL) -D -m 0755 $(@D)/tantraos-timezone $(TARGET_DIR)/usr/libexec/tantraos/tantraos-timezone
	$(INSTALL) -D -m 0644 $(@D)/timezone.conf $(TARGET_DIR)/etc/tantraos/timezone.conf
	$(INSTALL) -D -m 0644 $(TANTRAOS_SETTINGSD_UNITS)/tantraos-timezone.service \
		$(TARGET_DIR)/usr/lib/systemd/system/tantraos-timezone.service
	$(INSTALL) -D -m 0644 $(TANTRAOS_SETTINGSD_UNITS)/tantraos-settingsd.service \
		$(TARGET_DIR)/usr/lib/systemd/system/tantraos-settingsd.service
	mkdir -p $(TARGET_DIR)/usr/lib/systemd/system/multi-user.target.wants
	ln -sf ../tantraos-settingsd.service \
		$(TARGET_DIR)/usr/lib/systemd/system/multi-user.target.wants/tantraos-settingsd.service
endef

$(eval $(generic-package))
