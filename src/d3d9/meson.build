dxmt9_frontend_core_srcs = files(
  'core/core.cpp',
  'core/core_buffer.cpp',
  'core/core_factory.cpp',
  'core/core_format.cpp',
  'core/core_format_utils.cpp',
  'core/core_low4gb_backing.cpp',
  'core/core_present.cpp',
  'core/core_resources.cpp',
  'core/core_surface.cpp',
  'core/core_texture.cpp',
)

dxmt9_chunk_validate_src = files('provider/wire/device_c_chunk_validate.cpp')
dxmt9_device_c_trace_src = files('provider/wire/device_c_trace.cpp')
dxmt9_pe_producer_src = files('pe/recorder/d3d9_pe_producer.cpp')

dxmt9_frontend_provider_srcs = files(
  'provider/ingress/device_c_direct_queue.cpp',
  'provider/ingress/device_c_direct_wire_ingress.cpp',
  'provider/wire/device_c_chunk_registry.cpp',
  'provider/wire/device_c_chunk_validate.cpp',
  'provider/api/device_c_present_surface.cpp',
  'provider/api/device_c_factory.cpp',
  'provider/api/device_c_format_utils.cpp',
  'provider/api/device_c_marshal.cpp',
  'provider/api/device_c_resources.cpp',
  'provider/api/device_c_resources_buffer.cpp',
  'provider/api/device_c_resources_texture.cpp',
  'provider/api/device_c_shader_dump.cpp',
  'provider/api/device_c_shader_vdecl.cpp',
  'provider/api/device_c_state.cpp',
  'provider/api/device_c_swapchain_query_stateblock.cpp',
  'provider/api/device_c_wire_identity.cpp',
)

if host_machine.system() == 'darwin'
  dxmt9_frontend_provider_srcs += files('provider/wire/device_c_trace.cpp')
endif

dxmt9_pe_core_srcs = files(
  'pe/device/d3d9_pe_trace.cpp',
  'pe/device/d3d9_pe_factory.cpp',
  'pe/abi/d3d9_pe_sdk_constants_assert.cpp',
  'pe/resources/d3d9_pe_wsi.cpp',
  'pe/device/d3d9_pe_device.cpp',
  'pe/device/d3d9_pe_device_swvp.cpp',
  'pe/device/d3d9_pe_device_com_cold.cpp',
  'pe/device/d3d9_pe_device_com_queries.cpp',
  'pe/device/d3d9_pe_device_com_resources.cpp',
  'pe/device/d3d9_pe_device_recorder.cpp',
  'pe/device/d3d9_pe_device_recorder_draw.cpp',
  'pe/device/d3d9_pe_device_recorder_upload.cpp',
  'pe/swvp/d3d9_pe_process_vertices.cpp',
  'pe/swvp/d3d9_pe_process_vertices_ffp.cpp',
  'pe/swvp/d3d9_pe_process_vertices_layout.cpp',
  'pe/swvp/d3d9_pe_process_vertices_vs.cpp',
  'pe/recorder/d3d9_pe_producer.cpp',
  'pe/resources/d3d9_pe_device_child_buffer.cpp',
  'pe/device/d3d9_pe_child_context.cpp',
  'pe/resources/d3d9_pe_device_child_misc.cpp',
  'pe/resources/d3d9_pe_device_child_shader.cpp',
  'pe/resources/d3d9_pe_device_child_surface.cpp',
  'pe/resources/d3d9_pe_device_child_texture.cpp',
)

dxmt9_frontend_export_srcs = files(
  'pe/device/d3d9_pe_exports.cpp',
  'pe/state/d3d9_pe_validator.cpp',
)

dxmt9_d3d9_wire_inc = include_directories('wire')
dxmt9_d3d9_root_inc = include_directories('.')

if host_machine.system() == 'windows'
  cpp = meson.get_compiler('cpp')
  dxguid_dep = cpp.find_library('dxguid', required: true)
  gdi32_dep = cpp.find_library('gdi32', required: true)

  dxmt9_pe_core_lib = static_library(
    'dxmt9_pe_core',
    dxmt9_pe_core_srcs,
    include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc],
    dependencies: [dxmt9_util_dep, gdi32_dep],
    install: false,
  )

  dxmt9_pe_core_dep = declare_dependency(
    link_with: dxmt9_pe_core_lib,
    include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc],
    dependencies: [dxmt9_util_dep, gdi32_dep],
  )
endif

if host_machine.system() != 'windows'
  dxmt9_d3d9_runtime_inc = include_directories('../dxmt9')

  dxmt9_frontend_core_lib = static_library(
    'dxmt9_frontend_core',
    dxmt9_frontend_core_srcs,
    include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc, dxmt9_d3d9_runtime_inc],
    dependencies: [dxmt9_util_dep],
    install: false,
  )

  dxmt9_frontend_core_dep = declare_dependency(
    link_with: dxmt9_frontend_core_lib,
    include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc, dxmt9_d3d9_runtime_inc],
    dependencies: [dxmt9_util_dep],
  )

  dxmt9_frontend_provider_lib = static_library(
    'dxmt9_frontend_provider',
    dxmt9_frontend_provider_srcs,
    include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc, dxmt9_d3d9_runtime_inc],
    dependencies: [
      dxmt9_util_dep,
      dxmt9_frontend_core_dep,
    ],
    install: false,
  )

  dxmt9_frontend_provider_dep = declare_dependency(
    link_with: dxmt9_frontend_provider_lib,
    include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc, dxmt9_d3d9_runtime_inc],
    dependencies: [
      dxmt9_util_dep,
      dxmt9_frontend_core_dep,
    ],
  )

  dxmt9_frontend_dep = declare_dependency(
    include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc, dxmt9_d3d9_runtime_inc],
    dependencies: [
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
    include_directories: [dxmt9_inc, bridge_gen_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc, dxmt9_winemetal_internal_inc],
    dependencies: dxmt9_d3d9_forwarder_deps,
    cpp_args: dxmt9_d3d9_forwarder_cpp_args,
    install: false,
  )

  dxmt9_d3d9_forwarder_dep = declare_dependency(
    link_with: dxmt9_d3d9_forwarder_lib,
    include_directories: [dxmt9_inc, bridge_gen_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc, dxmt9_winemetal_internal_inc],
    dependencies: dxmt9_d3d9_forwarder_deps,
  )
endif
