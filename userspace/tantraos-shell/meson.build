# TantraOS shell: built inside the Weston source tree (Buildroot copies this
# directory into it; see buildroot/package/tantraos-shell/tantraos-shell.mk), so it
# can use Weston's internal helpers the same way kiosk-shell does.
tantraos_shell_xml = files('protocol/tantraos-shell-v1.xml')
tantraos_shell_server_protocol_h = custom_target(
	'tantraos-shell-v1-server-protocol.h',
	command: [ prog_scanner, 'server-header', '@INPUT@', '@OUTPUT@' ],
	input: tantraos_shell_xml,
	output: 'tantraos-shell-v1-server-protocol.h',
)
tantraos_shell_protocol_c = custom_target(
	'tantraos-shell-v1-protocol.c',
	command: [ prog_scanner, 'private-code', '@INPUT@', '@OUTPUT@' ],
	input: tantraos_shell_xml,
	output: 'tantraos-shell-v1-protocol.c',
)

srcs_shell_tantraos = [
	'kiosk-shell.c',
	'kiosk-shell-grab.c',
	'tantraos-home-gesture.c',
	'tantraos-shell-protocol.c',
	'tantraos-lock.c',
	tantraos_shell_server_protocol_h,
	tantraos_shell_protocol_c,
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
