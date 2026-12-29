################################################################################
#
# tantraos-vdec: video decoding with the phone's hardware (Galaxy M02)
#
################################################################################

TANTRAOS_VDEC_VERSION = 0.1
TANTRAOS_VDEC_SITE = $(BR2_EXTERNAL_TANTRAOS_PATH)/../userspace/vdec
TANTRAOS_VDEC_SITE_METHOD = local
TANTRAOS_VDEC_LICENSE = GPL-3.0
TANTRAOS_VDEC_DEPENDENCIES = host-pkgconf libhybris gstreamer1 gst1-plugins-base
# OpenMAX IL 1.1.2, the interface of the decoder's library
TANTRAOS_VDEC_EXTRA_DOWNLOADS = https://raw.githubusercontent.com/KhronosGroup/OpenMAX-IL-Registry/HEAD/api/1.1.2/OpenMAX_IL_1_1_2_Header.zip
# MediaTek's and Android's libraries, taken from the user's stock firmware (not in git)
TANTRAOS_VDEC_FW_DIR = $(BR2_EXTERNAL_TANTRAOS_PATH)/../dl/fw/m02-hybris

define TANTRAOS_VDEC_BUILD_CMDS
	$(UNZIP) -qo -d $(@D)/openmax $(TANTRAOS_VDEC_DL_DIR)/OpenMAX_IL_1_1_2_Header.zip
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D) CC="$(TARGET_CC)" CFLAGS="$(TARGET_CFLAGS)" \
		LDFLAGS="$(TARGET_LDFLAGS)" PKG_CONFIG="$(PKG_CONFIG_HOST_BINARY)" OPENMAX=openmax
endef

define TANTRAOS_VDEC_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/tantraos-vdecd $(TARGET_DIR)/usr/libexec/tantraos/tantraos-vdecd
	$(INSTALL) -D -m 0755 $(@D)/libgsttantravdec.so $(TARGET_DIR)/usr/lib/gstreamer-1.0/libgsttantravdec.so
	while read -r sum f; do \
		[ -f $(TANTRAOS_VDEC_FW_DIR)/$$f ] || { \
			echo "missing $(TANTRAOS_VDEC_FW_DIR)/$$f: run make m02-firmware" >&2; exit 1; }; \
		$(INSTALL) -D -m 0644 $(TANTRAOS_VDEC_FW_DIR)/$$f $(TARGET_DIR)/usr/lib/hybris/$$f || exit 1; \
	done < $(@D)/firmware.sha256
endef

define TANTRAOS_VDEC_INSTALL_INIT_SYSTEMD
	$(INSTALL) -D -m 0644 $(@D)/tantraos-vdec.socket $(TARGET_DIR)/usr/lib/systemd/system/tantraos-vdec.socket
	$(INSTALL) -D -m 0644 $(@D)/tantraos-vdec@.service $(TARGET_DIR)/usr/lib/systemd/system/tantraos-vdec@.service
	mkdir -p $(TARGET_DIR)/etc/systemd/system/sockets.target.wants
	ln -sf /usr/lib/systemd/system/tantraos-vdec.socket \
		$(TARGET_DIR)/etc/systemd/system/sockets.target.wants/tantraos-vdec.socket
endef

$(eval $(generic-package))
