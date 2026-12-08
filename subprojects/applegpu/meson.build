project('dxmt9-private-applegpu', ['cpp', 'objc'],
  version: '0.1',
  default_options: ['cpp_std=c++11', 'warning_level=0'])

if host_machine.system() != 'darwin' or meson.is_cross_build()
  error('subprojects/applegpu is a native darwin dev/test verification tool only.')
endif

metal_archive_extractor = executable(
  'dxmt9-applegpu-archive-extractor',
  'compiler_explorer_tools/metal-archive-extractor.cpp',
  install: false,
)

metal_compile_tool = executable(
  'dxmt9-applegpu-compile-tool',
  'compiler_explorer_tools/metal-compile-tool.m',
  objc_args: ['-fobjc-arc'],
  dependencies: [dependency('appleframeworks', modules: ['Metal', 'Cocoa'])],
  install: false,
)
