if host_machine.system() != 'windows' or host_machine.cpu_family() != 'x86'
  subdir_done()
endif

c8 = meson.get_compiler('c')

d3d8_conformance = executable(
  'dxmt9-d3d8-conformance',
  [
    'd3d8_conformance.c',
    'd3d8_conformance_factory.c',
    'd3d8_conformance_shader_state.c',
    'd3d8_conformance_resource_visual.c',
    'd3d8_conformance_extended.c',
  ],
  dependencies: [
    c8.find_library('gdi32', required: true),
    c8.find_library('user32', required: true),
  ],
  install: false,
)
