dxmt9_util_com_core_srcs = files(
  'com/com_guid.cpp',
  'com/com_private_data_core.cpp',
  'com/com_private_data_iface.cpp',
)

dxmt9_util_log_srcs = files('log/log.cpp', 'util_string.cpp')

dxmt9_util_common_srcs = files(
  'config/app_profiles.cpp',
  'config/runtime_config.cpp',
  'util_dynamic_symbol.cpp',
  'util_unixcall_marshal.cpp',
  'util_bmp.cpp',
  'util_buffer.cpp',
  'util_hash.cpp',
) + dxmt9_util_log_srcs

dxmt9_util_srcs = dxmt9_util_com_core_srcs + dxmt9_util_common_srcs

dxmt9_util_internal_inc = include_directories('.')

dxmt9_util_lib = static_library(
  'dxmt9_util',
  dxmt9_util_srcs + [dxmt9_version_h],
  include_directories: [dxmt9_util_internal_inc, bridge_gen_inc],
  install: false,
)

dxmt9_util_dep = declare_dependency(
  link_with: dxmt9_util_lib,
  sources: [dxmt9_version_h],
  include_directories: [dxmt9_inc, bridge_gen_inc, dxmt9_util_internal_inc],
)
