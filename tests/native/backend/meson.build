direct_wire_metal_oracle_spec = executable(
  'dxmt9-direct-wire-metal-oracle-spec', 'direct_wire_metal_oracle_spec.mm',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep,
    dependency('appleframeworks', modules: ['Foundation', 'Metal'])],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-direct-wire-metal-oracle-spec', direct_wire_metal_oracle_spec,
  env: dxmt9_native_test_env_vars + ['MTL_DEBUG_LAYER=1'],
  is_parallel: false, timeout: 60,
  suite: ['metal', 'gpu'],)

pass_lowering_differential_oracle_spec = executable(
  'dxmt9-pass-lowering-differential-oracle-spec', 'pass_lowering_differential_oracle_spec.mm',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep,
    dependency('appleframeworks', modules: ['Foundation', 'Metal'])],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pass-lowering-differential-oracle-spec', pass_lowering_differential_oracle_spec,
  env: dxmt9_native_test_env_vars + ['MTL_DEBUG_LAYER=1'],
  is_parallel: false, timeout: 60,
  suite: ['metal', 'gpu'],)

direct_wire_metal_lifecycle_spec = executable(
  'dxmt9-direct-wire-metal-lifecycle-spec', 'direct_wire_metal_lifecycle_spec.mm',
  include_directories: [dxmt9_inc, dxmt9_d3d9_wire_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_winemetal_dep,
    dependency('appleframeworks', modules: ['Foundation', 'Metal'])],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-direct-wire-metal-lifecycle-spec', direct_wire_metal_lifecycle_spec,
  env: dxmt9_native_test_env_vars + ['MTL_DEBUG_LAYER=1'],
  is_parallel: false, timeout: 30,
  suite: ['metal', 'gpu'],)

dxmt9_direct_wire_cpu_test_lib = static_library(
  'dxmt9_direct_wire_cpu_test',
  dxmt9_direct_wire_cpu_srcs,
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc],
  dependencies: [dxmt9_util_dep, dxmt9_trace_dep],
  install: false,
)
dxmt9_direct_wire_cpu_test_dep = declare_dependency(
  link_with: dxmt9_direct_wire_cpu_test_lib,
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc],
  dependencies: [dxmt9_util_dep, dxmt9_trace_dep],
)

direct_wire_encode_spec = executable(
  'dxmt9-direct-wire-encode-spec', 'direct_wire_encode_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_d3d9_wire_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_util_dep, dxmt9_direct_wire_cpu_test_dep],
)
test('dxmt9-direct-wire-encode-spec', direct_wire_encode_spec, suite: ['metal', 'cpu'])

direct_wire_queue_spec = executable(
  'dxmt9-direct-wire-queue-spec', 'direct_wire_queue_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dependency('threads'), dxmt9_direct_wire_cpu_test_dep],
)
test('dxmt9-direct-wire-queue-spec', direct_wire_queue_spec, suite: ['metal', 'cpu'])

direct_wire_storage_spec = executable(
  'dxmt9-direct-wire-storage-spec', 'direct_wire_storage_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: dxmt9_direct_wire_cpu_test_dep,
)
test('dxmt9-direct-wire-storage-spec', direct_wire_storage_spec, suite: ['metal', 'cpu'])

direct_wire_state_spec = executable(
  'dxmt9-direct-wire-state-spec', 'direct_wire_state_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc, dxmt9_runtime_root_inc],
  dependencies: dxmt9_direct_wire_cpu_test_dep,
)
test('dxmt9-direct-wire-state-spec', direct_wire_state_spec, suite: ['metal', 'cpu'])

direct_wire_predicates_spec = executable(
  'dxmt9-direct-wire-predicates-spec', 'direct_wire_predicates_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
)
test('dxmt9-direct-wire-predicates-spec', direct_wire_predicates_spec, suite: ['metal', 'cpu'])

query_covered_pending_spec = executable(
  'dxmt9-query-covered-pending-spec', 'query_covered_pending_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_util_internal_inc],
)
test('dxmt9-query-covered-pending-spec', query_covered_pending_spec,
     env: dxmt9_native_test_env,
  suite: ['metal', 'cpu'],)
test('dxmt9-query-covered-pending-sync-disabled-spec', query_covered_pending_spec,
     args: ['--expect-disabled'], env: dxmt9_native_test_env_vars + [
       'DXMT9_QUERY_COVERED_PENDING=1', 'DXMT9_ASYNC_QUERY_FENCES=0'],
  suite: ['metal', 'cpu'],)

query_receipt_observer_spec = executable(
  'dxmt9-query-receipt-observer-spec', 'query_receipt_observer_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc], dependencies: [dxmt9_util_dep, dxmt9_trace_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-query-receipt-observer-spec', query_receipt_observer_spec,
     env: dxmt9_native_test_env,
  suite: ['observability', 'cpu'],)

query_replay_receipt_spec = executable(
  'dxmt9-query-replay-receipt-spec', 'query_replay_receipt_spec.cpp',
  include_directories: dxmt9_inc,
)
test('dxmt9-query-replay-receipt-spec', query_replay_receipt_spec,
     env: dxmt9_native_test_env,
  suite: ['metal', 'cpu'],)

query_replay_drain_observer_spec = executable(
  'dxmt9-query-replay-drain-observer-spec', 'query_replay_drain_observer_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc, dxmt9_runtime_root_inc],
  dependencies: dxmt9_util_dep,
)
test('dxmt9-query-replay-drain-observer-spec', query_replay_drain_observer_spec,
     env: dxmt9_native_test_env,
  suite: ['observability', 'cpu'],)

query_bridge_poll_observer_spec = executable(
  'dxmt9-query-bridge-poll-observer-spec', 'query_bridge_poll_observer_spec.cpp',
  include_directories: dxmt9_inc, dependencies: dxmt9_util_dep,
)
test('dxmt9-query-bridge-poll-observer-spec', query_bridge_poll_observer_spec,
     env: dxmt9_native_test_env,
  suite: ['observability', 'cpu'],)

query_timeline_observer_spec = executable(
  'dxmt9-query-timeline-observer-spec', 'query_timeline_observer_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc], dependencies: dxmt9_util_dep,
)
test('dxmt9-query-timeline-observer-spec', query_timeline_observer_spec,
     env: dxmt9_native_test_env,
  suite: ['observability', 'cpu'],)

query_end_marker_spec = executable(
  'dxmt9-query-end-marker-spec', 'query_end_marker_spec.cpp',
  include_directories: dxmt9_inc,
)
test('dxmt9-query-end-marker-spec', query_end_marker_spec,
     env: dxmt9_native_test_env,
  suite: ['metal', 'cpu'],)

query_upload_tracker_spec = executable(
  'dxmt9-query-upload-tracker-spec', 'query_upload_tracker_spec.cpp',
  include_directories: dxmt9_inc,
)
test('dxmt9-query-upload-tracker-spec', query_upload_tracker_spec,
     env: dxmt9_native_test_env,
  suite: ['metal', 'cpu'],)

metal_shader_compile_profile_spec = executable(
  'dxmt9-metal-shader-compile-profile-spec',
  'metal_shader_compile_profile_spec.mm',
  objcpp_args: ['-fobjc-arc'],
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_winemetal_dep,
    dependency('appleframeworks', modules: ['Foundation', 'Metal'])],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-metal-shader-compile-profile-spec', metal_shader_compile_profile_spec,
  env: dxmt9_native_test_env_vars + ['MTL_DEBUG_LAYER=1', 'MTL_SHADER_VALIDATION=1'],
  is_parallel: false,
  timeout: 30,
  suite: ['pipeline', 'gpu'],)

partial_clear_spec = executable(
  'dxmt9-partial-clear-spec',
  ['partial_clear_spec.cpp', 'partial_clear_metal_helper.mm'],
  objcpp_args: ['-fobjc-arc'],
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [
    dxmt9_dep,
    dxmt9_frontend_dep,
    dxmt9_winemetal_dep,
    dependency('appleframeworks', modules: ['Foundation', 'Metal']),
  ],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-partial-clear-spec', partial_clear_spec,
     env: dxmt9_native_test_env_vars + ['MTL_DEBUG_LAYER=1'],
     is_parallel: false,
     timeout: 30,
  suite: ['metal', 'gpu'],)

ffp_key_determinism_spec = executable(
  'dxmt9-ffp-key-determinism-spec',
  'ffp_key_determinism_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-ffp-key-determinism-spec', ffp_key_determinism_spec,
     env: dxmt9_native_test_env,
  suite: ['pipeline', 'cpu'],)

ffp_triadic_msl_spec = executable(
  'dxmt9-ffp-triadic-msl-spec',
  'ffp_triadic_msl_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-ffp-triadic-msl-spec', ffp_triadic_msl_spec,
     env: dxmt9_native_test_env,
  suite: ['shader', 'cpu'],)

present_acquire_policy_spec = executable(
  'dxmt9-present-acquire-policy-spec',
  'present_acquire_policy_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-present-acquire-policy-spec', present_acquire_policy_spec,
     env: dxmt9_native_test_env,
  suite: ['present', 'cpu'],)

present_boundary_policy_spec = executable(
  'dxmt9-present-boundary-policy-spec',
  'present_boundary_policy_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-present-boundary-policy-spec', present_boundary_policy_spec,
     env: dxmt9_native_test_env,
  suite: ['present', 'cpu'],)

present_disable_vsync_spec = executable(
  'dxmt9-present-disable-vsync-spec',
  'present_disable_vsync_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-present-disable-vsync-spec', present_disable_vsync_spec,
     env: dxmt9_native_test_env,
  suite: ['present', 'cpu'],)

archive_prewarm_spec = executable(
  'dxmt9-archive-prewarm-spec',
  'archive_prewarm_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-archive-prewarm-spec', archive_prewarm_spec,
     env: dxmt9_native_test_env,
  suite: ['pipeline', 'cpu'],)

pso_cache_diagnostics_spec = executable(
  'dxmt9-pso-cache-diagnostics-spec',
  'pso_cache_diagnostics_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pso-cache-diagnostics-spec', pso_cache_diagnostics_spec,
     env: dxmt9_native_test_env,
  suite: ['observability', 'cpu'],)

blend_op_family_spec = executable(
  'dxmt9-blend-op-family-spec',
  'blend_op_family_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-blend-op-family-spec', blend_op_family_spec, suite: ['pipeline', 'cpu'])

resource_lifetime_spec = executable(
  'dxmt9-resource-lifetime-spec',
  'resource_lifetime_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-resource-lifetime-spec', resource_lifetime_spec,
     env: dxmt9_native_test_env,
  suite: ['resources', 'cpu'],)

process_memory_observer_spec = executable(
  'dxmt9-process-memory-observer-spec',
  'process_memory_observer_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-process-memory-observer-spec',
     process_memory_observer_spec,
     env: dxmt9_native_test_env,
  suite: ['observability', 'cpu'],)

sampler_implicit_lod_metal_spec = executable(
  'dxmt9-sampler-implicit-lod-metal-spec',
  'sampler_implicit_lod_metal_spec.mm',
  include_directories: dxmt9_inc,
  dependencies: [
    dxmt9_dep,
    dependency('appleframeworks', modules: ['Foundation', 'Metal']),
  ],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-sampler-implicit-lod-metal-spec',
     sampler_implicit_lod_metal_spec,
     env: dxmt9_native_test_env_vars + ['MTL_DEBUG_LAYER=1'],
     is_parallel: false,
     timeout: 30,
  suite: ['metal', 'gpu'],)

wmt_generate_mipmaps_metal_spec = executable(
  'dxmt9-wmt-generate-mipmaps-metal-spec',
  'wmt_generate_mipmaps_metal_spec.mm',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [
    dxmt9_dep,
    dxmt9_winemetal_dep,
    dependency('appleframeworks', modules: ['Foundation', 'Metal']),
  ],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-wmt-generate-mipmaps-metal-spec',
     wmt_generate_mipmaps_metal_spec,
     env: dxmt9_native_test_env_vars + ['MTL_DEBUG_LAYER=1'],
     is_parallel: false,
     timeout: 30,
  suite: ['resources', 'gpu'],)

render_pass_roundtrip_metal_spec = executable(
  'dxmt9-render-pass-roundtrip-metal-spec',
  'render_pass_roundtrip_metal_spec.mm',
  dependencies: [dependency('appleframeworks', modules: ['Foundation', 'Metal'])],
  objcpp_args: ['-fobjc-arc'],
)
test('dxmt9-render-pass-roundtrip-metal-spec',
     render_pass_roundtrip_metal_spec,
     env: ['MTL_DEBUG_LAYER=1'],
     is_parallel: false,
     timeout: 60,
  suite: ['metal', 'gpu'],)

dxmt9_perf_cpu_test_lib = static_library(
  'dxmt9_perf_cpu_test',
  dxmt9_perf_cpu_srcs + dxmt9_device_c_trace_src,
  include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_util_dep, dxmt9_trace_dep],
  install: false,
)
dxmt9_perf_cpu_test_dep = declare_dependency(
  link_with: dxmt9_perf_cpu_test_lib,
  include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_util_dep, dxmt9_trace_dep],
)

upload_arena_lock_diag_spec = executable(
  'dxmt9-upload-arena-lock-diag-spec',
  'upload_arena_lock_diag_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_perf_cpu_test_dep, dxmt9_util_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-upload-arena-lock-diag-spec', upload_arena_lock_diag_spec,
     env: ['DXMT9_PERF_UPLOAD_ARENA_LOCK_SPLIT=1'],
  suite: ['observability', 'cpu'],)
test('dxmt9-upload-arena-lock-diag-off-spec', upload_arena_lock_diag_spec,
     env: ['DXMT9_PERF_UPLOAD_ARENA_LOCK_SPLIT=0'],
  suite: ['observability', 'cpu'],)

resource_hazard_spec = executable(
  'dxmt9-resource-hazard-spec',
  'resource_hazard_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-resource-hazard-spec', resource_hazard_spec, suite: ['resources', 'cpu'])

buffer_use_batch_spec = executable(
  'dxmt9-buffer-use-batch-spec',
  'buffer_use_batch_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-buffer-use-batch-spec', buffer_use_batch_spec,
     env: dxmt9_native_test_env_vars + ['DXMT9_PERF_UPLOAD_ARENA_LOCK_SPLIT=1'],
  suite: ['resources', 'cpu'],)

range_upload_lock_scope_spec = executable(
  'dxmt9-range-upload-lock-scope-spec',
  'range_upload_lock_scope_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-range-upload-lock-scope-spec', range_upload_lock_scope_spec,
     env: dxmt9_native_test_env, timeout: 30,
  suite: ['resources', 'cpu'],)
test('dxmt9-range-upload-retired-selector-spec', range_upload_lock_scope_spec,
     env: dxmt9_native_test_env_vars + ['DXMT9_LOCK_SCOPE_REFINEMENT=0'],
     timeout: 30,
  suite: ['resources', 'cpu'],)

resz_depth_resolve_spec = executable(
  'dxmt9-resz-depth-resolve-spec',
  'resz_depth_resolve_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_tests_native_core_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-resz-depth-resolve-spec', resz_depth_resolve_spec, suite: ['core', 'cpu'])

heap_pooling_spec = executable(
  'dxmt9-heap-pooling-spec',
  'heap_pooling_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-heap-pooling-spec', heap_pooling_spec, suite: ['resources', 'cpu'])

present_ordinal_boundary_spec = executable(
  'dxmt9-present-ordinal-boundary-spec',
  'present_ordinal_boundary_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-present-ordinal-boundary-spec', present_ordinal_boundary_spec,
     env: dxmt9_native_test_env,
  suite: ['metal', 'present', 'cpu'],)

producer_mark_reclaim_spec = executable(
  'dxmt9-producer-mark-reclaim-spec',
  'producer_mark_reclaim_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-producer-mark-reclaim-spec', producer_mark_reclaim_spec,
     env: dxmt9_native_test_env,
  suite: ['resources', 'cpu'],)

texture_upload_outcome_spec = executable(
  'dxmt9-texture-upload-outcome-spec',
  'texture_upload_outcome_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-texture-upload-outcome-spec', texture_upload_outcome_spec,
     env: dxmt9_native_test_env,
  suite: ['resources', 'cpu'],)

tracing_lifecycle_spec = executable(
  'dxmt9-tracing-lifecycle-spec', 'tracing_lifecycle_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_util_internal_inc],
)
test('dxmt9-tracing-lifecycle-spec', tracing_lifecycle_spec, suite: ['observability', 'cpu'])

tracing_gpu_spec = executable(
  'dxmt9-tracing-gpu-spec', 'tracing_gpu_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_trace_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-tracing-gpu-spec', tracing_gpu_spec, env: dxmt9_native_test_env, suite: ['observability', 'cpu'])

tracing_config_spec = executable(
  'dxmt9-tracing-config-spec', 'tracing_config_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_trace_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-tracing-config-spec', tracing_config_spec, suite: ['observability', 'cpu'])

tracing_runtime_spec = executable(
  'dxmt9-tracing-runtime-spec', 'tracing_runtime_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc, dxmt9_runtime_root_inc],
  cpp_args: ['-DDXMT9_TEST_PERFETTO=' + (get_option('dxmt9_perfetto') ? '1' : '0')],
  dependencies: [dxmt9_perf_cpu_test_dep, dxmt9_trace_dep, dxmt9_winemetal_dep, dxmt9_util_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-tracing-runtime-spec', tracing_runtime_spec, env: dxmt9_native_test_env, suite: ['observability', 'cpu'])

tracing_production_capture_spec = executable(
  'dxmt9-tracing-production-capture-spec', 'tracing_production_capture_spec.mm',
  include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc, dxmt9_runtime_root_inc],
  objcpp_args: ['-DDXMT9_TEST_PERFETTO=' + (get_option('dxmt9_perfetto') ? '1' : '0')],
  dependencies: [dxmt9_winemetal_dep, dxmt9_dep, dxmt9_frontend_dep,
    dependency('appleframeworks', modules: ['Foundation', 'Metal'])],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-tracing-production-capture', python3,
     args: [join_paths(meson.project_source_root(),
            'scripts/check/test_tracing_production_capture.py'),
            tracing_production_capture_spec.full_path()],
     env: dxmt9_native_test_env, is_parallel: false, timeout: 240,
  suite: ['observability', 'gpu'],)

tracing_artifact_spec = executable(
  'dxmt9-tracing-artifact-spec', 'tracing_artifact_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_trace_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-tracing-artifact-spec', tracing_artifact_spec, suite: ['observability', 'cpu'])

tracing_session_spec = executable(
  'dxmt9-tracing-session-spec', 'tracing_session_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  cpp_args: ['-DDXMT9_TEST_PERFETTO=' + (get_option('dxmt9_perfetto') ? '1' : '0')],
  dependencies: [dxmt9_trace_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-tracing-session-spec', tracing_session_spec, env: dxmt9_native_test_env, timeout: 30, suite: ['observability', 'cpu'])

tracing_relations_spec = executable(
  'dxmt9-tracing-relations-spec', 'tracing_relations_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_trace_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-tracing-relations-spec', tracing_relations_spec, suite: ['observability', 'cpu'])

shared_snapshot_spec = executable(
  'dxmt9-shared-snapshot-spec', 'shared_snapshot_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc], dependencies: dxmt9_util_dep,
)
test('dxmt9-shared-snapshot-spec', shared_snapshot_spec, env: dxmt9_native_test_env, suite: ['observability', 'cpu'])

shared_diagnostic_spec = executable(
  'dxmt9-shared-diagnostic-spec', 'shared_diagnostic_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_util_dep, dxmt9_perf_cpu_test_dep],
)
test('dxmt9-shared-diagnostic-spec', shared_diagnostic_spec, suite: ['observability', 'cpu'])

detail_rows_spec = executable('dxmt9-detail-rows-spec', 'detail_rows_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: dxmt9_util_dep)
test('dxmt9-detail-rows-spec', detail_rows_spec, suite: ['observability', 'cpu'])

value_batch_spec = executable('dxmt9-value-batch-spec', 'value_batch_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: dxmt9_util_dep)
test('dxmt9-value-batch-spec', value_batch_spec, suite: ['observability', 'cpu'])

tracing_batch_transport_spec = executable('dxmt9-tracing-batch-transport-spec',
  'tracing_batch_transport_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_util_internal_inc],
  dependencies: dependency('threads'))
test('dxmt9-tracing-batch-transport-spec', tracing_batch_transport_spec, suite: ['observability', 'cpu'])

shared_upload_ring_prop_spec = executable(
  'dxmt9-shared-upload-ring-prop-spec',
  'shared_upload_ring_prop_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dependency('threads'), dxmt9_trace_dep, dxmt9_direct_wire_cpu_test_dep],
)
test('dxmt9-shared-upload-ring-prop-spec', shared_upload_ring_prop_spec,
     env: dxmt9_native_test_env,
  suite: ['metal', 'cpu'],)

chunk_pass_dag_prop_spec = executable(
  'dxmt9-chunk-pass-dag-prop-spec',
  'chunk_pass_dag_prop_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc],
  dependencies: [dxmt9_util_dep, dxmt9_direct_wire_cpu_test_dep],
)
test('dxmt9-chunk-pass-dag-prop-spec', chunk_pass_dag_prop_spec,
     env: dxmt9_native_test_env,
  suite: ['metal', 'cpu'],)

shared_command_ring_prop_spec = executable(
  'dxmt9-shared-command-ring-prop-spec',
  'shared_command_ring_prop_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc],
  dependencies: [dependency('threads'), dxmt9_util_dep, dxmt9_trace_dep, dxmt9_direct_wire_cpu_test_dep],
)
test('dxmt9-shared-command-ring-prop-spec', shared_command_ring_prop_spec,
     env: dxmt9_native_test_env,
  suite: ['metal', 'cpu'],)

vs_const_bank_split_prop_spec = executable(
  'dxmt9-vs-const-bank-split-prop-spec',
  'vs_const_bank_split_prop_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
)
test('dxmt9-vs-const-bank-split-prop-spec', vs_const_bank_split_prop_spec,
     env: dxmt9_native_test_env,
  suite: ['shader', 'cpu'],)

surface_upload_ring_prop_spec = executable(
  'dxmt9-surface-upload-ring-prop-spec',
  'surface_upload_ring_prop_spec.cpp',
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc,
    dxmt9_runtime_root_inc,
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep,
                 dependency('threads')],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-surface-upload-ring-prop-spec', surface_upload_ring_prop_spec,
     env: dxmt9_native_test_env,
  suite: ['resources', 'cpu'],)

cross_chunk_render_graph_prop_spec = executable(
  'dxmt9-cross-chunk-render-graph-prop-spec',
  'cross_chunk_render_graph_prop_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc],
  dependencies: [dxmt9_util_dep, dxmt9_direct_wire_cpu_test_dep],
)
test('dxmt9-cross-chunk-render-graph-prop-spec', cross_chunk_render_graph_prop_spec,
     env: dxmt9_native_test_env,
  suite: ['metal', 'cpu'],)

async_pso_prefetch_prop_spec = executable(
  'dxmt9-async-pso-prefetch-prop-spec',
  'async_pso_prefetch_prop_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_util_internal_inc],
  dependencies: dependency('threads'),
)
test('dxmt9-async-pso-prefetch-prop-spec', async_pso_prefetch_prop_spec,
     env: dxmt9_native_test_env,
  suite: ['pipeline', 'cpu'],)

inline_texture_staging_prop_spec = executable(
  'dxmt9-inline-texture-staging-prop-spec',
  'inline_texture_staging_prop_spec.cpp',
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc,
    dxmt9_runtime_root_inc,
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep,
                 dependency('threads')],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-inline-texture-staging-prop-spec', inline_texture_staging_prop_spec,
     env: dxmt9_native_test_env,
  suite: ['resources', 'cpu'],)

present_cb_split_prop_spec = executable(
  'dxmt9-present-cb-split-prop-spec',
  'present_cb_split_prop_spec.cpp',
  dependencies: dependency('threads'),
)
test('dxmt9-present-cb-split-prop-spec', present_cb_split_prop_spec,
     env: dxmt9_native_test_env,
  suite: ['present', 'cpu'],)

lock_free_handle_cache_prop_spec = executable(
  'dxmt9-lock-free-handle-cache-prop-spec',
  'lock_free_handle_cache_prop_spec.cpp',
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc,
    dxmt9_runtime_root_inc,
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep,
                 dependency('threads')],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-lock-free-handle-cache-prop-spec', lock_free_handle_cache_prop_spec,
     env: dxmt9_native_test_env,
  suite: ['metal', 'cpu'],)

wave5_metal_hw_opt_prop_spec = executable(
  'dxmt9-wave5-metal-hw-opt-prop-spec',
  'wave5_metal_hw_opt_prop_spec.mm',
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc,
    dxmt9_runtime_root_inc,
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep,
    dependency('appleframeworks', modules: ['Foundation', 'Metal'])],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-wave5-metal-hw-opt-prop-spec', wave5_metal_hw_opt_prop_spec,
  env: dxmt9_native_test_env_vars + ['MTL_DEBUG_LAYER=1'],
  is_parallel: false, timeout: 60,
  suite: ['metal', 'gpu'],)

wave6_metal4_backend_prop_spec = executable(
  'dxmt9-wave6-metal4-backend-prop-spec',
  'wave6_metal4_backend_prop_spec.mm',
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc,
    dxmt9_runtime_root_inc,
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep,
    dependency('appleframeworks', modules: ['Foundation', 'Metal'])],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-wave6-metal4-backend-prop-spec', wave6_metal4_backend_prop_spec,
  env: dxmt9_native_test_env_vars + ['MTL_DEBUG_LAYER=1'],
  is_parallel: false, timeout: 60,
  suite: ['metal', 'gpu'],)

tbdr_barrier_tracker_prop_spec = executable(
  'dxmt9-tbdr-barrier-tracker-prop-spec',
  'tbdr_barrier_tracker_prop_spec.cpp',
  include_directories: [
    dxmt9_inc,
    dxmt9_runtime_root_inc,
  ],
)
test('dxmt9-tbdr-barrier-tracker-prop-spec', tbdr_barrier_tracker_prop_spec, suite: ['metal', 'cpu'])

zero_copy_uma_ring_prop_spec = executable(
  'dxmt9-zero-copy-uma-ring-prop-spec',
  'zero_copy_uma_ring_prop_spec.mm',
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc,
    dxmt9_runtime_root_inc,
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep,
    dependency('appleframeworks', modules: ['Foundation', 'Metal'])],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-zero-copy-uma-ring-prop-spec', zero_copy_uma_ring_prop_spec,
  env: dxmt9_native_test_env_vars + ['MTL_DEBUG_LAYER=1'],
  is_parallel: false, timeout: 60,
  suite: ['resources', 'gpu'],)

dense_resource_id_spsc_prop_spec = executable(
  'dxmt9-dense-resource-id-spsc-prop-spec',
  'dense_resource_id_spsc_prop_spec.cpp',
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc,
    dxmt9_runtime_root_inc,
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-dense-resource-id-spsc-prop-spec', dense_resource_id_spsc_prop_spec, suite: ['metal', 'cpu'])

tier1234_structural_opt_prop_spec = executable(
  'dxmt9-tier1234-structural-opt-prop-spec',
  'tier1234_structural_opt_prop_spec.mm',
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc,
    dxmt9_runtime_root_inc,
  ],
  dependencies: [
    dxmt9_dep,
    dxmt9_frontend_dep,
    dxmt9_winemetal_dep,
    dependency('appleframeworks', modules: ['Foundation', 'Metal']),
  ],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-tier1234-structural-opt-prop-spec',
     tier1234_structural_opt_prop_spec,
     env: dxmt9_native_test_env_vars + ['MTL_DEBUG_LAYER=1'],
     is_parallel: false,
     timeout: 60,
  suite: ['metal', 'gpu'],)

stage123_deep_opt_prop_spec = executable(
  'dxmt9-stage123-deep-opt-prop-spec',
  'stage123_deep_opt_prop_spec.mm',
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc,
    dxmt9_runtime_root_inc,
  ],
  dependencies: [
    dxmt9_dep,
    dxmt9_frontend_dep,
    dxmt9_winemetal_dep,
    dependency('appleframeworks', modules: ['Foundation', 'Metal']),
  ],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-stage123-deep-opt-prop-spec',
     stage123_deep_opt_prop_spec,
     env: dxmt9_native_test_env_vars + ['MTL_DEBUG_LAYER=1'],
     is_parallel: false,
     timeout: 60,
  suite: ['metal', 'gpu'],)

phase123_fundamental_opt_prop_spec = executable(
  'dxmt9-phase123-fundamental-opt-prop-spec',
  'phase123_fundamental_opt_prop_spec.mm',
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc,
    dxmt9_runtime_root_inc,
  ],
  dependencies: [
    dxmt9_dep,
    dxmt9_frontend_dep,
    dxmt9_winemetal_dep,
    dependency('appleframeworks', modules: ['Foundation', 'Metal']),
  ],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-phase123-fundamental-opt-prop-spec',
     phase123_fundamental_opt_prop_spec,
     env: dxmt9_native_test_env_vars + ['MTL_DEBUG_LAYER=1'],
     is_parallel: false,
     timeout: 60,
  suite: ['metal', 'gpu'],)

stage123_v2_fundamental_opt_prop_spec = executable(
  'dxmt9-stage123-v2-fundamental-opt-prop-spec',
  'stage123_v2_fundamental_opt_prop_spec.mm',
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc,
    dxmt9_runtime_root_inc,
  ],
  dependencies: [
    dxmt9_dep,
    dxmt9_frontend_dep,
    dxmt9_winemetal_dep,
    dependency('appleframeworks', modules: ['Foundation', 'Metal']),
  ],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-stage123-v2-fundamental-opt-prop-spec',
     stage123_v2_fundamental_opt_prop_spec,
     env: dxmt9_native_test_env_vars + ['MTL_DEBUG_LAYER=1'],
     is_parallel: false,
     timeout: 60,
  suite: ['metal', 'gpu'],)

pe_const_cut_and_uma_ring_prop_spec = executable(
  'dxmt9-pe-const-cut-and-uma-ring-prop-spec',
  'pe_const_cut_and_uma_ring_prop_spec.mm',
  objcpp_args: ['-fobjc-arc'],
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc,
    dxmt9_runtime_root_inc,
  ],
  dependencies: [
    dxmt9_dep,
    dxmt9_frontend_dep,
    dxmt9_winemetal_dep,
    dependency('appleframeworks', modules: ['Foundation', 'Metal']),
  ],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-const-cut-and-uma-ring-prop-spec',
     pe_const_cut_and_uma_ring_prop_spec,
     env: dxmt9_native_test_env_vars + ['MTL_DEBUG_LAYER=1'],
     is_parallel: false,
     timeout: 60,
  suite: ['metal', 'gpu'],)

packed_ring_trim_upload_cursor_prop_spec = executable(
  'dxmt9-packed-ring-trim-upload-cursor-prop-spec',
  'packed_ring_trim_upload_cursor_prop_spec.mm',
  objcpp_args: ['-fobjc-arc'],
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc,
    dxmt9_runtime_root_inc,
  ],
  dependencies: [
    dxmt9_dep,
    dxmt9_frontend_dep,
    dxmt9_winemetal_dep,
    dependency('appleframeworks', modules: ['Foundation', 'Metal']),
  ],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-packed-ring-trim-upload-cursor-prop-spec',
     packed_ring_trim_upload_cursor_prop_spec,
     env: dxmt9_native_test_env_vars + ['MTL_DEBUG_LAYER=1'],
     is_parallel: false,
     timeout: 60,
  suite: ['metal', 'gpu'],)
