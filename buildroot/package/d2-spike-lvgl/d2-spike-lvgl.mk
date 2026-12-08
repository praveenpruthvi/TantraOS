# The package source is the LVGL release; the app (userspace/d2-spike/lvgl)
# is copied in at build time and compiles LVGL into its binary.
D2_SPIKE_LVGL_VERSION = 9.6.0
D2_SPIKE_LVGL_SITE = https://github.com/lvgl/lvgl/archive/refs/tags
D2_SPIKE_LVGL_SOURCE = v$(D2_SPIKE_LVGL_VERSION).tar.gz
D2_SPIKE_LVGL_LICENSE = MIT
D2_SPIKE_LVGL_LICENSE_FILES = LICENCE.txt
D2_SPIKE_LVGL_APP = $(BR2_EXTERNAL_TANTRAOS_PATH)/../userspace/d2-spike/lvgl
D2_SPIKE_LVGL_DEPENDENCIES = host-pkgconf host-wayland wayland wayland-protocols libxkbcommon freetype

define D2_SPIKE_LVGL_BUILD_CMDS
	rm -rf $(@D)/app
	cp -a $(D2_SPIKE_LVGL_APP) $(@D)/app
	ln -sfn .. $(@D)/app/lvgl
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D)/app CC="$(TARGET_CC)" CFLAGS="$(TARGET_CFLAGS)" \
		LDFLAGS="$(TARGET_LDFLAGS)" PKG_CONFIG="$(PKG_CONFIG_HOST_BINARY)" \
		WAYLAND_SCANNER="$(HOST_DIR)/bin/wayland-scanner" \
		WAYLAND_PROTOCOLS="$(STAGING_DIR)/usr/share/wayland-protocols" LVGL_DIR=lvgl
endef

define D2_SPIKE_LVGL_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/app/settings-lvgl $(TARGET_DIR)/usr/libexec/d2-spike/settings-lvgl
	$(INSTALL) -D -m 0755 $(@D)/app/spike-lvgl $(TARGET_DIR)/usr/bin/spike-lvgl
endef

$(eval $(generic-package))
