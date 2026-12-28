# src/win32/meson.build — builds the thin Win32 PE d3d9.dll forwarding layer.

if host_machine.system() != 'windows'
  subdir_done()
endif

d3d9_srcs = files('d3d9_entry.cpp')
d3d9_install_dir = get_option('prefix') / 'windows'

if get_option('wine_builtin_dll')
  d3d9_runtime_subdir = 'x86_64-windows'
  if host_machine.cpu_family() == 'x86'
    d3d9_runtime_subdir = 'i386-windows'
  elif host_machine.cpu_family() != 'x86_64'
    d3d9_runtime_subdir = host_machine.cpu_family() + '-windows'
  endif
  d3d9_install_dir = get_option('prefix') / 'wine' / d3d9_runtime_subdir
endif

d3d9_dll = shared_library(
  'd3d9',
  d3d9_srcs,
  name_prefix:         '',
  name_suffix:         'dll',
  vs_module_defs:      files('d3d9.def')[0],
  include_directories: [dxmt9_inc, bridge_gen_inc],
  dependencies: [dxmt9_d3d9_forwarder_dep],
  install:      true,
  install_dir:  d3d9_install_dir,
)

dxmt9_volatile_stamper = join_paths(
  meson.project_source_root(),
  'scripts/tools/stamp_volatile_metadata.py',
)
dxmt9_need_volatile_metadata = host_machine.cpu_family() in ['x86', 'x86_64']
dxmt9_llvm_objdump = find_program('llvm-objdump', required: false, native: true)
dxmt9_volatile_objdump_args = []
if dxmt9_llvm_objdump.found()
  dxmt9_volatile_objdump_args = ['--llvm-objdump', dxmt9_llvm_objdump.full_path()]
endif

if get_option('wine_builtin_dll')
  if not is_variable('dxmt9_builtin_has_wine_tree')
    error('wine_builtin_dll=true requires src/winemetal to initialize builtin postprocess settings first')
  endif

  if dxmt9_builtin_has_wine_tree
    if dxmt9_need_volatile_metadata
      custom_target(
        'd3d9_builtin_postprocess',
        input: d3d9_dll,
        output: 'd3d9.dll.postproc',
        command: [
          'sh', '-c',
          'wb="$1"; py="$2"; vs="$3"; dll="$4"; out="$5"; shift 5; "$wb" --builtin "$dll" && "$py" "$vs" "$dll" "$@" --stamp "$out"',
          'sh', dxmt9_winebuild, python3.full_path(), dxmt9_volatile_stamper,
          '@INPUT@', '@OUTPUT@',
        ] + dxmt9_volatile_objdump_args,
        depend_files: files('../../scripts/tools/stamp_volatile_metadata.py'),
        depends: d3d9_dll,
        build_by_default: true,
      )
    else
      custom_target(
        'd3d9_builtin_postprocess',
        input: d3d9_dll,
        output: 'd3d9.dll.postproc',
        command: [
          'sh', '-c', '"$1" --builtin "$2" && touch "$3"',
          'sh', dxmt9_winebuild, '@INPUT@', '@OUTPUT@',
        ],
        depends: d3d9_dll,
        build_by_default: true,
      )
    endif
  else
    if dxmt9_need_volatile_metadata
      custom_target(
        'd3d9_builtin_postprocess',
        input: d3d9_dll,
        output: 'd3d9.dll.postproc',
        command: [
          'sh', '-c',
          'py="$1"; bs="$2"; vs="$3"; dll="$4"; out="$5"; shift 5; "$py" "$bs" "$dll" && "$py" "$vs" "$dll" "$@" --stamp "$out"',
          'sh', python3.full_path(), dxmt9_builtin_stamper, dxmt9_volatile_stamper,
          '@INPUT@', '@OUTPUT@',
        ] + dxmt9_volatile_objdump_args,
        depend_files: files(
          '../../scripts/tools/stamp_wine_builtin.py',
          '../../scripts/tools/stamp_volatile_metadata.py',
        ),
        depends: d3d9_dll,
        build_by_default: true,
      )
    else
      custom_target(
        'd3d9_builtin_postprocess',
        input: d3d9_dll,
        output: 'd3d9.dll.postproc',
        command: [python3, dxmt9_builtin_stamper, '@INPUT@', '--stamp', '@OUTPUT@'],
        depend_files: files('../../scripts/tools/stamp_wine_builtin.py'),
        depends: d3d9_dll,
        build_by_default: true,
      )
    endif
  endif
elif dxmt9_need_volatile_metadata
  custom_target(
    'd3d9_volatile_metadata_postprocess',
    input: d3d9_dll,
    output: 'd3d9.dll.volmeta',
    command: [
      python3, dxmt9_volatile_stamper, '@INPUT@', '--stamp', '@OUTPUT@',
    ] + dxmt9_volatile_objdump_args,
    depend_files: files('../../scripts/tools/stamp_volatile_metadata.py'),
    depends: d3d9_dll,
    build_by_default: true,
  )
endif
