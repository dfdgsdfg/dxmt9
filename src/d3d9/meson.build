dxmt9_frontend_core_srcs = files(
  'core/core.cpp',
  'core/core_buffer.cpp',
  'core/core_factory.cpp',
  'core/core_format.cpp',
  'core/core_format_utils.cpp',
  'core/core_low4gb_backing.cpp',
  'core/core_present.cpp',
  'core/core_resources.cpp',
  'core/core_state.cpp',
  'core/core_surface.cpp',
  'core/core_texture.cpp',
)

dxmt9_frontend_core_test_srcs = files(
  'core/com.cpp',
  'core/core_factory_test.cpp',
  'core/core_ffp_keys.cpp',
  'core/core_state_test.cpp',
)

dxmt9_frontend_provider_srcs = files(
  'provider/device_c_direct_queue.cpp',
  'provider/device_c_direct_wire_ingress.cpp',
  'provider/device_c_chunk_registry.cpp',
  'provider/device_c_chunk_validate.cpp',
  'provider/device_c_present_surface.cpp',
  'provider/device_c_factory.cpp',
  'provider/device_c_format_utils.cpp',
  'provider/device_c_marshal.cpp',
  'provider/device_c_resources.cpp',
  'provider/device_c_shader_dump.cpp',
  'provider/device_c_shader_vdecl.cpp',
  'provider/device_c_state.cpp',
  'provider/device_c_swapchain_query_stateblock.cpp',
)

if host_machine.system() == 'darwin'
  dxmt9_frontend_provider_srcs += files('provider/device_c_trace.cpp')
endif

dxmt9_frontend_bridge_srcs = files(
  'bridge/device_c_bridge_device_state_draw.cpp',
  'bridge/device_c_bridge_resources.cpp',
  'bridge/device_c_bridge_shader_vdecl.cpp',
  'bridge/device_c_bridge_swapchain_query_stateblock.cpp',
)

dxmt9_pe_core_srcs = files(
  'pe/d3d9_pe_trace.cpp',
  'pe/d3d9_pe_factory.cpp',
  'pe/d3d9_pe_wsi.cpp',
  'pe/d3d9_pe_device.cpp',
  'pe/d3d9_pe_device_swvp.cpp',
  'pe/d3d9_pe_device_com_cold.cpp',
  'pe/d3d9_pe_device_recorder.cpp',
  'pe/d3d9_pe_process_vertices.cpp',
  'pe/d3d9_pe_producer.cpp',
  'pe/d3d9_pe_device_child_buffer.cpp',
  'pe/d3d9_pe_child_context.cpp',
  'pe/d3d9_pe_device_child_misc.cpp',
  'pe/d3d9_pe_device_child_shader.cpp',
  'pe/d3d9_pe_device_child_surface.cpp',
)

dxmt9_frontend_export_srcs = files(
  'pe/d3d9_pe_exports.cpp',
  'pe/d3d9_pe_validator.cpp',
)

dxmt9_d3d9_wire_inc = include_directories('wire')
dxmt9_d3d9_pe_inc = include_directories('pe', 'wire')
dxmt9_d3d9_unix_inc = include_directories('.', 'wire', 'core', 'provider', 'bridge')
dxmt9_d3d9_internal_inc = include_directories('.', 'pe', 'wire', 'core', 'provider', 'bridge')

if host_machine.system() == 'windows'
  cpp = meson.get_compiler('cpp')
  dxguid_dep = cpp.find_library('dxguid', required: true)
  gdi32_dep = cpp.find_library('gdi32', required: true)

  dxmt9_pe_core_lib = static_library(
    'dxmt9_pe_core',
    dxmt9_pe_core_srcs,
    include_directories: [dxmt9_inc, dxmt9_d3d9_pe_inc],
    dependencies: [dxmt9_util_dep, gdi32_dep],
    install: false,
  )

  dxmt9_pe_core_dep = declare_dependency(
    link_with: dxmt9_pe_core_lib,
    include_directories: [dxmt9_inc, dxmt9_d3d9_pe_inc],
    dependencies: [dxmt9_util_dep, gdi32_dep],
  )
endif

if host_machine.system() != 'windows'
  dxmt9_d3d9_runtime_inc = include_directories('../dxmt9')

  dxmt9_frontend_core_lib = static_library(
    'dxmt9_frontend_core',
    dxmt9_frontend_core_srcs,
    include_directories: [dxmt9_inc, dxmt9_d3d9_unix_inc, dxmt9_d3d9_runtime_inc],
    dependencies: [dxmt9_util_dep],
    install: false,
  )

  dxmt9_frontend_core_test_lib = static_library(
    'dxmt9_frontend_core_test',
    dxmt9_frontend_core_test_srcs,
    include_directories: [dxmt9_inc, dxmt9_d3d9_unix_inc, dxmt9_d3d9_runtime_inc],
    dependencies: [dxmt9_util_dep],
    install: false,
  )

  dxmt9_frontend_core_dep = declare_dependency(
    link_with: dxmt9_frontend_core_lib,
    include_directories: [dxmt9_inc, dxmt9_d3d9_unix_inc, dxmt9_d3d9_runtime_inc],
    dependencies: [dxmt9_util_dep],
  )

  dxmt9_frontend_provider_lib = static_library(
    'dxmt9_frontend_provider',
    dxmt9_frontend_provider_srcs,
    include_directories: [dxmt9_inc, dxmt9_d3d9_unix_inc, dxmt9_d3d9_runtime_inc],
    dependencies: [
      dxmt9_util_dep,
      dxmt9_frontend_core_dep,
    ],
    install: false,
  )

  dxmt9_frontend_provider_dep = declare_dependency(
    link_with: dxmt9_frontend_provider_lib,
    include_directories: [dxmt9_inc, dxmt9_d3d9_unix_inc, dxmt9_d3d9_runtime_inc],
    dependencies: [
      dxmt9_util_dep,
      dxmt9_frontend_core_dep,
    ],
  )

  dxmt9_frontend_bridge_lib = static_library(
    'dxmt9_frontend_bridge',
    dxmt9_frontend_bridge_srcs,
    include_directories: [dxmt9_inc, dxmt9_d3d9_unix_inc, dxmt9_d3d9_runtime_inc],
    install: false,
  )

  dxmt9_frontend_bridge_dep = declare_dependency(
    link_with: dxmt9_frontend_bridge_lib,
    include_directories: [dxmt9_inc, dxmt9_d3d9_unix_inc, dxmt9_d3d9_runtime_inc],
  )

  dxmt9_frontend_dep = declare_dependency(
    include_directories: [dxmt9_inc, dxmt9_d3d9_unix_inc, dxmt9_d3d9_runtime_inc],
    dependencies: [
      dxmt9_frontend_bridge_dep,
      dxmt9_frontend_core_dep,
      dxmt9_frontend_provider_dep,
    ],
  )
endif

if host_machine.system() == 'windows'
  dxmt9_d3d9_forwarder_deps = [
    dxguid_dep,
    dxmt9_util_dep,
    dxmt9_pe_core_dep,
  ]
  dxmt9_d3d9_forwarder_cpp_args = []

  if get_option('wine_builtin_dll')
    dxmt9_d3d9_forwarder_deps += [dxmt9_winemetal_import_dep]
  else
    dxmt9_d3d9_forwarder_cpp_args += ['-DDXMT9_DYNAMIC_WINEMETAL_BRIDGE=1']
  endif

  # PE-side d3d9 forwarder — IDirect3D9/Device9 vtables that wrap the
  # dxmt9c_* C bridge surface. The generated dxmt9_device_c_bridge_exports
  # supplies the unix-call client; dxmt9_pe_core_dep supplies the COM glue.
  dxmt9_d3d9_forwarder_lib = static_library(
    'dxmt9_d3d9_forwarder',
    dxmt9_frontend_export_srcs + [bridge_codegen[1]],
    include_directories: [dxmt9_inc, bridge_gen_inc, dxmt9_d3d9_pe_inc, dxmt9_winemetal_internal_inc],
    dependencies: dxmt9_d3d9_forwarder_deps,
    cpp_args: dxmt9_d3d9_forwarder_cpp_args,
    install: false,
  )

  dxmt9_d3d9_forwarder_dep = declare_dependency(
    link_with: dxmt9_d3d9_forwarder_lib,
    include_directories: [dxmt9_inc, bridge_gen_inc, dxmt9_d3d9_pe_inc, dxmt9_winemetal_internal_inc],
    dependencies: dxmt9_d3d9_forwarder_deps,
  )
endif
