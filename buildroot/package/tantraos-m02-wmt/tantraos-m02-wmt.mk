################################################################################
#
# tantraos-m02-wmt: MediaTek connectivity start-up and Wi-Fi power (Galaxy M02)
#
################################################################################

TANTRAOS_M02_WMT_VERSION = 0.1
TANTRAOS_M02_WMT_SITE = $(BR2_EXTERNAL_TANTRAOS_PATH)/../device/samsung-m02/connectivity
TANTRAOS_M02_WMT_SITE_METHOD = local
TANTRAOS_M02_WMT_LICENSE = GPL-2.0
# MediaTek's firmware, and the AW8896 speaker amplifier's, taken from the user's stock firmware (not in git)
TANTRAOS_M02_WMT_FW_DIR = $(BR2_EXTERNAL_TANTRAOS_PATH)/../dl/fw/m02-firmware
TANTRAOS_M02_WMT_FW_FILES = WIFI_RAM_CODE_6755 ROMv2_lm_patch_1_0_hdr.bin \
	ROMv2_lm_patch_1_1_hdr.bin WMT_SOC.cfg WIFI \
	aw8896_reg.bin aw8896_fw_e.bin aw8896_cfg.bin

define TANTRAOS_M02_WMT_BUILD_CMDS
	$(TARGET_CC) $(TARGET_CFLAGS) $(TARGET_LDFLAGS) -Wall -Wextra \
		-o $(@D)/tantraos-wmt $(@D)/tantraos-wmt.c
endef

define TANTRAOS_M02_WMT_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/tantraos-wmt $(TARGET_DIR)/usr/sbin/tantraos-wmt
	$(INSTALL) -D -m 0644 $(@D)/tantraos-wmt.service \
		$(TARGET_DIR)/usr/lib/systemd/system/tantraos-wmt.service
	$(INSTALL) -D -m 0644 $(@D)/tantraos-wifi-power.service \
		$(TARGET_DIR)/usr/lib/systemd/system/tantraos-wifi-power.service
	for f in $(TANTRAOS_M02_WMT_FW_FILES); do \
		[ -f $(TANTRAOS_M02_WMT_FW_DIR)/$$f ] || { \
			echo "missing $(TANTRAOS_M02_WMT_FW_DIR)/$$f: run make m02-firmware" >&2; exit 1; }; \
		$(INSTALL) -D -m 0644 $(TANTRAOS_M02_WMT_FW_DIR)/$$f $(TARGET_DIR)/lib/firmware/$$f; \
	done
	# the Wi-Fi driver opens /vendor/firmware/WIFI_RAM_CODE_<chip> by name
	mkdir -p $(TARGET_DIR)/vendor
	ln -sfn /lib/firmware $(TARGET_DIR)/vendor/firmware
endef

define TANTRAOS_M02_WMT_INSTALL_INIT_SYSTEMD
	mkdir -p $(TARGET_DIR)/etc/systemd/system/multi-user.target.wants
	ln -sf /usr/lib/systemd/system/tantraos-wmt.service \
		$(TARGET_DIR)/etc/systemd/system/multi-user.target.wants/tantraos-wmt.service
	ln -sf /usr/lib/systemd/system/tantraos-wifi-power.service \
		$(TARGET_DIR)/etc/systemd/system/multi-user.target.wants/tantraos-wifi-power.service
endef

$(eval $(generic-package))
