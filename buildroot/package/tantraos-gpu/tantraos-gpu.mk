################################################################################
#
# tantraos-gpu: drawing with the phone's graphics chip (Galaxy M02)
#
################################################################################

TANTRAOS_GPU_VERSION = 0.1
TANTRAOS_GPU_SITE = $(BR2_EXTERNAL_TANTRAOS_PATH)/../userspace/gpu
TANTRAOS_GPU_SITE_METHOD = local
TANTRAOS_GPU_LICENSE = GPL-3.0
# mesa3d: only for the EGL, OpenGL ES and GBM headers
TANTRAOS_GPU_DEPENDENCIES = host-python3 libhybris libdrm mesa3d
# PowerVR's and Android's libraries, taken from the user's stock firmware (not in git)
TANTRAOS_GPU_FW_DIR = $(BR2_EXTERNAL_TANTRAOS_PATH)/../dl/fw/m02-hybris
TANTRAOS_GPU_MAKE = $(TARGET_MAKE_ENV) $(MAKE) -C $(@D) CC="$(TARGET_CC)" \
	CFLAGS="$(TARGET_CFLAGS)" LDFLAGS="$(TARGET_LDFLAGS)" SYSROOT=$(STAGING_DIR)

define TANTRAOS_GPU_BUILD_CMDS
	$(TANTRAOS_GPU_MAKE)
endef

# The chip's own two files go where the kernel looks for firmware. The driver looks
# for its libraries under Android's names, /vendor/lib and /system.
define TANTRAOS_GPU_INSTALL_TARGET_CMDS
	$(TANTRAOS_GPU_MAKE) DESTDIR=$(TARGET_DIR) install
	while read -r sum f; do \
		[ -f $(TANTRAOS_GPU_FW_DIR)/$$f ] || { \
			echo "missing $(TANTRAOS_GPU_FW_DIR)/$$f: run make m02-firmware" >&2; exit 1; }; \
		case $$f in \
			vendor/firmware/*) to=$(TARGET_DIR)/lib/firmware/$${f##*/};; \
			*) to=$(TARGET_DIR)/usr/lib/hybris/$$f;; \
		esac; \
		$(INSTALL) -D -m 0644 $(TANTRAOS_GPU_FW_DIR)/$$f $$to || exit 1; \
	done < $(@D)/firmware.sha256
	mkdir -p $(TARGET_DIR)/vendor $(TARGET_DIR)/usr/lib/hybris/system
	ln -sfn /usr/lib/hybris/vendor/lib $(TARGET_DIR)/vendor/lib
	ln -sfn /usr/lib/hybris/system $(TARGET_DIR)/system
	ln -sfn ../vendor $(TARGET_DIR)/usr/lib/hybris/system/vendor
endef

define TANTRAOS_GPU_INSTALL_INIT_SYSTEMD
	mkdir -p $(TARGET_DIR)/etc/systemd/system/multi-user.target.wants
	ln -sf /usr/lib/systemd/system/tantraos-gpu-check.service \
		$(TARGET_DIR)/etc/systemd/system/multi-user.target.wants/tantraos-gpu-check.service
endef

$(eval $(generic-package))
