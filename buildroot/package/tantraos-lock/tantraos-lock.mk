TANTRAOS_LOCK_VERSION = 0.1
TANTRAOS_LOCK_SITE = $(BR2_EXTERNAL_TANTRAOS_PATH)/../userspace/lock
TANTRAOS_LOCK_SITE_METHOD = local
TANTRAOS_LOCK_DEPENDENCIES = libargon2

define TANTRAOS_LOCK_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D) \
		CC="$(TARGET_CC)" CFLAGS="$(TARGET_CFLAGS)" LDFLAGS="$(TARGET_LDFLAGS)"
endef

define TANTRAOS_LOCK_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/tantraos-pin $(TARGET_DIR)/usr/bin/tantraos-pin
	$(INSTALL) -D -m 0644 $(@D)/tantraos-pin.socket $(TARGET_DIR)/usr/lib/systemd/system/tantraos-pin.socket
	$(INSTALL) -D -m 0644 $(@D)/tantraos-pin@.service $(TARGET_DIR)/usr/lib/systemd/system/tantraos-pin@.service
	$(INSTALL) -D -m 0644 $(@D)/tantraos-storage.service $(TARGET_DIR)/usr/lib/systemd/system/tantraos-storage.service
	mkdir -p $(TARGET_DIR)/usr/lib/systemd/system/sysinit.target.wants
	ln -sf ../tantraos-storage.service $(TARGET_DIR)/usr/lib/systemd/system/sysinit.target.wants/tantraos-storage.service
	mkdir -p $(TARGET_DIR)/usr/lib/systemd/system/sockets.target.wants
	ln -sf ../tantraos-pin.socket $(TARGET_DIR)/usr/lib/systemd/system/sockets.target.wants/tantraos-pin.socket
endef

$(eval $(generic-package))
