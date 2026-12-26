################################################################################
#
# tantraos-appinstall: the app installer and the apps that come with the system
#
################################################################################

TANTRAOS_APPINSTALL_VERSION = 0.1
TANTRAOS_APPINSTALL_SITE = $(BR2_EXTERNAL_TANTRAOS_PATH)/../userspace/appinstall
TANTRAOS_APPINSTALL_SITE_METHOD = local
TANTRAOS_APPINSTALL_DEPENDENCIES = host-pkgconf nettle zlib

define TANTRAOS_APPINSTALL_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D) tantraos-app \
		CC="$(TARGET_CC)" CFLAGS="$(TARGET_CFLAGS)" LDFLAGS="$(TARGET_LDFLAGS)" \
		PKG_CONFIG="$(PKG_CONFIG_HOST_BINARY)"
endef

define TANTRAOS_APPINSTALL_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/tantraos-app $(TARGET_DIR)/usr/bin/tantraos-app
	$(INSTALL) -D -m 0644 $(@D)/tantraos-app-preinstall.service \
		$(TARGET_DIR)/usr/lib/systemd/system/tantraos-app-preinstall.service
	mkdir -p $(TARGET_DIR)/usr/lib/systemd/system/multi-user.target.wants
	ln -sf ../tantraos-app-preinstall.service \
		$(TARGET_DIR)/usr/lib/systemd/system/multi-user.target.wants/tantraos-app-preinstall.service
endef

# The packages are built apart from the system ("make apps", after a first
# system build made the SDK), so they are copied at every image build, not
# once with the package: a rebuilt app reaches the next image.
TANTRAOS_APPINSTALL_PREINSTALL = $(call qstrip,$(BR2_PACKAGE_TANTRAOS_APPINSTALL_PREINSTALL))
TANTRAOS_APPINSTALL_PACKAGES = $(call qstrip,$(BR2_PACKAGE_TANTRAOS_APPINSTALL_PACKAGES_DIR))
ifeq ($(TANTRAOS_APPINSTALL_PACKAGES),)
TANTRAOS_APPINSTALL_PACKAGES = $(BASE_DIR)/apps
endif
define TANTRAOS_APPINSTALL_COPY_PREINSTALL
	rm -rf $(TARGET_DIR)/usr/share/tantraos/preinstall
	mkdir -p $(TARGET_DIR)/usr/share/tantraos/preinstall
	for id in $(TANTRAOS_APPINSTALL_PREINSTALL); do \
		set -- $(TANTRAOS_APPINSTALL_PACKAGES)/$$id-*.tapp; \
		if [ ! -f "$$1" ]; then \
			printf '\n*** tantraos-appinstall: no package for %s in %s: run "make apps",\n*** then build the image again; it comes without %s\n\n' \
				$$id $(TANTRAOS_APPINSTALL_PACKAGES) $$id; \
			continue; \
		fi; \
		$(INSTALL) -m 0644 "$$1" $(TARGET_DIR)/usr/share/tantraos/preinstall/$$id.tapp || exit 1; \
	done
endef
TANTRAOS_APPINSTALL_TARGET_FINALIZE_HOOKS += TANTRAOS_APPINSTALL_COPY_PREINSTALL

$(eval $(generic-package))
