################################################################################
#
# tantraos-update: A/B slots, RAUC configuration, update service (M6)
#
################################################################################

TANTRAOS_UPDATE_VERSION = 0.1
TANTRAOS_UPDATE_SITE = $(BR2_EXTERNAL_TANTRAOS_PATH)/../update
TANTRAOS_UPDATE_SITE_METHOD = local
TANTRAOS_UPDATE_DEPENDENCIES = host-pkgconf systemd dbus rauc
# The keyring that update bundles must be signed for. Development builds
# use the key in update/keys; a release build points this at its own CA.
TANTRAOS_UPDATE_KEYRING = $(call qstrip,$(BR2_PACKAGE_TANTRAOS_UPDATE_KEYRING))
ifeq ($(TANTRAOS_UPDATE_KEYRING),)
TANTRAOS_UPDATE_KEYRING = $(BR2_EXTERNAL_TANTRAOS_PATH)/../update/keys/dev.cert.pem
endif

define TANTRAOS_UPDATE_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D) \
		CC="$(TARGET_CC)" CFLAGS="$(TARGET_CFLAGS)" LDFLAGS="$(TARGET_LDFLAGS)" \
		PKG_CONFIG="$(PKG_CONFIG_HOST_BINARY)"
endef

define TANTRAOS_UPDATE_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/tantraos-slot $(TARGET_DIR)/usr/bin/tantraos-slot
	$(INSTALL) -D -m 0755 $(@D)/tantraos-updated $(TARGET_DIR)/usr/bin/tantraos-updated
	$(INSTALL) -D -m 0755 $(@D)/tantraos-update $(TARGET_DIR)/usr/libexec/tantraos-update
	$(INSTALL) -D -m 0644 $(@D)/update.conf $(TARGET_DIR)/etc/tantraos/update.conf
	$(INSTALL) -D -m 0644 $(@D)/rauc/system.conf $(TARGET_DIR)/etc/rauc/system.conf
	$(INSTALL) -D -m 0644 $(TANTRAOS_UPDATE_KEYRING) $(TARGET_DIR)/etc/rauc/keyring.pem
	$(INSTALL) -D -m 0644 $(@D)/org.tantraos.Update1.conf \
		$(TARGET_DIR)/usr/share/dbus-1/system.d/org.tantraos.Update1.conf
	$(INSTALL) -D -m 0644 $(@D)/org.tantraos.Update1.service \
		$(TARGET_DIR)/usr/share/dbus-1/system-services/org.tantraos.Update1.service
	$(INSTALL) -D -m 0644 $(@D)/tantraos-updated.service \
		$(TARGET_DIR)/usr/lib/systemd/system/tantraos-updated.service
	# RAUC starts on demand (D-Bus activation), not at every boot
	rm -f $(TARGET_DIR)/usr/lib/systemd/system/rauc.service.d/buildroot-enable.conf
	rm -f $(TARGET_DIR)/etc/systemd/system/multi-user.target.wants/rauc.service
endef

$(eval $(generic-package))
