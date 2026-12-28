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
  include_directories: [dxmt9_inc, dxmt9_d3d8_inc, dxmt9_d3d9_root_inc],
  install: true,
  install_dir: d3d8_install_dir,
)

d3d8_volatile_stamper = join_paths(
  meson.project_source_root(),
  'scripts/tools/stamp_volatile_metadata.py',
)
if is_variable('dxmt9_volatile_stamper')
  d3d8_volatile_stamper = dxmt9_volatile_stamper
endif
d3d8_volatile_objdump_args = []
if is_variable('dxmt9_volatile_objdump_args')
  d3d8_volatile_objdump_args = dxmt9_volatile_objdump_args
else
  d3d8_llvm_objdump = find_program('llvm-objdump', required: false, native: true)
  if d3d8_llvm_objdump.found()
    d3d8_volatile_objdump_args = ['--llvm-objdump', d3d8_llvm_objdump.full_path()]
  endif
endif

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
        'sh', '-c',
        'wb="$1"; py="$2"; vs="$3"; dll="$4"; out="$5"; shift 5; "$wb" --builtin "$dll" && "$py" "$vs" "$dll" "$@" --stamp "$out"',
        'sh', dxmt9_winebuild, python3.full_path(), d3d8_volatile_stamper,
        '@INPUT@', '@OUTPUT@',
      ] + d3d8_volatile_objdump_args,
      depend_files: files('../../scripts/tools/stamp_volatile_metadata.py'),
      depends: d3d8_dll,
      build_by_default: true,
    )
  else
    custom_target(
      'd3d8_builtin_postprocess',
      input: d3d8_dll,
      output: 'd3d8.dll.postproc',
      command: [
        'sh', '-c',
        'py="$1"; bs="$2"; vs="$3"; dll="$4"; out="$5"; shift 5; "$py" "$bs" "$dll" && "$py" "$vs" "$dll" "$@" --stamp "$out"',
        'sh', python3.full_path(), dxmt9_builtin_stamper, d3d8_volatile_stamper,
        '@INPUT@', '@OUTPUT@',
      ] + d3d8_volatile_objdump_args,
      depend_files: files(
        '../../scripts/tools/stamp_wine_builtin.py',
        '../../scripts/tools/stamp_volatile_metadata.py',
      ),
      depends: d3d8_dll,
      build_by_default: true,
    )
  endif
else
  custom_target(
    'd3d8_volatile_metadata_postprocess',
    input: d3d8_dll,
    output: 'd3d8.dll.volmeta',
    command: [
      python3, d3d8_volatile_stamper, '@INPUT@', '--stamp', '@OUTPUT@',
    ] + d3d8_volatile_objdump_args,
    depend_files: files('../../scripts/tools/stamp_volatile_metadata.py'),
    depends: d3d8_dll,
    build_by_default: true,
  )
endif
