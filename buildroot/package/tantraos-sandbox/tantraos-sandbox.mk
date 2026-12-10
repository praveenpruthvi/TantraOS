TANTRAOS_SANDBOX_VERSION = 0.1
TANTRAOS_SANDBOX_SITE = $(BR2_EXTERNAL_TANTRAOS_PATH)/../userspace/sandbox
TANTRAOS_SANDBOX_SITE_METHOD = local

define TANTRAOS_SANDBOX_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D) \
		CC="$(TARGET_CC)" CFLAGS="$(TARGET_CFLAGS)" LDFLAGS="$(TARGET_LDFLAGS)"
endef

define TANTRAOS_SANDBOX_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/tantraos-confine $(TARGET_DIR)/usr/libexec/tantraos/tantraos-confine
	$(INSTALL) -D -m 0755 $(@D)/tantraos-app-run $(TARGET_DIR)/usr/libexec/tantraos/tantraos-app-run
endef

$(eval $(generic-package))
