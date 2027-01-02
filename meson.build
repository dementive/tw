project(
	'tw', 'c',
	version: '0.1.0',
	license: 'MIT',
	license_files: 'LICENSE',
	meson_version: '>=1.3',
	default_options: [
		'c_std=c11',
		'warning_level=2',
		'b_ndebug=if-release',
		'b_pie=true',
	],
)

cc = meson.get_compiler('c')

# What makes a memory error harder to use, at no cost in memory or time that
# the budget test sees: stack probes and protectors, control-flow
# protection, relocations done and made read-only at start, checked copies
# (not under a sanitizer, which replaces them, and not unoptimized, where
# glibc cannot check). These reach tw's own code only, not the pinned
# subprojects', which are built as they come.
hardening = cc.get_supported_arguments([
	'-fstack-protector-strong',
	'-fstack-clash-protection',
	'-fcf-protection=full',
	'-Wformat-security',
])
if get_option('optimization') != '0' and get_option('b_sanitize') == 'none'
	hardening += ['-U_FORTIFY_SOURCE', '-D_FORTIFY_SOURCE=3']
endif
add_project_arguments(hardening, language: 'c')
add_project_link_arguments(
	cc.get_supported_link_arguments(['-Wl,-z,relro', '-Wl,-z,now', '-Wl,-z,noexecstack']),
	language: 'c',
)

add_project_arguments(
	'-D_POSIX_C_SOURCE=200809L',
	'-DWLR_USE_UNSTABLE',
	cc.get_supported_arguments([
		'-Wno-unused-parameter',
		'-Wshadow',
		'-Wvla',
		'-Wstrict-prototypes',
		'-Wmissing-prototypes',
		'-Wundef',
	]),
	language: 'c',
)

# wlroots breaks its API on every 0.x release, so tw targets exactly one:
# the pinned source in subprojects/wlroots, linked statically. With
# -Db_lto=true everything tw does not use (unused backends, renderers and
# protocols) is dropped from the binary, and no system update can change
# wlroots under an installed tw.
#
# The libraries below come from the system (docs/setup.md). Where one is
# missing or older than wlroots asks for, wlroots would fetch it from the
# latest commit through its own wrap files, unpinned, and build tw against
# that. Asking for each here first, at wlroots' own minimum and with no
# fallback, hands wlroots the system's copy or stops the build and names the
# package. The versions are those in subprojects/wlroots/meson.build and move
# with the wlroots pin. allow_fallback: false matters even without a fallback
# named: Meson falls back on its own to any wrap file named after the
# dependency, and it leaves redirects such as wayland-protocols.wrap in
# subprojects/.
dependency('libseat', version: '>=0.2.0', allow_fallback: false)
wayland_protos = dependency('wayland-protocols', version: '>=1.47',
	allow_fallback: false)
wayland_server = dependency('wayland-server', version: '>=1.24.0',
	allow_fallback: false)
wayland_scanner_dep = dependency('wayland-scanner', version: '>=1.24.0',
	native: true, allow_fallback: false)
dependency('libdrm', version: '>=2.4.129', allow_fallback: false)
xkbcommon = dependency('xkbcommon', version: '>=1.8.0', allow_fallback: false)
dependency('pixman-1', version: '>=0.43.0', allow_fallback: false)
# For HDR (src/hdr.c). The headers only: the loader is opened when a monitor
# first shows HDR, by a patch to wlroots, so tw starts and runs without it.
vulkan_headers = dependency('vulkan', version: '>=1.2.182', allow_fallback: false,
	).partial_dependency(compile_args: true, includes: true)

# libdisplay-info, with which wlroots reads what a monitor says about itself,
# is the one library under tw whose file name changes with its releases
# (libdisplay-info.so.3). A system update that brings the next one would
# leave an installed tw unable to start until it is built again. So it is
# built in as well, from a source pinned like wlroots'. Set up first, it is
# the one wlroots finds.
subproject(
	'libdisplay-info',
	default_options: ['default_library=static', 'werror=false'],
)
wlroots = subproject(
	'wlroots',
	version: ['>=0.20.0', '<0.21.0'],
	default_options: [
		'default_library=static',
		'werror=false',
		'examples=false',
		'xwayland=disabled',
		'xcb-errors=disabled',
		'backends=drm,libinput',
		'renderers=gles2,vulkan',
		'allocators=gbm',
		'session=enabled',
		'color-management=disabled',
		'libliftoff=disabled',
	],
).get_variable('wlroots')
# Meson patches what it fetches, not what an earlier tw had it fetch before
# the patches were there. A copy without one of them is refused: any program
# could end the session. A file of each patch says whether it is in.
foreach patched : [
	'xdg_shell/wlr_xdg_popup.c',
	'wlr_output_management_v1.c',
	'wlr_color_management_v1.c',
]
	if run_command('grep', '-qF', '// tw: ',
			meson.project_source_root() / 'subprojects/wlroots/types' / patched,
			check: false).returncode() != 0
		error('subprojects/wlroots lacks tw\'s patches: run "meson subprojects update --reset wlroots" ' +
			'in tw\'s directory, then build again')
	endif
endforeach
# A build directory keeps the options wlroots had when it was set up.
if not subproject('wlroots').get_variable('features')['vulkan-renderer']
	error('this build directory builds wlroots without Vulkan, which HDR needs. Run "meson configure ' +
		meson.project_build_root() + ' -Dwlroots:renderers=gles2,vulkan", then build again')
endif

# md4c, with which tw-view reads Markdown, is small and changes its interface
# between releases, and is not otherwise on every system: built in, from a
# pinned source like the two above.
md4c = subproject('md4c', default_options: ['werror=false']).get_variable('md4c_dep')

wayland_client = dependency('wayland-client')
libinput = dependency('libinput') # touchpad settings
libudev = dependency('libudev')   # the power cable; wlroots uses it already
# To free Mesa's shader compiler once wlroots' shaders are built; wlroots
# uses both already.
egl = dependency('egl')
glesv2 = dependency('glesv2')
libm = cc.find_library('m')
# How bright a monitor gets, for HDR (src/hdr.c); wlroots uses it already.
display_info = dependency('libdisplay-info')

# --- Protocols ---------------------------------------------------------------

wayland_scanner = find_program(
	wayland_scanner_dep.get_variable('wayland_scanner'),
	native: true,
)

wl_protocol_dir = wayland_protos.get_variable('pkgdatadir')

# The wlr and virtual-keyboard protocols are not part of wayland-protocols, so
# their XML is kept in protocols/ (copied from the pinned wlroots).
protocols = {
	'xdg-shell': wl_protocol_dir / 'stable/xdg-shell/xdg-shell.xml',
	'ext-session-lock-v1': wl_protocol_dir / 'staging/ext-session-lock/ext-session-lock-v1.xml',
	'idle-inhibit-unstable-v1': wl_protocol_dir / 'unstable/idle-inhibit/idle-inhibit-unstable-v1.xml',
	'keyboard-shortcuts-inhibit-unstable-v1': wl_protocol_dir / 'unstable/keyboard-shortcuts-inhibit/keyboard-shortcuts-inhibit-unstable-v1.xml',
	'xdg-activation-v1': wl_protocol_dir / 'staging/xdg-activation/xdg-activation-v1.xml',
	'viewporter': wl_protocol_dir / 'stable/viewporter/viewporter.xml',
	'fractional-scale-v1': wl_protocol_dir / 'staging/fractional-scale/fractional-scale-v1.xml',
	'pointer-constraints-unstable-v1': wl_protocol_dir / 'unstable/pointer-constraints/pointer-constraints-unstable-v1.xml',
	'relative-pointer-unstable-v1': wl_protocol_dir / 'unstable/relative-pointer/relative-pointer-unstable-v1.xml',
	'cursor-shape-v1': wl_protocol_dir / 'staging/cursor-shape/cursor-shape-v1.xml',
	'tablet-v2': wl_protocol_dir / 'stable/tablet/tablet-v2.xml',
	'xdg-foreign-unstable-v2': wl_protocol_dir / 'unstable/xdg-foreign/xdg-foreign-unstable-v2.xml',
	'content-type-v1': wl_protocol_dir / 'staging/content-type/content-type-v1.xml',
	'color-management-v1': wl_protocol_dir / 'staging/color-management/color-management-v1.xml',
	'tearing-control-v1': wl_protocol_dir / 'staging/tearing-control/tearing-control-v1.xml',
	'ext-data-control-v1': wl_protocol_dir / 'staging/ext-data-control/ext-data-control-v1.xml',
	'xdg-output-unstable-v1': wl_protocol_dir / 'unstable/xdg-output/xdg-output-unstable-v1.xml',
	'single-pixel-buffer-v1': wl_protocol_dir / 'staging/single-pixel-buffer/single-pixel-buffer-v1.xml',
	'ext-foreign-toplevel-list-v1': wl_protocol_dir / 'staging/ext-foreign-toplevel-list/ext-foreign-toplevel-list-v1.xml',
	'ext-image-capture-source-v1': wl_protocol_dir / 'staging/ext-image-capture-source/ext-image-capture-source-v1.xml',
	'linux-dmabuf-v1': wl_protocol_dir / 'stable/linux-dmabuf/linux-dmabuf-v1.xml',
	'ext-image-copy-capture-v1': wl_protocol_dir / 'staging/ext-image-copy-capture/ext-image-copy-capture-v1.xml',
	'wlr-layer-shell-unstable-v1': 'protocols/wlr-layer-shell-unstable-v1.xml',
	'virtual-keyboard-unstable-v1': 'protocols/virtual-keyboard-unstable-v1.xml',
	'wlr-data-control-unstable-v1': 'protocols/wlr-data-control-unstable-v1.xml',
	'wlr-virtual-pointer-unstable-v1': 'protocols/wlr-virtual-pointer-unstable-v1.xml',
	'wlr-output-management-unstable-v1': 'protocols/wlr-output-management-unstable-v1.xml',
	# tw's own: the windows and workspaces, for tw-control's list, tw-shot and tw-clip.
	'tw-windows-v1': 'protocols/tw-windows-v1.xml',
	# tw's own: what tw-agent works in the user's windows with.
	'tw-agent-v1': 'protocols/tw-agent-v1.xml',
	'primary-selection-unstable-v1': wl_protocol_dir / 'unstable/primary-selection/primary-selection-unstable-v1.xml',
}
server_header = {}
client_header = {}
protocol_code = {}
foreach name, xml : protocols
	server_header += {name: custom_target(
		name + '-protocol.h',
		input: xml,
		output: name + '-protocol.h',
		command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
	)}
	client_header += {name: custom_target(
		name + '-client-protocol.h',
		input: xml,
		output: name + '-client-protocol.h',
		command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
	)}
	protocol_code += {name: custom_target(
		name + '-protocol.c',
		input: xml,
		output: name + '-protocol.c',
		command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
	)}
endforeach

# --- The compositor ----------------------------------------------------------

tw = executable(
	'tw',
	'src/main.c',
	'src/output.c',
	'src/hdr.c',
	'src/layer.c',
	'src/window.c',
	'src/strip.c',
	'src/input.c',
	'src/clipboard.c',
	'src/idle.c',
	'src/graphics.c',
	'src/lock.c',
	'src/power.c',
	'src/x11.c',
	'src/layout.c',
	'src/agent.c',
	'src/agent_input.c',
	'src/agent_clip.c',
	'src/agent_look.c',
	'src/agent_note.c',
	# wlroots' layer-shell header includes this generated one.
	server_header['wlr-layer-shell-unstable-v1'],
	server_header['tw-windows-v1'],
	protocol_code['tw-windows-v1'],
	server_header['xdg-shell'],
	server_header['tw-agent-v1'],
	protocol_code['tw-agent-v1'],
	server_header['primary-selection-unstable-v1'],
	dependencies: [
		wlroots, wayland_server, xkbcommon, libinput, libudev, egl, glesv2, libm,
		display_info, vulkan_headers,
	],
	install: true,
)

# --- What is installed with it ---------------------------------------------------

bindir = get_option('bindir')
libexecdir = get_option('libexecdir')
datadir = get_option('datadir')
# systemd, udev and modprobe read these under the prefix too (/usr/local/lib).
systemd_system_dir = get_option('prefix') / 'lib/systemd/system'
systemd_user_dir = get_option('prefix') / 'lib/systemd/user'
udev_rules_dir = get_option('prefix') / 'lib/udev/rules.d'
modprobe_dir = get_option('prefix') / 'lib/modprobe.d'
paths = {
	'bindir': get_option('prefix') / bindir,
	'libexecdir': get_option('prefix') / libexecdir,
	'conf': modprobe_dir / 'tw-bluetooth.conf',
}

# The session: what the login screen lists, and what a console login types.
install_data('data/tw-session', install_dir: bindir, install_mode: 'rwxr-xr-x')
# Says which of tw's programs a system update left without a library: at
# login (tw-session), and after pacman has upgraded or removed packages. The
# hook is outside the prefix, where pacman reads them.
install_data('data/tw-check', install_dir: bindir, install_mode: 'rwxr-xr-x')
configure_file(
	input: 'data/tw.hook.in',
	output: '90-tw.hook',
	configuration: {'bindir': get_option('prefix') / bindir},
	install: true,
	install_dir: '/etc/pacman.d/hooks',
)
# Before pacman changes anything, tries it on tw: builds and tests against the
# new packages, stops pacman if that breaks tw, and installs the rebuilt tw
# afterwards. It keeps a copy of the source to build from (post-install.sh).
foreach name : ['tw-gate', 'tw-gate-run']
	install_data('data' / name, install_dir: libexecdir, install_mode: 'rwxr-xr-x')
endforeach
foreach name : [
	['tw-gate-removing.hook.in', '19-tw-gate-removing.hook'],
	['tw-gate.hook.in', '20-tw-gate.hook'],
	['tw-gate-install.hook.in', '85-tw-gate-install.hook'],
]
	configure_file(
		input: 'data' / name[0],
		output: name[1],
		configuration: {'libexecdir': get_option('prefix') / libexecdir},
		install: true,
		install_dir: '/etc/pacman.d/hooks',
	)
endforeach
configure_file(
	input: 'data/tw.desktop.in',
	output: 'tw.desktop',
	configuration: paths,
	install: true,
	install_dir: datadir / 'wayland-sessions',
)
# Tells xdg-desktop-portal which backends to use in a tw session.
install_data('data/tw-portals.conf', install_dir: datadir / 'xdg-desktop-portal')
# The line added to the accessibility bus's unit, which keeps the session
# bus from starting it in a session that tw-session told to leave it alone.
install_data(
	'data/tw-a11y.conf',
	rename: 'tw.conf',
	install_dir: systemd_user_dir / 'at-spi-dbus-bus.service.d',
)
# What logind does with the power key (nothing at a short press, which a
# desktop would otherwise have taken over), the sleep keys and the lid
# (nothing: a machine that sleeps is sent there by tw, src/idle.c).
install_data(
	'data/tw-logind.conf',
	rename: 'tw.conf',
	install_dir: get_option('prefix') / 'lib/systemd/logind.conf.d',
)

# Four commands that need root for what they do, each built the same way:
# the command itself, a root helper, the system unit that runs the helper,
# and the polkit rule that lets the user start that unit.
#   tw-gpu        keeps a laptop's NVIDIA GPU off until a program wants it
#   tw-power      sets the power profile when the power cable goes in or out
#   tw-model      keeps the language model off the graphics card during games
#   tw-bluetooth  keeps Bluetooth off until asked for
# Each does nothing on a machine without the hardware it is about.
root_commands = ['gpu', 'power', 'model']
if get_option('bluetooth')
	root_commands += 'bluetooth'
endif
foreach name : root_commands
	install_data('data/tw-' + name, install_dir: bindir, install_mode: 'rwxr-xr-x')
	install_data('data/tw-' + name + '-root', install_dir: libexecdir, install_mode: 'rwxr-xr-x')
	configure_file(
		input: 'data/tw-' + name + '@.service.in',
		output: 'tw-' + name + '@.service',
		configuration: paths,
		install: true,
		install_dir: systemd_system_dir,
	)
	install_data(
		'data/tw-' + name + '.rules',
		rename: '50-tw-' + name + '.rules',
		install_dir: datadir / 'polkit-1/rules.d',
	)
endforeach

# The language model also lets go of the graphics card before the machine sleeps.
configure_file(
	input: 'data/tw-model-sleep.service.in',
	output: 'tw-model-sleep.service',
	configuration: paths,
	install: true,
	install_dir: systemd_system_dir,
)
install_symlink(
	'tw-model-sleep.service',
	pointing_to: '../tw-model-sleep.service',
	install_dir: systemd_system_dir / 'sleep.target.wants',
)

# Lets the NVIDIA GPU power down once its driver is gone, and a laptop's
# built-in keyboard sleep between keys.
udev_rules = {'gpu': 'data/tw-gpu-udev.rules', 'keyboard': 'data/tw-keyboard.rules'}
if get_option('bluetooth')
	# What keeps the adapter's driver from loading as the machine starts, the
	# timer that switches Bluetooth off again when nothing is connected, the
	# line that keeps the system bus from starting the Bluetooth service
	# while Bluetooth is off, and the udev rules that start that timer and
	# let a driverless adapter sleep.
	install_data('data/tw-bluetooth.conf', install_dir: modprobe_dir)
	install_data('data/tw-bluetooth-idle.timer', install_dir: systemd_system_dir)
	install_data(
		'data/tw-bluetooth-service.conf',
		rename: 'tw-bluetooth.conf',
		install_dir: systemd_system_dir / 'bluetooth.service.d',
	)
	udev_rules += {'bluetooth': 'data/tw-bluetooth-udev.rules'}
endif
if get_option('thunderbolt')
	# Lets a Thunderbolt device in as it is plugged in, where the kernel
	# protects its memory from such devices: a dock without boltd.
	udev_rules += {'thunderbolt': 'data/tw-thunderbolt.rules'}
endif
foreach name, file : udev_rules
	install_data(file, rename: '72-tw-' + name + '.rules', install_dir: udev_rules_dir)
endforeach


# --- tw's apps --------------------------------------------------------------

# Programs in apps/ that run only while they are needed, and draw their text
# with fontconfig and FreeType through apps/common/draw.c, loaded only while
# they show something. Without those two, neither is built.
fontconfig = dependency('fontconfig', required: get_option('notify').enabled())
freetype = dependency('freetype2', required: get_option('notify').enabled())
libpng = dependency('libpng', version: '>=1.6')
libdl = cc.find_library('dl', required: false)

bus_sources = files('apps/common/bus.c', 'apps/common/dbus.c', 'apps/common/say.c')
rules_sources = files('apps/agent/rules.c', 'apps/agent/shell.c', 'apps/common/json.c')
capture_sources = files(
	'apps/common/choice.c',
	'apps/common/session.c',
	'apps/common/snapshot.c',
	'apps/common/white.c',
	'apps/shot/copy.c',
	'apps/common/once.c',
	'apps/common/file.c',
	'apps/common/path.c',
	'apps/common/seat.c',
)
box_sources = files(
	'apps/common/keys.c',
	'apps/common/surface.c',
	'apps/common/seat.c',
	'apps/common/box.c',
	'apps/common/draw.c',
)
window_sources = files(
	'apps/common/surface.c',
	'apps/common/win.c',
	'apps/common/draw.c',
	'apps/common/ui.c',
	'apps/common/image.c',
)
markdown_sources = files('apps/view/markdown.c', 'apps/view/mdlive.c', 'apps/view/highlight.c')
mesh_sources = files('apps/view/mesh.c', 'apps/common/json.c')
drawing_sources = files('apps/view/dxf.c', 'apps/view/load.c')
viewer_protocol = files('apps/view/proto.c')

# The screen's and the keyboard's light, for tw's keys: read from /sys, set by
# asking logind.
tw_light = executable(
	'tw-light',
	bus_sources,
	'apps/light/main.c',
	'apps/light/light.c',
	'apps/light/set.c',
	include_directories: ['apps/common', 'apps/light'],
	install: true,
)

# tw-sleep: sends the machine to sleep while nobody is there, for tw, on the
# machines that may (src/machines.h).
tw_sleep = executable(
	'tw-sleep',
	bus_sources,
	'apps/sleep/sleep.c',
	include_directories: 'apps/common',
	install: true,
)

# tw-agent: between a desktop agent, tw and Firefox (docs/agent.md). The second one
# is for the tests: it takes a Firefox from another place, and frees what it had.
agent_sources = files(
	'apps/agent/main.c',
	'apps/agent/channel.c',
	'apps/agent/hands.c',
	'apps/agent/native.c',
	'apps/agent/page.c',
	'apps/agent/picture.c',
	'apps/agent/point.c',
	'apps/agent/work.c',
	'apps/agent/show.c',
	'apps/agent/helper.c',
	'apps/common/file.c',
	'apps/common/mime.c',
	'apps/common/path.c',
	'apps/shot/encode.c',
) + bus_sources + rules_sources

agent_programs = {}
foreach name, args : {'tw-agent': [], 'tw-agent-tested': ['-DTW_AGENT_TESTING']}
	agent_programs += {name: executable(
		name,
		agent_sources,
		client_header['tw-agent-v1'],
		protocol_code['tw-agent-v1'],
		client_header['tw-windows-v1'],
		protocol_code['tw-windows-v1'],
		include_directories: 'apps/common',
		c_args: args,
		dependencies: [libm, wayland_client, xkbcommon, libpng, dependency('threads')],
		install: args.length() == 0,
	)}
endforeach
# The add-on lies among Firefox's own files, unsigned, where Arch's Firefox takes one from:
# every profile has it at its next start, and an update of Firefox leaves it. Beside it,
# what tells Firefox which program the add-on may talk to.
firefox_dir = get_option('firefox_dir')
firefox_hosts_dir = '/usr/lib/mozilla/native-messaging-hosts'
agent_addon = custom_target(
	'tw-agent-addon',
	input: ['apps/agent/firefox/pack.py', 'apps/agent/firefox/manifest.json', 'apps/agent/firefox/back.js', 'apps/agent/firefox/pointing.js',
		'apps/agent/firefox/page.js', 'apps/agent/firefox/what.js', 'apps/agent/firefox/inspect.js', 'apps/agent/firefox/point.js', 'apps/agent/firefox/show.js'],
	output: 'tw-agent@tw.xpi',
	command: [find_program('python3'), '@INPUT0@', '@OUTPUT@'],
	build_by_default: true,
	install: firefox_dir != '',
	install_dir: firefox_dir / 'browser/extensions',
)
configure_file(
	input: 'apps/agent/firefox/tw_agent.json.in',
	output: 'tw_agent.json',
	configuration: paths,
	install: firefox_dir != '',
	install_dir: firefox_hosts_dir,
)

# tw-shot: pictures of the screen, for the Print keys. Draws no text, so that
# the quick ones wait for no font: what does is tw-shot-edit, below.
shot_sources = files(
	'apps/shot/screens.c',
	'apps/shot/veil.c',
	'apps/shot/choose.c',
	'apps/shot/grab.c',
	'apps/shot/pick.c',
	'apps/shot/encode.c',
	'apps/shot/save.c',
	'apps/shot/take.c',
	'apps/common/keys.c',
	'apps/common/say.c',
) + capture_sources

shot_protocols = [
	client_header['color-management-v1'],
	protocol_code['color-management-v1'],
	client_header['tw-windows-v1'],
	protocol_code['tw-windows-v1'],
	client_header['single-pixel-buffer-v1'],
	protocol_code['single-pixel-buffer-v1'],
	client_header['ext-image-capture-source-v1'],
	protocol_code['ext-image-capture-source-v1'],
	protocol_code['ext-foreign-toplevel-list-v1'],
	client_header['ext-image-copy-capture-v1'],
	protocol_code['ext-image-copy-capture-v1'],
	client_header['ext-data-control-v1'],
	protocol_code['ext-data-control-v1'],
	client_header['wlr-virtual-pointer-unstable-v1'],
	protocol_code['wlr-virtual-pointer-unstable-v1'],
	client_header['xdg-output-unstable-v1'],
	protocol_code['xdg-output-unstable-v1'],
]
tw_shot = executable(
	'tw-shot',
	'apps/shot/shot.c',
	shot_sources,
	shot_protocols,
	client_header['wlr-layer-shell-unstable-v1'],
	protocol_code['wlr-layer-shell-unstable-v1'],
	protocol_code['xdg-shell'],
	client_header['viewporter'],
	protocol_code['viewporter'],
	client_header['cursor-shape-v1'],
	protocol_code['cursor-shape-v1'],
	protocol_code['tablet-v2'],
	include_directories: 'apps/common',
	dependencies: [libm, wayland_client, xkbcommon, libpng],
	install: true,
)

# tw-clip: a video of the screen, for Mod and the Print key. ffmpeg's libraries
# make it, which tw-view's mpv has on the system anyway.
clip_libraries = []
foreach package : ['libavcodec', 'libavfilter', 'libavformat', 'libavutil', 'libswscale']
	clip_libraries += dependency(package, required: get_option('clip'))
endforeach
build_clip = true
foreach library : clip_libraries
	build_clip = build_clip and library.found()
endforeach
tw_clip = disabler()
if build_clip
	tw_clip = executable(
		'tw-clip',
		capture_sources,
		bus_sources,
		'apps/clip/clip.c',
		'apps/clip/bright.c',
		'apps/clip/film.c',
		'apps/clip/mark.c',
		'apps/clip/plan.c',
		'apps/clip/sound.c',
		'apps/clip/take.c',
		'apps/light/set.c',
		'apps/common/proc.c',
		client_header['tw-windows-v1'],
		protocol_code['tw-windows-v1'],
		client_header['wlr-layer-shell-unstable-v1'],
		protocol_code['wlr-layer-shell-unstable-v1'],
		protocol_code['xdg-shell'],
		client_header['viewporter'],
		protocol_code['viewporter'],
		client_header['cursor-shape-v1'],
		protocol_code['cursor-shape-v1'],
		protocol_code['tablet-v2'],
		client_header['ext-image-capture-source-v1'],
		protocol_code['ext-image-capture-source-v1'],
		client_header['ext-foreign-toplevel-list-v1'],
		protocol_code['ext-foreign-toplevel-list-v1'],
		client_header['ext-image-copy-capture-v1'],
		protocol_code['ext-image-copy-capture-v1'],
		client_header['ext-data-control-v1'],
		protocol_code['ext-data-control-v1'],
		client_header['color-management-v1'],
		protocol_code['color-management-v1'],
		client_header['linux-dmabuf-v1'],
		protocol_code['linux-dmabuf-v1'],
		client_header['idle-inhibit-unstable-v1'],
		protocol_code['idle-inhibit-unstable-v1'],
		include_directories: ['apps/common', 'apps/shot', 'apps/light'],
		dependencies: [wayland_client, dependency('gbm'), dependency('libdrm'),
			dependency('threads'), libm] + clip_libraries,
		install: true,
	)
endif

apps_draw = fontconfig.found() and freetype.found()
build_notify = apps_draw and not get_option('notify').disabled()
app_protocols = [
	client_header['wlr-layer-shell-unstable-v1'],
	protocol_code['wlr-layer-shell-unstable-v1'],
	# The layer shell's code refers to xdg-shell's popups.
	protocol_code['xdg-shell'],
	client_header['viewporter'],
	protocol_code['viewporter'],
	client_header['fractional-scale-v1'],
	protocol_code['fractional-scale-v1'],
	client_header['xdg-activation-v1'],
	protocol_code['xdg-activation-v1'],
	client_header['cursor-shape-v1'],
	protocol_code['cursor-shape-v1'],
	client_header['idle-inhibit-unstable-v1'],
	protocol_code['idle-inhibit-unstable-v1'],
	client_header['content-type-v1'],
	protocol_code['content-type-v1'],
	# Cursor-shape's code refers to the tablet protocol's tools.
	protocol_code['tablet-v2'],
]

# tw-launch starts programs (Mod+D), and with --dmenu picks a screen or a
# window to share for xdg-desktop-portal-wlr.
tw_shot_edit = disabler()
tw_launch = disabler()
tw_monitors = disabler()
tw_control = disabler()
tw_lock = disabler()
tw_term = disabler()
tw_files = disabler()
tw_view = disabler()
# The formats tw-view reads with a library are options, each on unless it is
# turned off (meson.options): a library that is missing stops the build and
# is named, rather than leaving a viewer that has quietly lost a format.
view_codecs = []
view_libraries = {}
view_args = []
if apps_draw
	view_formats = {
		'jpeg': ['libjpeg'],
		'webp': ['libwebp', 'libwebpdemux'],
		'heif': ['libheif'],
		'raw': ['libraw'],
		'mpv': ['mpv'],
	}
	foreach format, packages : view_formats
		found = []
		all_found = true
		foreach package : packages
			one = dependency(package, required: get_option(format))
			all_found = all_found and one.found()
			found += one
		endforeach
		if all_found
			view_args += '-DHAVE_' + format.to_upper()
			view_libraries += {format: found}
		endif
	endforeach
	# giflib ships no pkg-config file.
	giflib = cc.find_library('gif', has_headers: 'gif_lib.h', required: get_option('gif'))
	if giflib.found()
		view_args += '-DHAVE_GIF'
		view_libraries += {'gif': [giflib]}
	endif
	# libpng and libjpeg keep their names from release to release and are
	# linked. The rest are each in a module of their own (apps/view/module.h).
	view_codecs += view_libraries.get('jpeg', [])
endif
view_module_dir = get_option('prefix') / get_option('libdir') / 'tw/view'
view_args_modules = view_args + ['-DVIEW_MODULE_DIR="' + view_module_dir + '"']
view_modules = []
view_modules_left = []
foreach format, parts : {
	'webp': ['view-webp', 'apps/view/modules/webp.c'],
	'gif': ['view-gif', 'apps/view/modules/gif.c'],
	'heif': ['view-heif', 'apps/view/modules/heif.c'],
	'raw': ['view-raw', 'apps/view/modules/raw.c'],
	'mpv': ['view-video', 'apps/view/video.c'],
}
	if view_libraries.has_key(format)
		view_modules += shared_module(
			parts[0],
			parts[1],
			include_directories: ['apps/view', 'apps/common'],
			c_args: view_args,
			dependencies: view_libraries[format] + [xkbcommon.partial_dependency(compile_args: true, includes: true)],
			name_prefix: '',
			install: true,
			install_dir: view_module_dir,
		)
	else
		view_modules_left += view_module_dir / parts[0] + '.so'
	endif
endforeach

# tw-shot-edit saves a JPEG where tw-view reads one.
shot_args = view_libraries.has_key('jpeg') ? ['-DHAVE_JPEG'] : []

if apps_draw
	# tw-shot-edit: the rest of tw-shot, which has words in it: the chooser for
	# the Print key, the scrolling capture and the editor.
	tw_shot_edit = executable(
		'tw-shot-edit',
		window_sources,
		'apps/shot/studio.c',
		'apps/shot/hud.c',
		'apps/shot/scroll.c',
		'apps/shot/stitch.c',
		'apps/shot/edit.c',
		'apps/shot/marks.c',
		shot_sources,
		client_header['xdg-shell'],
		shot_protocols,
		app_protocols,
		include_directories: 'apps/common',
		c_args: shot_args,
		dependencies: [wayland_client, xkbcommon, fontconfig, freetype, libpng, libm] +
			view_libraries.get('jpeg', []),
		install: true,
	)
	tw_launch = executable(
		'tw-launch',
		box_sources,
		'apps/common/file.c',
		'apps/common/say.c',
		'apps/common/proc.c',
		'apps/launch/launch.c',
		'apps/common/desktop.c',
		'apps/common/path.c',
		'apps/common/once.c',
		app_protocols,
		include_directories: 'apps/common',
		dependencies: [wayland_client, xkbcommon, fontconfig, freetype],
		install: true,
	)
	# tw-monitors turns screens on and off and sets their mode, scale and
	# place; tw runs it with --apply to put back what it kept.
	tw_monitors = executable(
		'tw-monitors',
		box_sources,
		'apps/common/file.c',
		'apps/common/say.c',
		'apps/monitors/monitors.c',
		'apps/monitors/ids.c',
		app_protocols,
		client_header['wlr-output-management-unstable-v1'],
		protocol_code['wlr-output-management-unstable-v1'],
		include_directories: 'apps/common',
		dependencies: [wayland_client, xkbcommon, fontconfig, freetype, libm],
		install: true,
	)
	# tw-control: Wi-Fi, Bluetooth, sound, light, battery, power mode and the
	# session in one box (Mod+Escape). Speaks D-Bus to iwd and BlueZ itself.
	tw_control = executable(
		'tw-control',
		box_sources,
		bus_sources,
		'apps/common/proc.c',
		'apps/control/control.c',
		'apps/common/once.c',
		'apps/control/parse.c',
		'apps/light/light.c',
		'apps/light/set.c',
		app_protocols,
		client_header['tw-windows-v1'],
		protocol_code['tw-windows-v1'],
		include_directories: ['apps/common', 'apps/light'],
		dependencies: [wayland_client, xkbcommon, fontconfig, freetype],
		install: true,
	)
	install_data('data/tw-control.desktop', install_dir: datadir / 'applications')
	install_data('data/tw-term.desktop', install_dir: datadir / 'applications')
	install_data('data/tw-files.desktop', install_dir: datadir / 'applications')
	install_data('data/tw-view.desktop', install_dir: datadir / 'applications')
	# Thumbnails of models and source for the shared cache (tw-files, Thunar).
	install_data('data/tw-view.thumbnailer', install_dir: datadir / 'thumbnailers')
	# So that the launcher offers it, as "Monitors"; only in a tw session.
	install_data('data/tw-monitors.desktop', install_dir: datadir / 'applications')
	vterm = subproject('libvterm', default_options: ['werror=false', 'warning_level=0']).get_variable('vterm_dep')
	install_data('data/libvterm.LICENSE', install_dir: datadir / 'licenses/tw-term')
	tw_term = executable(
		'tw-term', 'apps/term/main.c', 'apps/term/screen.c', 'apps/term/row.c',
		'apps/term/wayland.c', 'apps/term/keyboard.c', 'apps/term/cluster.c', 'apps/common/proc.c',
		client_header['primary-selection-unstable-v1'], protocol_code['primary-selection-unstable-v1'],
		'apps/common/win.c', 'apps/common/surface.c', 'apps/common/draw.c',
		'apps/common/keys.c', 'apps/common/seat.c', 'apps/common/say.c',
		app_protocols, client_header['xdg-shell'],
		include_directories: 'apps/common',
		dependencies: [wayland_client, xkbcommon, fontconfig, freetype, vterm, dependency('harfbuzz')],
		install: true,
	)
	# tw-files: the file manager, laid out and behaving as Thunar does, with
	# its own folder, thumbnail and trash handling; no daemon.
	tw_files = executable(
		'tw-files',
		viewer_protocol,
		window_sources,
		'apps/common/say.c',
		'apps/common/proc.c',
		'apps/common/keys.c',
		'apps/common/seat.c',
		'apps/files/actions.c',
		'apps/files/apps.c',
		'apps/common/desktop.c',
		'apps/files/bookmarks.c',
		'apps/files/jump.c',
		'apps/files/files.c',
		'apps/files/fs.c',
		'apps/files/icons.c',
		'apps/common/format.c',
		'apps/common/fuzzy.c',
		'apps/files/look.c',
		'apps/common/mime.c',
		'apps/common/path.c',
		'apps/files/ops.c',
		'apps/files/popup.c',
		'apps/files/probe.c',
		'apps/files/quick.c',
		'apps/files/thumbs.c',
		'apps/common/file.c',
		'apps/common/trash.c',
		'apps/files/view.c',
		app_protocols,
		client_header['xdg-shell'],
		include_directories: 'apps/common',
		dependencies: [wayland_client, xkbcommon, fontconfig, freetype, libpng],
		install: true,
	)
	# tw-view: shows a file, in a window of its own or inside tw-files (its
	# Quick Look, over a socket and shared memory). What it can decode depends
	# on the libraries found; one that is not there only turns its format off.
	tw_view = executable(
		'tw-view',
		viewer_protocol,
		drawing_sources,
		mesh_sources,
		markdown_sources,
		window_sources,
		view_libraries.has_key('mpv') ? files('apps/view/videofiles.c') : [],
		'apps/common/say.c',
		'apps/common/proc.c',
		'apps/common/keys.c',
		'apps/common/seat.c',
		'apps/view/main.c',
		'apps/view/core.c',
		'apps/view/text.c',
		'apps/view/textfind.c',
		'apps/view/textedit.c',
		'apps/view/textmd.c',
		'apps/view/mdview.c',
		'apps/view/pic.c',
		'apps/view/module.c',
		'apps/view/thumb.c',
		'apps/view/model.c',
		'apps/view/drawing.c',
		'apps/view/reader.c',
		'apps/view/raster.c',
		'apps/view/decode.c',
		'apps/view/exif.c',
		'apps/common/buffer.c',
		'apps/common/mime.c',
		'apps/common/path.c',
		'apps/common/format.c',
		'apps/common/file.c',
		'apps/common/trash.c',
		app_protocols,
		client_header['xdg-shell'],
		include_directories: 'apps/common',
		c_args: view_args_modules,
		dependencies: [wayland_client, xkbcommon, fontconfig, freetype, libpng, libm, libdl, md4c] + view_codecs,
		# The modules call back into the viewer.
		export_dynamic: true,
		install: true,
	)
	# tw-lock: the lock screen, a client of ext-session-lock-v1. One lock
	# surface per screen and a box for the password; PAM checks it, the
	# machine's own stack (/etc/pam.d/login).
	pam = dependency('pam', version: '>=1.6.0')
	tw_lock = executable(
		'tw-lock',
		'apps/common/file.c',
		'apps/common/say.c',
		'apps/common/keys.c',
		'apps/common/seat.c',
		'apps/common/surface.c',
		'apps/lock/lock.c',
		'apps/common/draw.c',
		client_header['ext-session-lock-v1'],
		protocol_code['ext-session-lock-v1'],
		client_header['viewporter'],
		protocol_code['viewporter'],
		client_header['fractional-scale-v1'],
		protocol_code['fractional-scale-v1'],
		client_header['cursor-shape-v1'],
		protocol_code['cursor-shape-v1'],
		# Cursor-shape's code refers to the tablet protocol's tools.
		protocol_code['tablet-v2'],
		include_directories: 'apps/common',
		dependencies: [wayland_client, xkbcommon, fontconfig, freetype, pam],
		install: true,
	)
	# The screen-sharing portal picks a screen or a window through it. The
	# portal reads its settings only from /etc/xdg and ~/.config, so this is
	# installed outside tw's prefix, as the pacman hook is.
	install_data(
		'data/tw-portal-wlr.conf',
		rename: 'tw',
		install_dir: '/etc/xdg/xdg-desktop-portal-wlr',
	)
endif

# tw-notify shows notifications and is gone again when none is left. It
# speaks D-Bus by itself (apps/common/bus.c).
tw_notify = disabler()
if build_notify
	tw_notify = executable(
		'tw-notify',
		bus_sources,
		'apps/common/seat.c',
		'apps/common/surface.c',
		'apps/notify/notify.c',
		'apps/common/draw.c',
		app_protocols,
		include_directories: 'apps/common',
		dependencies: [wayland_client, fontconfig, freetype],
		install: true,
	)
	# How the session's D-Bus knows what to start for a notification. In
	# /usr/local it is read before the files of other notification services
	# in /usr/share, so it wins over them without their being removed.
	configure_file(
		input: 'data/org.freedesktop.Notifications.service.in',
		output: 'org.freedesktop.Notifications.service',
		configuration: paths,
		install: true,
		install_dir: datadir / 'dbus-1/services',
	)
endif

# --- After the install ---------------------------------------------------------

# meson install never removes a file, so one an earlier install put there
# for an option that is now off would stay and keep working: Bluetooth
# kept off, another notification service shadowed. These are removed, and
# then systemd, udev and polkit read what is there.
prefix = get_option('prefix')
left_over = []
if not get_option('bluetooth')
	left_over += [
		prefix / bindir / 'tw-bluetooth',
		prefix / libexecdir / 'tw-bluetooth-root',
		systemd_system_dir / 'tw-bluetooth@.service',
		systemd_system_dir / 'tw-bluetooth-idle.timer',
		systemd_system_dir / 'bluetooth.service.d/tw-bluetooth.conf',
		prefix / datadir / 'polkit-1/rules.d/50-tw-bluetooth.rules',
		modprobe_dir / 'tw-bluetooth.conf',
		udev_rules_dir / '72-tw-bluetooth.rules',
	]
endif
if not get_option('thunderbolt')
	left_over += udev_rules_dir / '72-tw-thunderbolt.rules'
endif
if not apps_draw
	left_over += [
		prefix / bindir / 'tw-launch',
		prefix / bindir / 'tw-monitors',
		prefix / datadir / 'applications/tw-monitors.desktop',
		prefix / bindir / 'tw-control',
		prefix / datadir / 'applications/tw-control.desktop',
		prefix / bindir / 'tw-files',
		prefix / bindir / 'tw-term',
		prefix / datadir / 'licenses/tw-term/libvterm.LICENSE',
		prefix / datadir / 'applications/tw-term.desktop',
		prefix / datadir / 'applications/tw-files.desktop',
		prefix / bindir / 'tw-view',
		prefix / datadir / 'applications/tw-view.desktop',
		prefix / datadir / 'thumbnailers/tw-view.thumbnailer',
		prefix / bindir / 'tw-lock',
	]
endif
left_over += view_modules_left
if firefox_dir == ''
	left_over += ['/usr/lib/firefox/browser/extensions/tw-agent@tw.xpi', firefox_hosts_dir / 'tw_agent.json']
endif
if not build_clip
	left_over += prefix / bindir / 'tw-clip'
endif
if not build_notify
	left_over += [
		prefix / bindir / 'tw-notify',
		prefix / datadir / 'dbus-1/services/org.freedesktop.Notifications.service',
	]
endif
meson.add_install_script('data/post-install.sh',
	'--gate=' + get_option('prefix') / libexecdir / 'tw-gate', left_over)

# --- Tests -------------------------------------------------------------------

# Pure layout maths: no compositor needed.
test('layout', executable(
	'layout-test',
	'tests/layout_test.c',
	'src/layout.c',
	include_directories: 'src',
	dependencies: libm,
))

# How tw-files sorts and writes names, sizes and dates, and reads a folder.
test('files-fs', executable(
	'files-fs-test',
	'tests/files_test.c',
	'apps/common/say.c',
	'apps/common/proc.c',
	'apps/files/apps.c',
	'apps/common/desktop.c',
	'apps/files/bookmarks.c',
	'apps/files/jump.c',
	'apps/files/fs.c',
	'apps/files/icons.c',
	'apps/common/format.c',
	'apps/common/fuzzy.c',
	'apps/common/image.c',
	'apps/common/mime.c',
	'apps/common/path.c',
	'apps/files/ops.c',
	'apps/files/thumbs.c',
	'apps/common/file.c',
	'apps/common/trash.c',
	include_directories: ['apps/files', 'apps/common'],
	dependencies: [libpng, libdl],
	# Optimised in every build: what setjmp() clobbers (image.c) is only lost then.
	override_options: ['optimization=2'],
))

# tw-clip: what goes where and when; it also decodes a recording for record.sh.
record_test = disabler()
if build_clip
	record_test = executable(
		'record-test',
		'tests/record_test.c',
		'apps/common/choice.c',
		'apps/clip/plan.c',
		include_directories: 'apps/clip',
		dependencies: [libm] + clip_libraries,
	)
	test('record-parts', record_test)
endif

# tw-view: highlighting, and the messages between it and tw-files.
test('view-parts', executable(
	'view-test',
	viewer_protocol,
	drawing_sources,
	mesh_sources,
	markdown_sources,
	'tests/view_test.c',
	'apps/view/reader.c',
	'apps/view/module.c',
	'apps/view/decode.c',
	'apps/view/exif.c',
	'apps/view/raster.c',
	'apps/common/image.c',
	'apps/common/path.c',
	include_directories: ['apps/view', 'apps/common', 'tests'],
	c_args: view_args_modules,
	dependencies: [libpng, libm, libdl, md4c] + view_codecs,
	export_dynamic: true,
), args: tw_view.found() ? [tw_view] : [], depends: view_modules)

if apps_draw
	test('term-screen', executable('tw-test-term', 'tests/term_test.c', 'apps/term/screen.c', 'apps/term/row.c',
		include_directories: ['apps/common', 'apps/term'], dependencies: vterm))
	# The text field of tw-files and the viewer, as it is drawn.
	test('ui-field', executable(
		'ui-test',
		'tests/ui_test.c',
		'apps/common/ui.c',
		'apps/common/draw.c',
		'apps/common/say.c',
		include_directories: 'apps/common',
		dependencies: [wayland_client, xkbcommon, fontconfig, freetype],
	))
endif

# tw-shot: what is taken of a screen, its pixels, the PNG made of them; and,
# for tests/shot.sh, what is in a PNG.
shot_test = executable(
	'shot-test',
	'tests/shot_test.c',
	'apps/shot/pick.c',
	'apps/shot/encode.c',
	'apps/shot/stitch.c',
	'apps/shot/marks.c',
	'apps/common/path.c',
	include_directories: ['apps/common', 'apps/shot'],
	c_args: shot_args,
	dependencies: [libpng, libm] + view_libraries.get('jpeg', []),
)
test('shot-parts', shot_test)

# The text buffer of the viewer's editor: edits, undo, lines, line endings.
test('buffer', executable(
	'buffer-test',
	'tests/buffer_test.c',
	'apps/common/buffer.c',
	include_directories: 'apps/common',
))

# What tw-control reads of wpctl's output.
test('control-parse', executable(
	'control-parse-test',
	'tests/control_test.c',
	'apps/control/parse.c',
	include_directories: 'apps/control',
))

# What tw-monitors calls a screen in the file it keeps.
test('monitors-ids', executable(
	'monitors-ids-test',
	'tests/monitors_test.c',
	'apps/monitors/ids.c',
	include_directories: 'apps/monitors',
))

# The D-Bus messages of tw-notify: reading ones that are cut short or wrong.
test('bus', executable(
	'bus-test',
	'tests/bus_test.c',
	'apps/common/bus.c',
	include_directories: 'apps/common',
))

# The connection that carries them, against a made-up bus.
test('dbus', executable(
	'dbus-test',
	bus_sources,
	'tests/dbus_test.c',
	include_directories: 'apps/common',
))

# The screen's and the keyboard's light, against made-up devices.
# Where tw-agent lets text go: ordinary jobs, and what a page may try.
test('agent-rules', executable(
	'agent-rules-test',
	rules_sources,
	'tests/agent_rules_test.c',
	include_directories: 'apps/agent',
	dependencies: libm,
))

# tw-agent between a tw, an app and a Firefox that the test plays.
test('agent-helper', executable(
	'agent-helper-test',
	'tests/agent_test.c',
	'apps/agent/channel.c',
	'apps/agent/picture.c',
	'apps/common/json.c',
	'apps/shot/encode.c',
	server_header['tw-agent-v1'],
	protocol_code['tw-agent-v1'],
	server_header['tw-windows-v1'],
	protocol_code['tw-windows-v1'],
	include_directories: ['apps/agent', 'apps/common'],
	dependencies: [libm, wayland_server, xkbcommon, libpng],
), args: [agent_programs['tw-agent-tested']], timeout: 120)

test('light', executable(
	'light-test',
	'tests/light_test.c',
	'apps/light/light.c',
	include_directories: 'apps/light',
))

# What reads files and messages from outside, under libFuzzer: built when
# asked for, with clang, and run by hand (docs/testing.md).
if get_option('fuzz')
	fuzzed = {
		'exif': ['apps/view/exif.c'],
		'json': ['apps/common/json.c'],
		'paste': [],
		'mesh': mesh_sources + files('apps/view/load.c', 'apps/common/path.c'),
		'dxf': drawing_sources + files('apps/common/path.c'),
		'markdown': markdown_sources + files('apps/common/path.c'),
		'bus': ['apps/common/bus.c'],
		'proto': viewer_protocol,
		'control': ['apps/control/parse.c'],
		'mime': ['apps/common/mime.c', 'apps/common/file.c', 'apps/common/path.c'],
		'desktop': ['apps/files/apps.c', 'apps/common/desktop.c', 'apps/common/mime.c', 'apps/common/path.c',
			'apps/common/file.c', 'apps/common/proc.c'],
	}
	fuzz_args = ['-fsanitize=fuzzer,address,undefined', '-fno-sanitize-recover=all']
	foreach name, sources : fuzzed
		executable(
			'fuzz-' + name,
			['tests/fuzz/' + name + '.c'] + sources,
			include_directories: ['tests/fuzz', 'apps/term', 'apps/view', 'apps/files', 'apps/common', 'apps/control'],
			c_args: fuzz_args,
			link_args: fuzz_args,
			dependencies: [libm, md4c],
		)
	endforeach
endif

# A minimal client that reports the state the compositor gives it, and a tool
# that presses keys through the virtual-keyboard protocol.
test_client = executable(
	'tw-test-client',
	'tests/client.c',
	client_header['xdg-shell'],
	protocol_code['xdg-shell'],
	client_header['wlr-layer-shell-unstable-v1'],
	protocol_code['wlr-layer-shell-unstable-v1'],
	client_header['ext-session-lock-v1'],
	protocol_code['ext-session-lock-v1'],
	client_header['idle-inhibit-unstable-v1'],
	protocol_code['idle-inhibit-unstable-v1'],
	client_header['keyboard-shortcuts-inhibit-unstable-v1'],
	protocol_code['keyboard-shortcuts-inhibit-unstable-v1'],
	client_header['xdg-activation-v1'],
	protocol_code['xdg-activation-v1'],
	client_header['pointer-constraints-unstable-v1'],
	protocol_code['pointer-constraints-unstable-v1'],
	client_header['relative-pointer-unstable-v1'],
	protocol_code['relative-pointer-unstable-v1'],
	client_header['fractional-scale-v1'],
	protocol_code['fractional-scale-v1'],
	client_header['viewporter'],
	protocol_code['viewporter'],
	client_header['content-type-v1'],
	protocol_code['content-type-v1'],
	client_header['tearing-control-v1'],
	protocol_code['tearing-control-v1'],
	client_header['tw-windows-v1'],
	protocol_code['tw-windows-v1'],
	client_header['wlr-output-management-unstable-v1'],
	protocol_code['wlr-output-management-unstable-v1'],
	client_header['xdg-foreign-unstable-v2'],
	protocol_code['xdg-foreign-unstable-v2'],
	dependencies: wayland_client,
)
# Lists the windows and records one, the way a screen recorder does.
test_capture = executable(
	'tw-test-capture',
	'tests/capture.c',
	client_header['ext-foreign-toplevel-list-v1'],
	protocol_code['ext-foreign-toplevel-list-v1'],
	client_header['ext-image-capture-source-v1'],
	protocol_code['ext-image-capture-source-v1'],
	client_header['ext-image-copy-capture-v1'],
	protocol_code['ext-image-copy-capture-v1'],
	dependencies: wayland_client,
)
# Names the colours of what it draws, as a game in HDR does.
test_hdr = executable(
	'tw-test-hdr',
	'tests/hdr.c',
	client_header['xdg-shell'],
	protocol_code['xdg-shell'],
	client_header['color-management-v1'],
	protocol_code['color-management-v1'],
	dependencies: wayland_client,
)
# Copies and pastes the way a clipboard tool does.
# iwd, BlueZ and logind, as much of them as tw-control and tw-light ask, on a
# test's own bus.
test_radios = executable(
	'tw-test-radios',
	bus_sources,
	'tests/radios.c',
	include_directories: 'apps/common',
	c_args: '-DDBUS_LONGEST=65536',
)
test_clip = executable(
	'tw-test-clip',
	'tests/clip.c',
	client_header['wlr-data-control-unstable-v1'],
	protocol_code['wlr-data-control-unstable-v1'],
	dependencies: wayland_client,
)
test_keys = executable(
	'tw-test-keys',
	'tests/keys.c',
	client_header['virtual-keyboard-unstable-v1'],
	protocol_code['virtual-keyboard-unstable-v1'],
	client_header['wlr-virtual-pointer-unstable-v1'],
	protocol_code['wlr-virtual-pointer-unstable-v1'],
	dependencies: [wayland_client, xkbcommon],
)

# Stands in for tw-agent, and a program of two windows for it to work in.
test_agent = executable(
	'tw-test-agent',
	'tests/agent.c',
	client_header['tw-agent-v1'],
	protocol_code['tw-agent-v1'],
	client_header['tw-windows-v1'],
	protocol_code['tw-windows-v1'],
	dependencies: [wayland_client, xkbcommon],
)
test_program = executable(
	'tw-test-program',
	'tests/program.c',
	client_header['xdg-shell'],
	protocol_code['xdg-shell'],
	client_header['xdg-activation-v1'],
	protocol_code['xdg-activation-v1'],
	client_header['primary-selection-unstable-v1'],
	protocol_code['primary-selection-unstable-v1'],
	dependencies: [wayland_client, xkbcommon],
)

test('agent-native', find_program('python3'), suite: 'tw', timeout: 90,
	args: [files('tests/native/run.py'), tw, test_keys, agent_programs['tw-agent-tested']])

# End-to-end on the headless backend, one compositor per test. In a sanitizer
# build these are also the lifetime-bug and leak check. Each has a runtime
# directory of its own, so they run side by side, but for x11: the X11
# sockets are the machine's, and its takeover of the display a killed tw
# left behind would race another test's tw for that display.
clip_too = build_clip ? [tw_clip, record_test] : []
headless_tests = {
	# X11 sockets, starting and stopping the helper, with a stand-in helper.
	# First, as it runs alone: Meson waits for every test before it to end.
	'x11': [tw, test_client],
	# everything a client can observe: sizes, focus, bindings, workspaces, lock
	'smoke': [tw, test_client, test_keys],
	# windows sharing a column, floating dialogs
	'columns': [tw, test_client, test_keys],
	# the mouse: pointer focus, click to focus, pointer lock and confinement
	'pointer': [tw, test_client, test_keys],
	# the mouse's bindings: the wheel, buttons, a button held as Mod, the
	# strip held with the mouse
	'mouse': [tw, test_client, test_keys],
	# floating windows: another program's dialog, one too large, pinned ones
	'dialogs': [tw, test_client, test_keys],
	# two monitors: a workspace on each, focus and columns between them
	'outputs': [tw, test_client, test_keys],
	# the overview: Mod+O, its keys, cards, the hot corner, fullscreen, lock
	'overview': [tw, test_client, test_keys, test_capture],
	# a workspace sliding in and the overview's windows on their way: input
	# while they are, and what goes wrong in the middle
	'motion': [tw, test_client, test_keys, test_capture, tw_monitors],
	# screens really unplugged, with a tw run inside the test's own
	'hotplug': [tw, test_client, test_keys, tw_monitors],
	# window rules, the scratchpad, back to the previous workspace and window
	'rules': [tw, test_client, test_keys],
	# screen blanking, inhibitors, locking on idle, with a two-second timeout:
	# in four, as they wait on timers and the slowest part is the whole
	# suite's wait
	'idle': [tw, test_client, test_keys],
	# an OLED screen darkened before it goes off
	'idledim': [tw, test_client, test_keys, test_capture],
	'idlerules': [tw, test_client, test_keys],
	'idlelock': [tw, test_client, test_keys],
	'idlefull': [tw, test_client, test_keys],
	# tw_windows_v1: the snapshot of windows and workspaces, and going to one
	'windows': [tw, test_client, test_keys],
	# a copy outlives the program it was made in
	'clipboard': [tw, test_client, test_clip],
	# the agent beside the user: input to a window that has no focus, menus, the
	# clipboard, what opens, pictures, stopping it, and what it costs
	'agent': [tw, test_client, test_keys, test_capture, test_clip, test_agent, test_program],
	# what the user shows the agent: told with the frame around the screen, and else never
	'agentnote': [tw, test_client, test_keys, test_capture, test_agent, test_program],
	# the window list and recording a window, as a screen recorder does
	'capture': [tw, test_client, test_capture],
	# drawing with the graphics card, where there is one: what an update of
	# its drivers' libraries replaces; and a video made on it
	'render': [tw, test_client, test_capture] + clip_too,
	# HDR on a monitor: refused without a graphics card, on and off with one
	'hdr': [tw, test_client, test_keys, test_capture, test_hdr] + clip_too,
	# what tw does on battery and on mains, against made-up power supplies,
	# and the frame cap on battery (a test of its own: the two wait on timers)
	'power': [tw, test_client, test_keys],
	'powercap': [tw, test_client, test_keys],
	'powercap2': [tw, test_client, test_keys, test_agent],
	# tw-notify on a private session bus; skipped where it is not built
	'notify': [tw, test_client, test_keys, tw_notify],
	# tw-launch against made-up desktop entries
	'launch': [tw, test_client, test_keys, tw_launch],
	# setting the screens from a program, and tw-monitors
	'monitors': [tw, test_client, test_keys, tw_monitors, test_capture],
	# tw-control against stand-ins for what it runs
	# tw-shot: the screen, a window, a part of the screen, saved and copied
	'shot': [tw, test_client, test_keys, tw_shot, shot_test, test_clip, tw_monitors],
	# tw-shot-edit: the Print key's chooser and the editor; a page scrolled through
	'shotedit': [tw, test_client, test_keys, tw_shot, shot_test, test_clip, tw_shot_edit],
	'shotscroll': [tw, test_client, test_keys, tw_shot, shot_test, test_clip, tw_shot_edit],
	# tw-clip: the same three as a video, and every way a recording ends;
	# not there where it is not built
	'record': [tw, test_client, test_keys, tw_clip, record_test, test_clip, test_radios, tw_shot],
	'control': [tw, test_client, test_keys, tw_control, test_radios, tw_light],
	# the machine sent to sleep: tw-sleep against a made-up logind, and tw
	# starting it, ending it, and waking the screens or not
	'sleep': [tw, test_client, test_keys, tw_sleep, test_radios],
	# what the open windows want of the graphics card
	'graphics': [tw, test_client, test_keys],
	# the volume keys, tw-control's sound rows and what tw-clip hears against the PipeWire and
	# WirePlumber installed, with made-up devices; skipped where there are none
	'sound': [tw, test_client, test_keys, tw_control] + clip_too,
	'term': [tw, test_client, test_keys, tw_term, test_clip],
	# tw-files: keys, the mouse and folders, against a made-up tree
	'files': [tw, test_client, test_keys, tw_files, tw_view, test_clip],
	# tw-view in a window of its own: files, arrows, search, information
	'view': [tw, test_client, test_keys, tw_view],
	# tw-view as an editor: typing, undo, clipboard, saving, what it must not touch
	'edit': [tw, test_client, test_keys, tw_view, test_clip],
	# the lock screen: tw-lock against a PAM stack of the test's own
	'lock': [tw, test_client, test_keys, tw_lock],
	# windows coming and going leave no descriptor behind (nor, where the
	# allocator is not a sanitizer's, memory)
	'soak': [tw, test_client, get_option('b_sanitize') == 'none' ? 'memory' : 'descriptors'],
}
foreach name, args : headless_tests
	test(
		name,
		find_program('tests' / name + '.sh'),
		args: args,
		# Which formats tw-view was built with, for the tests of those.
		env: {'TW_VIEW_FORMATS': ' '.join(view_args)},
		depends: view_modules,
		is_parallel: name != 'x11',
		# Time for a hung one to be given up on; 'files' alone takes a minute,
		# and several times that on a machine busy with other things.
		timeout: name == 'files' ? 400 : 120,
	)
endforeach

# The scripts in data/, each against a made-up machine: no hardware, service
# or root is involved, and nothing of the real machine is read or written.
script_tests = {
	'gpu': 'tw-gpu, its root helper, and tw-session',
	'profile': 'tw-power and its root helper',
	'model': 'tw-model and its root helper',
	'bluetooth': 'tw-bluetooth and its root helper',
	'thunderbolt': 'the Thunderbolt udev rule',
	'keyboard': 'the built-in keyboard udev rule',
	'install': 'the step that runs after `meson install`',
	'check': 'tw-check, which names what a system update broke',
	'upgrade': 'tw-gate, which tries a system update on tw before it is made',
}
foreach name, what : script_tests
	test(
		name,
		find_program('tests' / name + '.sh'),
		args: [meson.current_source_dir() / 'data'],
		timeout: 120,
	)
endforeach

# What the build did to the programs (flags in effect, not just asked for).
test(
	'hardening',
	find_program('tests/hardening.sh'),
	args: [tw, tw_lock, tw_view, tw_term, agent_programs['tw-agent']],
	timeout: 30,
)

# Budgets only mean something for an optimized build. Ratchet these down as
# the numbers improve; raising one needs a reason in the commit message.
# Neither memory figure depends on what else runs on the machine.
# docs/testing.md has the measured ranges.
budget_idle_wakeups = 0   # context switches in 3 s with idle clients mapped
budget_own_kb = 2500      # allocated, and of the program file in memory, 3 clients mapped
budget_alloc_kb = 1170    # of which allocated by tw itself
if get_option('buildtype') == 'release'
	test(
		'budget',
		find_program('tests/budget.sh'),
		args: [
			tw, test_client, budget_idle_wakeups.to_string(),
			budget_own_kb.to_string(), budget_alloc_kb.to_string(),
		],
		suite: 'budget',
		is_parallel: false,
		timeout: 60,
	)
endif
