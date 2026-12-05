# The SDK is compiled and linked privately. No SDK include directory or type
# propagates through dxmt9_runtime_dep or the generated PE bridge.
dxmt9_trace_srcs = files(
  'dxmt9_trace.cpp',
  'tracing/config.cpp',
  'tracing/artifact.cpp',
  'tracing/relations.cpp',
  'dxmt9_trace_bindings.cpp',
  'dxmt9_trace_gpu.cpp',
  'dxmt9_trace_gpu.mm',
  'dxmt9_trace_gpu_bridge.mm',
  'observations/gpu_source.mm',
)
dxmt9_trace_links = []
dxmt9_trace_inc = []
dxmt9_trace_args = ['-DDXMT9_HAS_PERFETTO=0']
if get_option('dxmt9_perfetto')
  dxmt9_perfetto_project = subproject('perfetto')
  dxmt9_perfetto_private_dep = dxmt9_perfetto_project.get_variable('perfetto_private_dep')
  dxmt9_perfetto_export = static_library(
    'dxmt9_perfetto_export', 'tracing/perfetto_export.cpp',
    include_directories: [dxmt9_inc, include_directories('..')],
    dependencies: dxmt9_perfetto_private_dep,
    gnu_symbol_visibility: 'hidden',
    install: false,
  )
  dxmt9_trace_links += dxmt9_perfetto_export
  dxmt9_trace_args = ['-DDXMT9_HAS_PERFETTO=1']
endif
dxmt9_trace_lib = static_library(
  'dxmt9_trace', dxmt9_trace_srcs,
  include_directories: [dxmt9_inc, include_directories('..')] + dxmt9_trace_inc,
  cpp_args: dxmt9_trace_args,
  objcpp_args: dxmt9_trace_args,
  link_with: dxmt9_trace_links,
  dependencies: [dxmt9_util_dep],
  install: false,
)
dxmt9_trace_dep = declare_dependency(
  link_with: dxmt9_trace_lib,
  dependencies: dependency('appleframeworks', modules: ['Foundation', 'Metal']),
)

dxmt9_shader_service_core_srcs = files('dxmt9_shader_service.cpp')
dxmt9_provider_service_abi_srcs = files('dxmt9_shader_service_exports.cpp')

# Shader-source-generation pipeline — used by both the GPU runtime (encoders
# + pipeline cache) AND the ELF winemetal_dxmt9.so unix module (for the shader
# __wine_unix_call handlers). Listed once here, compiled into runtime_lib
# below; the unix module compiles the same .cpp files into its own TU so
# winemetal_dxmt9.so resolves shader_service::compile without dragging the GPU
# runtime in.
dxmt9_shader_pipeline_srcs = files(
  'dxmt9_draw_shader.cpp',
  'dxmt9_ffp_shaders.cpp',
  'dxmt9_shader_decoder.cpp',
  'dxmt9_shader_metal_ir.cpp',
  'dxmt9_shader_request.cpp',
  'dxmt9_shader_sources.cpp',
)

dxmt9_runtime_srcs = files(
  'dxmt9_direct_metal_encoder_core.cpp',
  'dxmt9_direct_metal_pass.mm',
  'dxmt9_direct_metal_draw.mm',
  'dxmt9_direct_metal_ops.mm',
  'dxmt9_direct_metal_encoder.mm',
  'dxmt9_direct_encode_state.cpp',
  'dxmt9_archive_prewarm.cpp',
  'dxmt9_argbuf_hybrid.cpp',
  'dxmt9_command_queue.cpp',
  'dxmt9_direct_wire_storage.cpp',
  'dxmt9_direct_encode_queue.cpp',
  'dxmt9_cpu_supply_trace.cpp',
  'dxmt9_append_diag.cpp',
  'dxmt9_wait_trace.cpp',
  'dxmt9_command_queue_cpu_ready_session.cpp',
  'dxmt9_compat.cpp',
  'dxmt9_capture.cpp',
  'dxmt9_render_tape_topology_observer.cpp',
  'dxmt9_render_tape_topology_scope.cpp',
  'dxmt9_render_tape_emission_observer.cpp',
  'dxmt9_blit_encoders.cpp',
  'dxmt9_d24s8_checkpoint.mm',
  'dxmt9_debug_alloc_guard.cpp',
  'dxmt9_debug_trace.cpp',
  'dxmt9_device.cpp',
  'dxmt9_draw_encoder_chunk.mm',
  'dxmt9_draw_encoder_draw.mm',
  'dxmt9_draw_encoder_diagnostics.mm',
  'dxmt9_draw_encoder_hazard.mm',
  'dxmt9_render_pass_encoder.mm',
  'dxmt9_render_pass_lifecycle.mm',
  'dxmt9_encode_partition.cpp',
  'dxmt9_parallel_render_pass.cpp',
  'dxmt9_parallel_render_pass_metal.mm',
  'dxmt9_encode_session.mm',
  'dxmt9_encode_session_storage_internal.mm',
  'dxmt9_draw_state.cpp',
  'dxmt9_format_convert.cpp',
  'dxmt9_heap_manager.cpp',
  'dxmt9_pipeline_cache.cpp',
  'dxmt9_pso_cache_diagnostics.cpp',
  'dxmt9_resource_initializer.mm',
  'dxmt9_resource_pool.cpp',
  'dxmt9_shader_archive.cpp',
  'dxmt9_hud.mm',
  'dxmt9_perf_counters.cpp',
  'dxmt9_perf_counters_output.cpp',
  'dxmt9_perf_counters_report.cpp',
  'dxmt9_perf_counters_test.cpp',
  'dxmt9_presenter.mm',
  'dxmt9_presenter_macdrv.cpp',
  'dxmt9_signposts.cpp',
  'dxmt9_session_release.cpp',
  'dxmt9_scheduling_progress_watchdog.cpp',
  'dxmt9_source_payload.cpp',
  'dxmt9_source_semantics.cpp',
  'dxmt9_transient_resource_arena.cpp',
  'dxmt9_upload_arena_lock_diag.cpp',
  'dxmt9_queue.cpp',
  'dxmt9_queue_trace.cpp',
  'dxmt9_uniform_dirty.cpp',
  'framegraph/fg_builder.cpp',
  'framegraph/fg_debug_export.cpp',
  'framegraph/fg_optimizer_fixture.cpp',
  'framegraph/fg_linearizer.cpp',
  'framegraph/fg_multi_source_planner.cpp',
  'framegraph/fg_optimizer.cpp',
  'framegraph/fg_optimizer/dce.cpp',
  'framegraph/fg_optimizer/lifetime.cpp',
  'framegraph/fg_optimizer/loadstore.cpp',
  'framegraph/fg_optimizer/memoryless.cpp',
  'framegraph/fg_optimizer/passcoalesce.cpp',
  'framegraph/fg_optimizer/reorder.cpp',
  'render/backend_factory.cpp',
  'render/dag_observer.cpp',
  'render/decision_recorder.cpp',
  'render/deferred_terminal_suffix.cpp',
  'render/framegraph_backend.cpp',
  'render/encode_session_admission.cpp',
  'render/session_source_policy.cpp',
  'render/traditional_backend.cpp',
) + dxmt9_shader_pipeline_srcs

dxmt9_runtime_internal_inc = include_directories('.', '..')

# Per-draw heap-allocation guard. The `auto` feature value derives from
# buildtype: enabled only for explicit `buildtype=debug`. Repo default
# (`debugoptimized`) leaves the guard compiled out so CI behaves as before.
# Manual override via `-Ddxmt9_per_draw_alloc_guard=enabled|disabled` always
# wins. Runtime behavior (when compiled in): guard is ON by default; set
# DXMT_DEBUG_NO_PER_DRAW_ALLOC=0 in the env to opt out.
dxmt9_per_draw_alloc_guard_opt = get_option('dxmt9_per_draw_alloc_guard')
if dxmt9_per_draw_alloc_guard_opt.enabled() or (
  dxmt9_per_draw_alloc_guard_opt.auto() and get_option('buildtype') == 'debug'
)
  dxmt9_runtime_cpp_args = ['-DDXMT_DEBUG_NO_PER_DRAW_ALLOC=1']
else
  dxmt9_runtime_cpp_args = []
endif

dxmt9_shader_service_core_lib = static_library(
  'dxmt9_shader_service_core',
  dxmt9_shader_service_core_srcs,
  include_directories: [dxmt9_inc, dxmt9_runtime_internal_inc],
  dependencies: [dxmt9_util_dep],
  install: false,
)

dxmt9_shader_service_core_dep = declare_dependency(
  link_with: dxmt9_shader_service_core_lib,
  include_directories: [dxmt9_inc, dxmt9_runtime_internal_inc],
  dependencies: [dxmt9_util_dep],
)

dxmt9_runtime_lib = static_library(
  'dxmt9_runtime',
  dxmt9_runtime_srcs,
  include_directories: [dxmt9_inc, dxmt9_runtime_internal_inc],
  cpp_args: dxmt9_runtime_cpp_args,
  objcpp_args: dxmt9_runtime_cpp_args,
  dependencies: [dxmt9_util_dep, dxmt9_trace_dep],
  install: false,
)

dxmt9_runtime_dep = declare_dependency(
  link_with: dxmt9_runtime_lib,
  include_directories: [dxmt9_inc, dxmt9_runtime_internal_inc],
  dependencies: [dxmt9_util_dep, dxmt9_trace_dep],
)
