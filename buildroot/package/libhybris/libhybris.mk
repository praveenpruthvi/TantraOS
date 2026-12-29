################################################################################
#
# libhybris: loads a phone's own Android libraries (its loader only)
#
################################################################################

LIBHYBRIS_VERSION = 7079712a42ea2754adf747e70c6cc75764c8596e
LIBHYBRIS_SITE = $(call github,libhybris,libhybris,$(LIBHYBRIS_VERSION))
LIBHYBRIS_LICENSE = Apache-2.0
LIBHYBRIS_LICENSE_FILES = LICENSE.Apache2
LIBHYBRIS_SUBDIR = hybris
LIBHYBRIS_AUTORECONF = YES
LIBHYBRIS_INSTALL_STAGING = YES
LIBHYBRIS_DEPENDENCIES = host-pkgconf

# Android 11's headers, as collected by Halium
LIBHYBRIS_HEADERS_VERSION = 217a38e92cc64a96b4d1ac7469f30827d84485d3
LIBHYBRIS_EXTRA_DOWNLOADS = $(call github,Halium,android-headers,$(LIBHYBRIS_HEADERS_VERSION))/android-headers-$(LIBHYBRIS_HEADERS_VERSION).tar.gz

define LIBHYBRIS_EXTRACT_HEADERS
	mkdir -p $(@D)/android-headers
	$(TAR) xzf $(LIBHYBRIS_DL_DIR)/android-headers-$(LIBHYBRIS_HEADERS_VERSION).tar.gz \
		-C $(@D)/android-headers --strip-components=1
endef
LIBHYBRIS_POST_EXTRACT_HOOKS += LIBHYBRIS_EXTRACT_HEADERS

LIBHYBRIS_CONF_OPTS = \
	--enable-arch=arm \
	--with-android-headers=$(@D)/android-headers \
	--with-default-hybris-ld-library-path=/usr/lib/hybris/vendor/lib:/usr/lib/hybris/system/lib

# common/ is the loader; q/ in it reads Android 10 and 11 libraries
LIBHYBRIS_MAKE_LOADER = $(TARGET_MAKE_ENV) $(MAKE) -C $(@D)/hybris/common SUBDIRS=q

define LIBHYBRIS_BUILD_CMDS
	$(LIBHYBRIS_MAKE_LOADER)
endef

define LIBHYBRIS_INSTALL_STAGING_CMDS
	$(LIBHYBRIS_MAKE_LOADER) DESTDIR=$(STAGING_DIR) install
endef

define LIBHYBRIS_INSTALL_TARGET_CMDS
	$(LIBHYBRIS_MAKE_LOADER) DESTDIR=$(TARGET_DIR) install
endef

$(eval $(autotools-package))
