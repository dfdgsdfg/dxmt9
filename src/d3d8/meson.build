# src/d3d8/meson.build — 32-bit x86 PE D3D8 compatibility shim (Option A-1).

dxmt9_d3d8_inc = include_directories('.')

if host_machine.system() != 'windows' or host_machine.cpu_family() != 'x86'
  subdir_done()
endif

d3d8_srcs = files(
  'd3d8_entry.cpp',
  'd3d8_factory.cpp',
  'd3d8_resources.cpp',
  'd3d8_device.cpp',
)

d3d8_install_dir = get_option('prefix') / 'windows'
if get_option('wine_builtin_dll')
  d3d8_install_dir = get_option('prefix') / 'wine' / 'i386-windows'
endif

d3d8_dll = shared_library(
  'd3d8',
  d3d8_srcs,
  name_prefix: '',
  name_suffix: 'dll',
  vs_module_defs: files('d3d8.def')[0],
  include_directories: [dxmt9_inc, dxmt9_d3d8_inc],
  install: true,
  install_dir: d3d8_install_dir,
)

if get_option('wine_builtin_dll')
  if not is_variable('dxmt9_builtin_has_wine_tree')
    error('wine_builtin_dll=true requires src/winemetal to initialize builtin postprocess settings first')
  endif

  if dxmt9_builtin_has_wine_tree
    custom_target(
      'd3d8_builtin_postprocess',
      input: d3d8_dll,
      output: 'd3d8.dll.postproc',
      command: [
        'sh', '-c', '"$1" --builtin "$2" && touch "$3"',
        'sh', dxmt9_winebuild, '@INPUT@', '@OUTPUT@',
      ],
      depends: d3d8_dll,
      build_by_default: true,
    )
  else
    custom_target(
      'd3d8_builtin_postprocess',
      input: d3d8_dll,
      output: 'd3d8.dll.postproc',
      command: [python3, dxmt9_builtin_stamper, '@INPUT@', '--stamp', '@OUTPUT@'],
      depend_files: files('../../scripts/tools/stamp_wine_builtin.py'),
      depends: d3d8_dll,
      build_by_default: true,
    )
  endif
endif
