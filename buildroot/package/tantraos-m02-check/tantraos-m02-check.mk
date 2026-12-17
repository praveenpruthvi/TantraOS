################################################################################
#
# tantraos-m02-check: the Galaxy M02's first-boot checklist and USB console
#
################################################################################

TANTRAOS_M02_CHECK_VERSION = 0.1
TANTRAOS_M02_CHECK_SITE = $(BR2_EXTERNAL_TANTRAOS_PATH)/../device/samsung-m02/check
TANTRAOS_M02_CHECK_SITE_METHOD = local

define TANTRAOS_M02_CHECK_BUILD_CMDS
	$(TARGET_CC) $(TARGET_CFLAGS) -Wall -Wextra $(TARGET_LDFLAGS) \
		-o $(@D)/tantraos-evtest $(@D)/tantraos-evtest.c
endef

define TANTRAOS_M02_CHECK_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/tantraos-evtest $(TARGET_DIR)/usr/bin/tantraos-evtest
	$(INSTALL) -D -m 0755 $(@D)/tantraos-check $(TARGET_DIR)/usr/bin/tantraos-check
	$(INSTALL) -D -m 0755 $(@D)/tantraos-usb-console $(TARGET_DIR)/usr/libexec/tantraos/usb-console
	for u in tantraos-check.service tantraos-check.timer tantraos-usb-console.service; do \
		$(INSTALL) -D -m 0644 $(@D)/$$u $(TARGET_DIR)/usr/lib/systemd/system/$$u || exit 1; \
	done
	mkdir -p $(TARGET_DIR)/usr/lib/systemd/system/timers.target.wants \
		$(TARGET_DIR)/usr/lib/systemd/system/multi-user.target.wants
	ln -sf ../tantraos-check.timer \
		$(TARGET_DIR)/usr/lib/systemd/system/timers.target.wants/tantraos-check.timer
	ln -sf ../tantraos-usb-console.service \
		$(TARGET_DIR)/usr/lib/systemd/system/multi-user.target.wants/tantraos-usb-console.service
endef

$(eval $(generic-package))
