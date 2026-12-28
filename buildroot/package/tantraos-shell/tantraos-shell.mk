################################################################################
#
# tantraos-shell: not a package of its own. It is built inside Weston's source
# tree (it uses Weston's internal helpers, like kiosk-shell does), so this file
# only adds a hook to the weston package that copies the sources in.
#
# weston-patches/ holds fixes to Weston itself.
#
# After changing userspace/tantraos-shell, rebuild with: make weston-dirclean all
#
################################################################################

ifeq ($(BR2_PACKAGE_TANTRAOS_SHELL),y)
define TANTRAOS_SHELL_ADD_TO_WESTON
	$(APPLY_PATCHES) $(@D) $(BR2_EXTERNAL_TANTRAOS_PATH)/package/tantraos-shell/weston-patches \*.patch
	rm -rf $(@D)/tantraos-shell
	cp -a $(BR2_EXTERNAL_TANTRAOS_PATH)/../userspace/tantraos-shell $(@D)/tantraos-shell
	grep -q "subdir('tantraos-shell')" $(@D)/meson.build || \
		sed -i "s/^subdir('kiosk-shell')$$/subdir('kiosk-shell')\nsubdir('tantraos-shell')/" $(@D)/meson.build
	grep -q "subdir('tantraos-shell')" $(@D)/meson.build
endef
WESTON_POST_PATCH_HOOKS += TANTRAOS_SHELL_ADD_TO_WESTON
endif
