project(
	'p5r-linux-scaler',
	'c',
	version: '0.1.0',
	license: 'MIT',
	default_options: [
		'c_std=c11',
		'warning_level=2',
	],
)

cc = meson.get_compiler('c')

add_project_arguments('-DWLR_USE_UNSTABLE', '-D_POSIX_C_SOURCE=200809L', language: 'c')

wlroots = dependency('wlroots-0.20')
wayland_protocols = dependency('wayland-protocols')
wayland_protocols_include = wayland_protocols.get_variable(pkgconfig: 'includedir')
wayland_server = dependency('wayland-server')
xkbcommon = dependency('xkbcommon')
math = cc.find_library('m', required: false)

executable(
	'p5r-scaler',
	'src/main.c',
	dependencies: [wlroots, wayland_server, xkbcommon, math],
	c_args: ['-I' + wayland_protocols_include],
	install: true,
)

x11 = dependency('x11', required: false)
if x11.found()
	executable(
		'p5r-test-pattern',
		'tools/test-pattern.c',
		dependencies: [x11],
	)
endif
