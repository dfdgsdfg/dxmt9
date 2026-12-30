dxmt9_runtime_root_inc = include_directories('.')

# The SDK is compiled and linked privately. No SDK include directory or type
# propagates through dxmt9_runtime_dep or the generated PE bridge.
dxmt9_trace_srcs = files(
  'tracing/dxmt9_trace.cpp',
  'tracing/trigger_policy.cpp',
  'tracing/dxmt9_trace_triggers.cpp',
  'tracing/dxmt9_trace_control.cpp',
  'tracing/dxmt9_trace_writer.cpp',
  'tracing/config.cpp',
  'tracing/artifact.cpp',
  'tracing/relations.cpp',
  'tracing/dxmt9_trace_bindings.cpp',
  'tracing/dxmt9_trace_gpu.cpp',
)
dxmt9_trace_links = []
dxmt9_trace_inc = []
dxmt9_trace_args = ['-DDXMT9_HAS_PERFETTO=0']
if get_option('dxmt9_perfetto')
  dxmt9_perfetto_project = subproject('perfetto')
  dxmt9_perfetto_private_dep = dxmt9_perfetto_project.get_variable('perfetto_private_dep')
  dxmt9_perfetto_export = static_library(
    'dxmt9_perfetto_export', 'tracing/perfetto_export.cpp',
    include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
    dependencies: dxmt9_perfetto_private_dep,
    gnu_symbol_visibility: 'hidden',
    install: false,
  )
  dxmt9_trace_links += dxmt9_perfetto_export
  dxmt9_trace_args = ['-DDXMT9_HAS_PERFETTO=1']
endif
dxmt9_trace_lib = static_library(
  'dxmt9_trace', dxmt9_trace_srcs,
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc] + dxmt9_trace_inc,
  cpp_args: dxmt9_trace_args,
  objcpp_args: dxmt9_trace_args,
  link_with: dxmt9_trace_links,
  dependencies: [dxmt9_util_dep],
  install: false,
)
dxmt9_trace_dep = declare_dependency(
  link_with: dxmt9_trace_lib,
  include_directories: [dxmt9_runtime_root_inc],
  dependencies: dependency('appleframeworks', modules: ['Foundation', 'IOSurface', 'Metal']),
)

dxmt9_shader_service_core_srcs = files('shader/service/dxmt9_shader_service.cpp')

# Shader-source-generation pipeline — used by both the GPU runtime (encoders
# + pipeline cache) AND the ELF winemetal_dxmt9.so unix module (for the shader
# __wine_unix_call handlers). Listed once here, compiled into runtime_lib
# below; the unix module compiles the same .cpp files into its own TU so
# winemetal_dxmt9.so resolves shader_service::compile without dragging the GPU
# runtime in.
dxmt9_shader_pipeline_srcs = files(
  'shader/abi/dxmt9_ffp_vertex_layout.cpp',
  'shader/abi/dxmt9_shader_vsout_layout.cpp',
  'shader/d3dbc/dxmt9_shader_decoder.cpp',
  'shader/ir/dxmt9_ffp_ir_lower.cpp',
  'shader/ir/dxmt9_shader_d3dbc_trace.cpp',
  'shader/ir/dxmt9_shader_d3dbc_validator_client.cpp',
  'shader/ir/dxmt9_shader_ir_trace.cpp',
  'shader/ir/dxmt9_shader_ssa_ir.cpp',
  'shader/ir/dxmt9_shader_ssa_lower.cpp',
  'shader/ir/dxmt9_shader_ssa_opt.cpp',
  'shader/runtime_abi/dxmt9_shader_msl_trace.cpp',
  'shader/runtime_abi/dxmt9_shader_msl_validator_client.cpp',
  'shader/runtime_abi/dxmt9_shader_pp_narrow.cpp',
  'shader/runtime_abi/dxmt9_shader_runtime_abi.cpp',
  'shader/msl/dxmt9_ffp_shaders.cpp',
  'shader/msl/dxmt9_shader_runtime_msl.cpp',
  'shader/msl/dxmt9_shader_sources.cpp',
  'shader/air/dxmt9_air_bitcode_writer.cpp',
  'shader/air/dxmt9_shader_air_builder.cpp',
  'shader/air/dxmt9_shader_air_emitter.cpp',
  'shader/air/dxmt9_shader_air_ops.cpp',
  'shader/air/dxmt9_shader_air_trace.cpp',
  'shader/air/dxmt9_shader_air_validator_client.cpp',
  'shader/service/dxmt9_draw_shader.cpp',
  'shader/service/dxmt9_shader_request.cpp',
  'shader/service/dxmt9_shader_translator.cpp',
  'util/dxmt9_lean_validator_process.cpp',
)

dxmt9_shader_ssa_msl_test_src = files('shader/msl/dxmt9_shader_ssa_msl.cpp')

dxmt9_runtime_srcs = files(
  'metal/tbdr/dxmt9_direct_metal_encoder_core.cpp',
  'metal/encoder/dxmt9_direct_metal_pass.mm',
  'metal/encoder/dxmt9_direct_metal_constants.cpp',
  'metal/encoder/dxmt9_direct_metal_draw.mm',
  'metal/encoder/dxmt9_direct_metal_prefetch.mm',
  'metal/encoder/dxmt9_direct_metal_rings.mm',
  'metal/encoder/dxmt9_direct_metal_ops.mm',
  'metal/encoder/dxmt9_direct_metal_encoder.mm',
  'metal/state/dxmt9_direct_encode_state.cpp',
  'metal/tbdr/dxmt9_tbdr_lowering_trace.cpp',
  'metal/tbdr/dxmt9_tbdr_validator_client.cpp',
  'metal/tbdr/dxmt9_cross_validator_client.cpp',
  'metal/hal/dxmt9_command_queue.mm',
  'metal/runtime/dxmt9_direct_encode_worker.mm',
  'metal/state/dxmt9_direct_wire_storage.cpp',
  'metal/state/dxmt9_direct_encode_queue.cpp',
  'metal/hal/dxmt9_blit_encoders.mm',
  'metal/runtime/dxmt9_device.mm',
  'metal_base/dxmt9_format_convert.cpp',
  'metal/hal/dxmt9_metal4_backend.mm',
  'resources/heap/dxmt9_heap_manager.mm',
  'resources/heap/dxmt9_residency_set.mm',
  'metal/hal/dxmt9_resource_initializer.mm',
  'resources/pool/dxmt9_resource_pool.mm',
  'resources/pool/dxmt9_resource_pool_buffer.mm',
  'resources/pool/dxmt9_resource_pool_texture.mm',
  'pipeline/archive/dxmt9_archive_coordinator.mm',
  'pipeline/archive/dxmt9_archive_prewarm.mm',
  'shader/abi/dxmt9_draw_state.cpp',
  'pipeline/archive/dxmt9_metal_async_compile.mm',
  'pipeline/cache/dxmt9_pipeline_cache.mm',
  'pipeline/cache/dxmt9_pipeline_key.cpp',
  'pipeline/cache/dxmt9_pipeline_state_cache.mm',
  'pipeline/archive/dxmt9_shader_archive.mm',
  'present/async/dxmt9_async_presenter.mm',
  'present/hud/dxmt9_hud.mm',
  'present/wsi/dxmt9_presenter.mm',
  'present/wsi/dxmt9_presenter_macdrv.mm',
  'perf/dxmt9_debug_trace.cpp',
  'perf/dxmt9_flight_recorder.cpp',
  'perf/dxmt9_perf_counters.cpp',
  'perf/dxmt9_perf_counters_output.cpp',
  'perf/dxmt9_perf_counters_report.cpp',
  'perf/dxmt9_pso_cache_diagnostics.cpp',
  'perf/dxmt9_queue_trace.cpp',
  'perf/dxmt9_upload_arena_lock_diag.cpp',
) + dxmt9_shader_pipeline_srcs

dxmt9_direct_encode_state_src = files('metal/state/dxmt9_direct_encode_state.cpp')
dxmt9_direct_wire_storage_src = files('metal/state/dxmt9_direct_wire_storage.cpp')
dxmt9_direct_encode_queue_src = files('metal/state/dxmt9_direct_encode_queue.cpp')
dxmt9_direct_metal_encoder_core_src = files('metal/tbdr/dxmt9_direct_metal_encoder_core.cpp')
dxmt9_tbdr_validator_client_src = files(
  'metal/tbdr/dxmt9_tbdr_validator_client.cpp',
  'util/dxmt9_lean_validator_process.cpp',
)
dxmt9_direct_wire_cpu_srcs = dxmt9_direct_metal_encoder_core_src + dxmt9_direct_encode_state_src + dxmt9_direct_wire_storage_src + dxmt9_direct_encode_queue_src
dxmt9_perf_cpu_srcs = files(
  'perf/dxmt9_flight_recorder.cpp',
  'perf/dxmt9_upload_arena_lock_diag.cpp',
  'perf/dxmt9_perf_counters.cpp',
  'perf/dxmt9_perf_counters_output.cpp',
  'perf/dxmt9_perf_counters_report.cpp',
  'perf/dxmt9_queue_trace.cpp',
)
dxmt9_ephyra_shader_msl_srcs = files(
  'shader/abi/dxmt9_ffp_vertex_layout.cpp',
  'shader/abi/dxmt9_shader_vsout_layout.cpp',
  'shader/d3dbc/dxmt9_shader_decoder.cpp',
  'shader/ir/dxmt9_ffp_ir_lower.cpp',
  'shader/ir/dxmt9_shader_d3dbc_trace.cpp',
  'shader/ir/dxmt9_shader_d3dbc_validator_client.cpp',
  'shader/ir/dxmt9_shader_ir_trace.cpp',
  'shader/ir/dxmt9_shader_ssa_ir.cpp',
  'shader/ir/dxmt9_shader_ssa_lower.cpp',
  'shader/ir/dxmt9_shader_ssa_opt.cpp',
  'shader/runtime_abi/dxmt9_shader_msl_trace.cpp',
  'shader/runtime_abi/dxmt9_shader_msl_validator_client.cpp',
  'shader/runtime_abi/dxmt9_shader_pp_narrow.cpp',
  'shader/runtime_abi/dxmt9_shader_runtime_abi.cpp',
  'shader/msl/dxmt9_ffp_shaders.cpp',
  'shader/msl/dxmt9_shader_runtime_msl.cpp',
  'shader/msl/dxmt9_shader_sources.cpp',
  'shader/msl/dxmt9_shader_ssa_msl.cpp',
  'shader/service/dxmt9_draw_shader.cpp',
  'shader/service/dxmt9_shader_request.cpp',
  'shader/service/dxmt9_shader_translator.cpp',
  'util/dxmt9_lean_validator_process.cpp',
)

dxmt9_runtime_cpp_args = []

dxmt9_shader_service_core_lib = static_library(
  'dxmt9_shader_service_core',
  dxmt9_shader_service_core_srcs,
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_util_dep],
  install: false,
)

dxmt9_shader_service_core_dep = declare_dependency(
  link_with: dxmt9_shader_service_core_lib,
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_util_dep],
)

dxmt9_runtime_lib = static_library(
  'dxmt9_runtime',
  dxmt9_runtime_srcs,
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_d3d9_wire_inc],
  cpp_args: dxmt9_runtime_cpp_args,
  objcpp_args: dxmt9_runtime_cpp_args,
  dependencies: [dxmt9_util_dep, dxmt9_trace_dep],
  install: false,
)

dxmt9_runtime_dep = declare_dependency(
  link_with: dxmt9_runtime_lib,
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_d3d9_wire_inc],
  dependencies: [dxmt9_util_dep, dxmt9_trace_dep],
)
