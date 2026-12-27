TANTRAOS_DEVD_VERSION = 0.1
TANTRAOS_DEVD_SITE = $(BR2_EXTERNAL_TANTRAOS_PATH)/../userspace/devd
TANTRAOS_DEVD_SITE_METHOD = local
TANTRAOS_DEVD_DEPENDENCIES = host-pkgconf systemd dbus
# made by tools/build-debian-base.sh, which needs QEMU and so runs outside Buildroot
TANTRAOS_DEVD_DEBIAN_ARCH = $(if $(BR2_aarch64),arm64,armhf)
TANTRAOS_DEVD_DEBIAN = $(BR2_EXTERNAL_TANTRAOS_PATH)/../dl/debian/tantraos-debian-$(TANTRAOS_DEVD_DEBIAN_ARCH).tar.xz

define TANTRAOS_DEVD_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D) \
		CC="$(TARGET_CC)" CFLAGS="$(TARGET_CFLAGS)" LDFLAGS="$(TARGET_LDFLAGS)" \
		PKG_CONFIG="$(PKG_CONFIG_HOST_BINARY)"
endef

define TANTRAOS_DEVD_INSTALL_TARGET_CMDS
	@test -f $(TANTRAOS_DEVD_DEBIAN) || { \
		echo "No $(TANTRAOS_DEVD_DEBIAN): run tools/build-debian-base.sh $(TANTRAOS_DEVD_DEBIAN_ARCH) KERNEL" >&2; exit 1; }
	$(INSTALL) -D -m 0644 $(TANTRAOS_DEVD_DEBIAN) $(TARGET_DIR)/usr/share/tantraos/debian.tar.xz
	$(INSTALL) -D -m 0755 $(@D)/tantraos-devd $(TARGET_DIR)/usr/bin/tantraos-devd
	$(INSTALL) -D -m 0755 $(@D)/tantraos-dev-shell $(TARGET_DIR)/usr/bin/tantraos-dev-shell
	$(INSTALL) -D -m 0755 $(@D)/tantraos-dev-setup $(TARGET_DIR)/usr/lib/tantraos/tantraos-dev-setup
	$(INSTALL) -D -m 0644 $(@D)/org.tantraos.Developer.conf \
		$(TARGET_DIR)/usr/share/dbus-1/system.d/org.tantraos.Developer.conf
	$(INSTALL) -D -m 0644 $(@D)/tantraos-debian.service \
		$(TARGET_DIR)/usr/lib/systemd/system/tantraos-debian.service
	$(INSTALL) -D -m 0644 $(@D)/tantraos-devd.service \
		$(TARGET_DIR)/usr/lib/systemd/system/tantraos-devd.service
	mkdir -p $(TARGET_DIR)/usr/lib/systemd/system/multi-user.target.wants
	ln -sf ../tantraos-devd.service \
		$(TARGET_DIR)/usr/lib/systemd/system/multi-user.target.wants/tantraos-devd.service
	for c in apt apt-get sudo yum dnf; do \
		$(INSTALL) -D -m 0755 $(@D)/apt-hint $(TARGET_DIR)/usr/bin/$$c || exit 1; \
	done
endef

$(eval $(generic-package))
