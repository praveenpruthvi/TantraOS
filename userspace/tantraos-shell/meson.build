# TantraOS shell: built inside the Weston source tree (Buildroot copies this
# directory into it; see buildroot/package/tantraos-shell/tantraos-shell.mk), so it
# can use Weston's internal helpers the same way kiosk-shell does.
srcs_shell_tantraos = [
	'kiosk-shell.c',
	'kiosk-shell-grab.c',
	'tantraos-home-gesture.c',
	input_method_unstable_v1_server_protocol_h,
	input_method_unstable_v1_protocol_c,
]
deps_shell_tantraos = [
	dep_libm,
	dep_libexec_weston,
	dep_libshared,
	dep_libweston_public,
]
plugin_shell_tantraos = shared_library(
	'tantraos-shell',
	srcs_shell_tantraos,
	include_directories: common_inc,
	dependencies: deps_shell_tantraos,
	name_prefix: '',
	install: true,
	install_dir: dir_module_weston,
	install_rpath: '$ORIGIN'
)
env_modmap += 'tantraos-shell.so=@0@;'.format(plugin_shell_tantraos.full_path())
