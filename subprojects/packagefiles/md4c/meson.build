# tw's build of md4c: the parser alone, in one static library.
project('md4c', 'c', version: '0.6.0', license: 'MIT')

md4c = static_library('md4c', 'src/md4c.c', include_directories: 'src')
md4c_dep = declare_dependency(link_with: md4c, include_directories: include_directories('src'))
