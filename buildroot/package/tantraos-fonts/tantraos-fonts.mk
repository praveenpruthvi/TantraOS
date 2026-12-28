################################################################################
#
# tantraos-fonts: fonts for India's scripts, emoji and CJK (tools/get-fonts.sh)
#
################################################################################

TANTRAOS_FONTS_VERSION = 1
TANTRAOS_FONTS_SITE = $(BR2_EXTERNAL_TANTRAOS_PATH)/../dl/fonts
TANTRAOS_FONTS_SITE_METHOD = local
TANTRAOS_FONTS_LICENSE = OFL-1.1 (Noto), Apache-2.0 (Droid Sans Fallback)
TANTRAOS_FONTS_LICENSE_FILES = fonts-noto-core.copyright fonts-noto-color-emoji.copyright fonts-droid-fallback.copyright
TANTRAOS_FONTS_DEPENDENCIES = fontconfig

define TANTRAOS_FONTS_BUILD_CMDS
	cd $(@D) && sha256sum -c --quiet $(TANTRAOS_FONTS_PKGDIR)/SHA256SUMS
endef

define TANTRAOS_FONTS_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0644 -t $(TARGET_DIR)/usr/share/fonts/tantraos $(@D)/*.ttf
	$(INSTALL) -D -m 0644 $(TANTRAOS_FONTS_PKGDIR)/60-tantraos.conf \
		$(TARGET_DIR)/etc/fonts/conf.d/60-tantraos.conf
endef

$(eval $(generic-package))
