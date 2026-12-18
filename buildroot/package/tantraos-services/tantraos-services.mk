TANTRAOS_SERVICES_VERSION = 0.1
TANTRAOS_SERVICES_SITE = $(BR2_EXTERNAL_TANTRAOS_PATH)/../userspace
TANTRAOS_SERVICES_SITE_METHOD = local

define TANTRAOS_SERVICES_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/services/tantraos-service-stub $(TARGET_DIR)/usr/libexec/tantraos/service-stub
	$(INSTALL) -D -m 0755 $(@D)/init/tantraos-data-setup $(TARGET_DIR)/usr/libexec/tantraos/data-setup
	$(INSTALL) -D -m 0644 $(@D)/init/tantraos-state.service $(TARGET_DIR)/usr/lib/systemd/system/tantraos-state.service
	$(INSTALL) -D -m 0755 $(BR2_EXTERNAL_TANTRAOS_PATH)/../tools/mem-budget.sh $(TARGET_DIR)/usr/bin/tantraos-mem-budget
	$(INSTALL) -D -m 0644 $(@D)/shell/weston.ini $(TARGET_DIR)/etc/xdg/weston/weston.ini
	$(INSTALL) -D -m 0644 $(@D)/init/seatd-tantraos.conf \
		$(TARGET_DIR)/usr/lib/systemd/system/seatd.service.d/tantraos.conf
	mkdir -p $(TARGET_DIR)/usr/lib/systemd/system/multi-user.target.wants
	for s in sensord netd telephonyd shell data-setup boot-ok; do \
		$(INSTALL) -D -m 0644 $(@D)/init/tantraos-$$s.service $(TARGET_DIR)/usr/lib/systemd/system/tantraos-$$s.service; \
		ln -sf ../tantraos-$$s.service $(TARGET_DIR)/usr/lib/systemd/system/multi-user.target.wants/tantraos-$$s.service; \
	done
endef

$(eval $(generic-package))
