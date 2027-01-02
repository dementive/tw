project('libvterm', 'c', version: '0.3.3', license: 'MIT')
inc = include_directories('include')
vt = static_library('vterm',
	'src/encoding.c', 'src/keyboard.c', 'src/mouse.c', 'src/parser.c',
	'src/pen.c', 'src/screen.c', 'src/state.c', 'src/unicode.c', 'src/vterm.c',
	include_directories: inc, dependencies: dependency('libutf8proc'))
vterm_dep = declare_dependency(link_with: vt, include_directories: inc, dependencies: dependency('libutf8proc'))
