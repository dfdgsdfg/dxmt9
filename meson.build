project(
  'dxmt9',
  ['cpp', 'c'],
  version: '0.3.1',
  license: 'LGPL-2.1-or-later',
  meson_version: '>=1.10.0',
  default_options: [
    'warning_level=2',
    'cpp_std=c++23',
    'c_std=c17',
    'b_ndebug=if-release',
    'buildtype=debugoptimized',
  ],
)

add_project_arguments(
  meson.get_compiler('c').get_supported_arguments(['-Wstrict-prototypes']),
  language: 'c',
)
if get_option('dxmt9_werror')
  add_project_arguments(['-Werror'], language: ['c', 'cpp'])
endif

dxmt9_hardening_mode = get_option('dxmt9_libcpp_hardening')
if dxmt9_hardening_mode == 'auto'
  if get_option('buildtype') == 'debug' or (
    get_option('buildtype') == 'debugoptimized'
    and not meson.is_cross_build()
    and get_option('build_tests')
  )
    dxmt9_hardening_mode = 'extensive'
  else
    dxmt9_hardening_mode = 'none'
  endif
endif

dxmt9_libcpp_hardening_args = []
if dxmt9_hardening_mode == 'fast'
  dxmt9_libcpp_hardening_args = ['-U_LIBCPP_HARDENING_MODE', '-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST']
elif dxmt9_hardening_mode == 'extensive'
  dxmt9_libcpp_hardening_args = ['-U_LIBCPP_HARDENING_MODE', '-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_EXTENSIVE']
elif dxmt9_hardening_mode == 'debug'
  dxmt9_libcpp_hardening_args = ['-U_LIBCPP_HARDENING_MODE', '-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_DEBUG']
endif

if dxmt9_libcpp_hardening_args.length() > 0
  add_project_arguments(dxmt9_libcpp_hardening_args, language: 'cpp')
endif

dxmt9_thread_safety_args = meson.get_compiler('cpp').get_supported_arguments([
  '-D_LIBCPP_ENABLE_THREAD_SAFETY_ANNOTATIONS',
  '-Wthread-safety',
  '-Wthread-safety-beta',
  '-Wfunction-effects',
])
if dxmt9_thread_safety_args.length() > 0
  add_project_arguments(dxmt9_thread_safety_args, language: 'cpp')
endif

dxmt9_ubsan_no_recover_args = []
if get_option('b_sanitize').contains('undefined')
  dxmt9_ubsan_no_recover_args = meson.get_compiler('cpp').get_supported_arguments([
    '-fno-sanitize-recover=all',
  ])
  if dxmt9_ubsan_no_recover_args.length() > 0
    add_project_arguments(dxmt9_ubsan_no_recover_args, language: ['c', 'cpp'])
  endif
endif

dxmt9_inc = include_directories('include')
bridge_gen_inc = include_directories('.')

dxmt9_version_h = vcs_tag(
  input: 'include/dxmt9/version.h.in',
  output: 'dxmt9_version.generated.h',
  fallback: meson.project_version(),
)

# Code-gen for the PE-to-unixlib wine_unix_call bridge. Reads the device_c C ABI
# header, the winemetal unix schema, and shader/thunk POD declarations and
# emits the per-op bridge tables plus the ABI fingerprint.
# The .generated.cpp files are consumed by the PE-side d3d9 forwarder
# (client) and the unix-side winemetal_dxmt9.so dispatch (server).
python3 = find_program(
  join_paths(meson.project_source_root(), 'scripts', 'run_python.sh'),
  required: true,
)
device_c_unix_schema = custom_target(
  'dxmt9_device_c_unix_schema_codegen',
  input: files('include/dxmt9/device_c.h'),
  output: 'dxmt9_device_c_unix_schema.generated.h',
  command: [
    python3,
    files('scripts/codegen/extract_device_c_schema.py'),
    '@INPUT@',
    '@OUTPUT@',
  ],
)

bridge_codegen = custom_target(
  'dxmt9_wine_bridge_codegen',
  input: device_c_unix_schema,
  output: [
    'dxmt9_bridge_ops.generated.h',
    'dxmt9_device_c_bridge_exports.generated.cpp',
    'dxmt9_wine_unix_dispatch.generated.cpp',
    'dxmt9_wine_unix_entries.generated.h',
  ],
  command: [
    python3,
    files('scripts/codegen/gen_wine_bridge.py'),
    '--schema-header', files('src/winemetal/winemetal_unix_schema.h'),
    '--schema-header', '@INPUT@',
    '--ops-header', '@OUTPUT0@',
    '--client-cpp', '@OUTPUT1@',
    '--server-cpp', '@OUTPUT2@',
    '--server-entries', '@OUTPUT3@',
  ],
  depend_files: files(
    'include/dxmt9/diagnostic_report.h',
    'include/dxmt9/trace_batch.h',
    'src/winemetal/winemetal_unix_schema.h',
    'src/winemetal/winemetal_thunks.hpp',
    'scripts/codegen/gen_wine_bridge.py',
    'scripts/codegen/extract_device_c_schema.py',
  ),
)

if host_machine.system() == 'darwin'
  add_languages('objc', 'objcpp', native: false)
  if get_option('dxmt9_werror')
    add_project_arguments(['-Werror'], language: ['objc', 'objcpp'])
  endif
  if dxmt9_libcpp_hardening_args.length() > 0
    add_project_arguments(dxmt9_libcpp_hardening_args, language: 'objcpp')
  endif
  dxmt9_objcpp_thread_safety_args = meson.get_compiler('objcpp').get_supported_arguments([
    '-D_LIBCPP_ENABLE_THREAD_SAFETY_ANNOTATIONS',
    '-Wthread-safety',
    '-Wthread-safety-beta',
    '-Wfunction-effects',
  ])
  if dxmt9_objcpp_thread_safety_args.length() > 0
    add_project_arguments(dxmt9_objcpp_thread_safety_args, language: 'objcpp')
  endif
  if dxmt9_ubsan_no_recover_args.length() > 0
    add_project_arguments(dxmt9_ubsan_no_recover_args, language: ['objc', 'objcpp'])
  endif
  subdir('include')
  subdir('src')
  subdir('tools')
  subdir('benchmarks')
  if get_option('build_tests')
    subdir('tests')
  endif
elif host_machine.system() == 'windows'
  if get_option('dxmt9_perfetto')
    error('Perfetto is private to the unix provider; PE SDK linkage is forbidden.')
  endif
  # Cross-build: produces the PE d3d9.dll + winemetal_dxmt9.dll thunk pair.
  # Native winemetal_dxmt9.so (Mach-O) comes from the darwin build.
  subdir('src/util')
  subdir('src/winemetal')
  subdir('src/d3d9')
  subdir('src/win32')
  if host_machine.cpu_family() == 'x86'
    subdir('src/d3d8')
  endif
  subdir('tools')
  if get_option('build_tests')
    subdir('tests/conformance/d3d9')
    if host_machine.cpu_family() == 'x86'
      subdir('tests/conformance/d3d8')
    endif
  endif
else
  error('dxmt9 supports darwin (native runtime) or windows-cross (PE shim) hosts only.')
endif
