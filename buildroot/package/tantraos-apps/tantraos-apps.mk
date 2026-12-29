TANTRAOS_APPS_VERSION = 0.1
TANTRAOS_APPS_SITE = $(BR2_EXTERNAL_TANTRAOS_PATH)/../userspace/apps
TANTRAOS_APPS_SITE_METHOD = local
# tantraos-sdk: <tantraos/back.h>
TANTRAOS_APPS_DEPENDENCIES = host-pkgconf json-glib libadwaita tantraos-sdk

define TANTRAOS_APPS_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D) \
		CC="$(TARGET_CC)" CFLAGS="$(TARGET_CFLAGS)" LDFLAGS="$(TARGET_LDFLAGS)" \
		PKG_CONFIG="$(PKG_CONFIG_HOST_BINARY)"
endef

# The apps that moved to packages of their own (apps/) are removed from a
# target folder an older build installed them in.
define TANTRAOS_APPS_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/tantraos-settings $(TARGET_DIR)/usr/bin/tantraos-settings
	$(INSTALL) -D -m 0755 $(@D)/tantraos-memhog $(TARGET_DIR)/usr/bin/tantraos-memhog
	$(INSTALL) -D -m 0644 $(@D)/gtk-settings.ini $(TARGET_DIR)/etc/gtk-4.0/settings.ini
	$(INSTALL) -D -m 0644 $(@D)/org.tantraos.apps.Settings.desktop \
		$(TARGET_DIR)/usr/share/applications/org.tantraos.apps.Settings.desktop
	for a in clock files notes calendar gallery weather music browser; do \
		rm -f $(TARGET_DIR)/usr/bin/tantraos-$$a; \
	done
	cd $(TARGET_DIR)/usr/share/applications && \
		rm -f org.tantraos.apps.Clock.desktop org.tantraos.apps.Files.desktop \
		org.tantraos.apps.Notes.desktop org.tantraos.apps.Calendar.desktop \
		org.tantraos.apps.Gallery.desktop org.tantraos.apps.Weather.desktop \
		org.tantraos.apps.Music.desktop org.tantraos.apps.Browser.desktop
endef

$(eval $(generic-package))
