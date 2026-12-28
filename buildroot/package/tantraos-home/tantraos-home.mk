TANTRAOS_HOME_VERSION = 0.1
TANTRAOS_HOME_SITE = $(BR2_EXTERNAL_TANTRAOS_PATH)/../userspace/home
TANTRAOS_HOME_SITE_METHOD = local
TANTRAOS_HOME_DEPENDENCIES = host-pkgconf host-wayland wayland wayland-protocols cairo pango systemd

define TANTRAOS_HOME_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D) \
		CC="$(TARGET_CC)" CFLAGS="$(TARGET_CFLAGS)" LDFLAGS="$(TARGET_LDFLAGS)" \
		PKG_CONFIG="$(PKG_CONFIG_HOST_BINARY)" \
		WAYLAND_SCANNER="$(HOST_DIR)/bin/wayland-scanner" \
		XDG_SHELL_XML="$(STAGING_DIR)/usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml" \
		TANTRAOS_SHELL_XML="$(BR2_EXTERNAL_TANTRAOS_PATH)/../userspace/tantraos-shell/protocol/tantraos-shell-v1.xml"
endef

define TANTRAOS_HOME_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/tantraos-home $(TARGET_DIR)/usr/bin/tantraos-home
	$(INSTALL) -D -m 0644 $(@D)/home-layout.conf $(TARGET_DIR)/etc/tantraos/home-layout.conf
	$(INSTALL) -D -m 0644 -t $(TARGET_DIR)/usr/share/applications $(@D)/applications/*.desktop
	rm -f $(TARGET_DIR)/etc/tantraos/apps.conf  # replaced by .desktop files (M1.11)
	$(INSTALL) -D -m 0644 $(@D)/org.tantraos.Apps.conf $(TARGET_DIR)/usr/share/dbus-1/system.d/org.tantraos.Apps.conf
	$(INSTALL) -D -m 0644 $(@D)/apps.slice $(TARGET_DIR)/usr/lib/systemd/system/apps.slice
endef

$(eval $(generic-package))
