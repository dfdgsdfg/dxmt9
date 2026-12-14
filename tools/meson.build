if host_machine.system() == 'darwin'
  dxmt9_thread_cpu_tool = executable(
    'dxmt9-thread-cpu',
    'dxmt9_thread_cpu.cpp',
    install: false,
  )

  dxmt9_dump_winemetal_shader_tool = executable(
    'dxmt9-dump-winemetal-shader',
    'dump_winemetal_shader.cpp',
    include_directories: [dxmt9_inc],
    dependencies: [dxmt9_dep],
    link_args: meson.get_compiler('cpp').get_supported_link_arguments([
      '-Wl,-no_warn_duplicate_libraries',
    ]),
    install: false,
  )
elif host_machine.system() == 'windows'
  dxmt9_caps_dump_tool = executable(
    'dxmt9-caps-dump',
    'caps_dump.c',
    dependencies: [meson.get_compiler('c').find_library('d3d9')],
    install: false,
  )
endif
