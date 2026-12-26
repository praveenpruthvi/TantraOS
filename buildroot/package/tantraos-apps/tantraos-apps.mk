TANTRAOS_APPS_VERSION = 0.1
TANTRAOS_APPS_SITE = $(BR2_EXTERNAL_TANTRAOS_PATH)/../userspace/apps
TANTRAOS_APPS_SITE_METHOD = local
TANTRAOS_APPS_DEPENDENCIES = host-pkgconf libadwaita \
	$(if $(BR2_PACKAGE_LIBSOUP3),libsoup3) $(if $(BR2_PACKAGE_JSON_GLIB),json-glib) \
	$(if $(BR2_PACKAGE_GSTREAMER1),gstreamer1) \
	$(if $(BR2_PACKAGE_WEBKITGTK),webkitgtk)

define TANTRAOS_APPS_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D) \
		CC="$(TARGET_CC)" CFLAGS="$(TARGET_CFLAGS)" LDFLAGS="$(TARGET_LDFLAGS)" \
		PKG_CONFIG="$(PKG_CONFIG_HOST_BINARY)"
endef

define TANTRAOS_APPS_INSTALL_TARGET_CMDS
	for a in settings clock files notes calendar gallery memhog; do \
		$(INSTALL) -D -m 0755 $(@D)/tantraos-$$a $(TARGET_DIR)/usr/bin/tantraos-$$a || exit 1; \
	done
	$(INSTALL) -D -m 0644 $(@D)/gtk-settings.ini $(TARGET_DIR)/etc/gtk-4.0/settings.ini
	for a in weather music browser; do \
		rm -f $(TARGET_DIR)/usr/bin/tantraos-$$a; \
		[ -e $(@D)/tantraos-$$a ] || continue; \
		$(INSTALL) -D -m 0755 $(@D)/tantraos-$$a $(TARGET_DIR)/usr/bin/tantraos-$$a || exit 1; \
	done
	$(INSTALL) -D -m 0644 -t $(TARGET_DIR)/usr/share/applications $(@D)/*.desktop
endef

$(eval $(generic-package))
