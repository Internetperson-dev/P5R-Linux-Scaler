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
wayland_client = dependency('wayland-client')
wayland_scanner = find_program('wayland-scanner')
xkbcommon = dependency('xkbcommon')
math = cc.find_library('m', required: false)
pixman = cc.find_library('pixman-1', required: true)
x11 = dependency('x11')

executable(
	'p5r-scaler',
	[
		'src/main.c',
		'src/gamepad.c',
		'src/steam_input.c',
		'src/xwm.c',
	],
	dependencies: [wlroots, wayland_server, xkbcommon, math, pixman, x11],
	c_args: ['-I' + wayland_protocols_include],
	include_directories: include_directories('.'),
	install: true,
)

executable(
	'p5r-test-pattern',
	'tools/test-pattern.c',
	dependencies: [x11],
)

# Small client that captures the compositor's own (already downscaled) output.
# Running it inside the nested display avoids screenshotting the host desktop.
screencopy_header = custom_target(
	'wlr-screencopy-header',
	input: 'protocol/wlr-screencopy-unstable-v1.xml',
	output: 'wlr-screencopy-unstable-v1-protocol.h',
	command: [
		wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@',
	],
)
screencopy_code = custom_target(
	'wlr-screencopy-code',
	input: 'protocol/wlr-screencopy-unstable-v1.xml',
	output: 'wlr-screencopy-unstable-v1-protocol.c',
	command: [
		wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@',
	],
)
executable(
	'p5r-screenshot',
	['tools/screenshot.c', screencopy_header, screencopy_code],
	dependencies: [wayland_client],
	include_directories: include_directories('.'),
)
