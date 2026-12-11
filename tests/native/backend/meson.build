direct_wire_metal_oracle_spec = executable(
  'dxmt9-direct-wire-metal-oracle-spec', 'direct_wire_metal_oracle_spec.mm',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep,
    dependency('appleframeworks', modules: ['Foundation', 'Metal'])],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-direct-wire-metal-oracle-spec', direct_wire_metal_oracle_spec,
  env: dxmt9_native_test_env_vars + ['MTL_DEBUG_LAYER=1'],
  is_parallel: false, timeout: 60)

test('dxmt9-direct-wire-metal-oracle-argbuf-spec', direct_wire_metal_oracle_spec,
  env: dxmt9_native_test_env_vars + [
    'MTL_DEBUG_LAYER=1',
    'DXMT9_DIRECT_ARGBUF=1',
    'DXMT9_ARGBUF_RESOURCE_ARRAY=1',
  ],
  is_parallel: false, timeout: 60)

direct_wire_metal_lifecycle_spec = executable(
  'dxmt9-direct-wire-metal-lifecycle-spec', 'direct_wire_metal_lifecycle_spec.mm',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_winemetal_dep,
    dependency('appleframeworks', modules: ['Foundation', 'Metal'])],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-direct-wire-metal-lifecycle-spec', direct_wire_metal_lifecycle_spec,
  env: dxmt9_native_test_env_vars + ['MTL_DEBUG_LAYER=1'],
  is_parallel: false, timeout: 30)

direct_wire_encode_spec = executable(
  'dxmt9-direct-wire-encode-spec', 'direct_wire_encode_spec.cpp',
  '../../../src/dxmt9/dxmt9_direct_metal_encoder_core.cpp',
  '../../../src/dxmt9/dxmt9_direct_encode_state.cpp',
  '../../../src/dxmt9/dxmt9_direct_wire_storage.cpp',
  include_directories: dxmt9_inc,
  dependencies: dxmt9_util_dep,
)
test('dxmt9-direct-wire-encode-spec', direct_wire_encode_spec)

direct_wire_queue_spec = executable(
  'dxmt9-direct-wire-queue-spec', 'direct_wire_queue_spec.cpp',
  '../../../src/dxmt9/dxmt9_direct_encode_queue.cpp',
  '../../../src/dxmt9/dxmt9_direct_wire_storage.cpp',
  include_directories: dxmt9_inc,
  dependencies: dependency('threads'),
)
test('dxmt9-direct-wire-queue-spec', direct_wire_queue_spec)

direct_wire_storage_spec = executable(
  'dxmt9-direct-wire-storage-spec', 'direct_wire_storage_spec.cpp',
  '../../../src/dxmt9/dxmt9_direct_wire_storage.cpp',
  include_directories: dxmt9_inc,
)
test('dxmt9-direct-wire-storage-spec', direct_wire_storage_spec)

direct_wire_state_spec = executable(
  'dxmt9-direct-wire-state-spec', 'direct_wire_state_spec.cpp',
  '../../../src/dxmt9/dxmt9_direct_encode_state.cpp',
  include_directories: dxmt9_inc,
)
test('dxmt9-direct-wire-state-spec', direct_wire_state_spec)

direct_wire_predicates_spec = executable(
  'dxmt9-direct-wire-predicates-spec', 'direct_wire_predicates_spec.cpp',
  include_directories: dxmt9_inc,
)
test('dxmt9-direct-wire-predicates-spec', direct_wire_predicates_spec)

query_covered_pending_spec = executable(
  'dxmt9-query-covered-pending-spec', 'query_covered_pending_spec.cpp',
  include_directories: dxmt9_inc,
)
test('dxmt9-query-covered-pending-spec', query_covered_pending_spec,
     env: dxmt9_native_test_env)
test('dxmt9-query-covered-pending-sync-disabled-spec', query_covered_pending_spec,
     args: ['--expect-disabled'], env: dxmt9_native_test_env_vars + [
       'DXMT9_QUERY_COVERED_PENDING=1', 'DXMT9_ASYNC_QUERY_FENCES=0'])

query_backend_observer_spec = executable(
  'dxmt9-query-backend-observer-spec', 'query_backend_observer_spec.cpp',
  include_directories: dxmt9_inc, dependencies: [dxmt9_util_dep, dxmt9_trace_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-query-backend-observer-spec', query_backend_observer_spec,
     env: dxmt9_native_test_env)

query_receipt_observer_spec = executable(
  'dxmt9-query-receipt-observer-spec', 'query_receipt_observer_spec.cpp',
  include_directories: dxmt9_inc, dependencies: [dxmt9_util_dep, dxmt9_trace_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-query-receipt-observer-spec', query_receipt_observer_spec,
     env: dxmt9_native_test_env)

query_replay_receipt_spec = executable(
  'dxmt9-query-replay-receipt-spec', 'query_replay_receipt_spec.cpp',
  include_directories: dxmt9_inc,
)
test('dxmt9-query-replay-receipt-spec', query_replay_receipt_spec,
     env: dxmt9_native_test_env)

query_replay_drain_observer_spec = executable(
  'dxmt9-query-replay-drain-observer-spec', 'query_replay_drain_observer_spec.cpp',
  include_directories: dxmt9_inc, dependencies: dxmt9_util_dep,
)
test('dxmt9-query-replay-drain-observer-spec', query_replay_drain_observer_spec,
     env: dxmt9_native_test_env)

query_bridge_poll_observer_spec = executable(
  'dxmt9-query-bridge-poll-observer-spec', 'query_bridge_poll_observer_spec.cpp',
  include_directories: dxmt9_inc, dependencies: dxmt9_util_dep,
)
test('dxmt9-query-bridge-poll-observer-spec', query_bridge_poll_observer_spec,
     env: dxmt9_native_test_env)

query_timeline_observer_spec = executable(
  'dxmt9-query-timeline-observer-spec', 'query_timeline_observer_spec.cpp',
  include_directories: dxmt9_inc, dependencies: dxmt9_util_dep,
)
test('dxmt9-query-timeline-observer-spec', query_timeline_observer_spec,
     env: dxmt9_native_test_env)

query_end_marker_spec = executable(
  'dxmt9-query-end-marker-spec', 'query_end_marker_spec.cpp',
  include_directories: dxmt9_inc,
)
test('dxmt9-query-end-marker-spec', query_end_marker_spec,
     env: dxmt9_native_test_env)

query_upload_tracker_spec = executable(
  'dxmt9-query-upload-tracker-spec', 'query_upload_tracker_spec.cpp',
  include_directories: dxmt9_inc,
)
test('dxmt9-query-upload-tracker-spec', query_upload_tracker_spec,
     env: dxmt9_native_test_env)

metal_shader_compile_profile_spec = executable(
  'dxmt9-metal-shader-compile-profile-spec',
  'metal_shader_compile_profile_spec.mm',
  objcpp_args: ['-fobjc-arc'],
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_winemetal_dep,
    dependency('appleframeworks', modules: ['Foundation', 'Metal'])],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-metal-shader-compile-profile-spec', metal_shader_compile_profile_spec,
  env: dxmt9_native_test_env_vars + ['MTL_DEBUG_LAYER=1', 'MTL_SHADER_VALIDATION=1'],
  is_parallel: false,
  timeout: 30)

partial_clear_spec = executable(
  'dxmt9-partial-clear-spec',
  ['partial_clear_spec.cpp', 'partial_clear_metal_helper.mm'],
  objcpp_args: ['-fobjc-arc'],
  include_directories: dxmt9_inc,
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
     timeout: 30)

ffp_key_determinism_spec = executable(
  'dxmt9-ffp-key-determinism-spec',
  'ffp_key_determinism_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-ffp-key-determinism-spec', ffp_key_determinism_spec,
     env: dxmt9_native_test_env)

ffp_triadic_msl_spec = executable(
  'dxmt9-ffp-triadic-msl-spec',
  'ffp_triadic_msl_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-ffp-triadic-msl-spec', ffp_triadic_msl_spec,
     env: dxmt9_native_test_env)

present_acquire_policy_spec = executable(
  'dxmt9-present-acquire-policy-spec',
  'present_acquire_policy_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-present-acquire-policy-spec', present_acquire_policy_spec,
     env: dxmt9_native_test_env)

drawable_token_spec = executable(
  'dxmt9-drawable-token-spec',
  'drawable_token_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-drawable-token-spec', drawable_token_spec,
     env: dxmt9_native_test_env)

present_boundary_policy_spec = executable(
  'dxmt9-present-boundary-policy-spec',
  'present_boundary_policy_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-present-boundary-policy-spec', present_boundary_policy_spec,
     env: dxmt9_native_test_env)

present_disable_vsync_spec = executable(
  'dxmt9-present-disable-vsync-spec',
  'present_disable_vsync_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-present-disable-vsync-spec', present_disable_vsync_spec,
     env: dxmt9_native_test_env)

archive_prewarm_spec = executable(
  'dxmt9-archive-prewarm-spec',
  'archive_prewarm_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-archive-prewarm-spec', archive_prewarm_spec,
     env: dxmt9_native_test_env)

pso_cache_diagnostics_spec = executable(
  'dxmt9-pso-cache-diagnostics-spec',
  'pso_cache_diagnostics_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pso-cache-diagnostics-spec', pso_cache_diagnostics_spec,
     env: dxmt9_native_test_env)

blend_op_family_spec = executable(
  'dxmt9-blend-op-family-spec',
  'blend_op_family_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-blend-op-family-spec', blend_op_family_spec)

resource_mark_snapshot_observer_spec = executable(
  'dxmt9-resource-mark-snapshot-observer-spec',
  'resource_mark_snapshot_observer_spec.cpp',
  include_directories: dxmt9_inc,
)
test('dxmt9-resource-mark-snapshot-observer-spec',
     resource_mark_snapshot_observer_spec)

stateblock_snapshot_effect_observer_spec = executable(
  'dxmt9-stateblock-snapshot-effect-observer-spec',
  'stateblock_snapshot_effect_observer_spec.cpp',
  include_directories: dxmt9_inc,
)
test('dxmt9-stateblock-snapshot-effect-observer-spec',
     stateblock_snapshot_effect_observer_spec)

resource_lifetime_spec = executable(
  'dxmt9-resource-lifetime-spec',
  'resource_lifetime_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-resource-lifetime-spec', resource_lifetime_spec,
     env: dxmt9_native_test_env)

compat_draw_batch_spec = executable(
  'dxmt9-compat-draw-batch-spec',
  'compat_draw_batch_spec.cpp',
  include_directories: dxmt9_inc,
)
test('dxmt9-compat-draw-batch-spec',
     compat_draw_batch_spec,
     env: dxmt9_native_test_env)

compat_draw_batch_failure_spec = executable(
  'dxmt9-compat-draw-batch-failure-spec',
  'compat_draw_batch_failure_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-compat-draw-batch-failure-spec',
     compat_draw_batch_failure_spec,
     env: dxmt9_native_test_env)

process_memory_observer_spec = executable(
  'dxmt9-process-memory-observer-spec',
  'process_memory_observer_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-process-memory-observer-spec',
     process_memory_observer_spec,
     env: dxmt9_native_test_env)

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
     timeout: 30)

wmt_generate_mipmaps_metal_spec = executable(
  'dxmt9-wmt-generate-mipmaps-metal-spec',
  'wmt_generate_mipmaps_metal_spec.mm',
  include_directories: dxmt9_inc,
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
     timeout: 30)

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
     timeout: 60)

draw_seq_filter_spec = executable(
  'dxmt9-draw-seq-filter-spec',
  [
    'draw_seq_filter_spec.cpp',
    '../../../src/dxmt9/dxmt9_debug_trace.cpp',
  ],
  include_directories: dxmt9_inc,
  dependencies: dxmt9_util_dep,
  link_args: dxmt9_test_link_args,
)
test('dxmt9-draw-seq-filter-spec', draw_seq_filter_spec)

upload_arena_lock_diag_spec = executable(
  'dxmt9-upload-arena-lock-diag-spec',
  ['upload_arena_lock_diag_spec.cpp',
   '../../../src/dxmt9/dxmt9_upload_arena_lock_diag.cpp'],
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_util_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
  cpp_args: ['-UNDEBUG'],
)
test('dxmt9-upload-arena-lock-diag-spec', upload_arena_lock_diag_spec,
     env: ['DXMT9_PERF_UPLOAD_ARENA_LOCK_SPLIT=1'])
test('dxmt9-upload-arena-lock-diag-off-spec', upload_arena_lock_diag_spec,
     env: ['DXMT9_PERF_UPLOAD_ARENA_LOCK_SPLIT=0'])

resource_hazard_spec = executable(
  'dxmt9-resource-hazard-spec',
  'resource_hazard_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-resource-hazard-spec', resource_hazard_spec)

buffer_use_batch_spec = executable(
  'dxmt9-buffer-use-batch-spec',
  'buffer_use_batch_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-buffer-use-batch-spec', buffer_use_batch_spec,
     env: dxmt9_native_test_env_vars + ['DXMT9_PERF_UPLOAD_ARENA_LOCK_SPLIT=1'])

range_upload_lock_scope_spec = executable(
  'dxmt9-range-upload-lock-scope-spec',
  'range_upload_lock_scope_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-range-upload-lock-scope-spec', range_upload_lock_scope_spec,
     env: dxmt9_native_test_env, timeout: 30)
test('dxmt9-range-upload-retired-selector-spec', range_upload_lock_scope_spec,
     env: dxmt9_native_test_env_vars + ['DXMT9_LOCK_SCOPE_REFINEMENT=0'],
     timeout: 30)

resz_depth_resolve_spec = executable(
  'dxmt9-resz-depth-resolve-spec',
  'resz_depth_resolve_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-resz-depth-resolve-spec', resz_depth_resolve_spec)

metalcapture_spec = executable(
  'dxmt9-metalcapture-spec',
  'metalcapture_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-metalcapture-spec', metalcapture_spec)

heap_pooling_spec = executable(
  'dxmt9-heap-pooling-spec',
  'heap_pooling_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-heap-pooling-spec', heap_pooling_spec)

tile_ffp_selector_spec = executable(
  'dxmt9-tile-ffp-selector-spec',
  'tile_ffp_selector_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-tile-ffp-selector-spec', tile_ffp_selector_spec)
test('dxmt9-tile-ffp-auto-fallback-spec', tile_ffp_selector_spec,
     args: ['auto-fallback'])

tile_ffp_msl_spec = executable(
  'dxmt9-tile-ffp-msl-spec',
  'tile_ffp_msl_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-tile-ffp-msl-spec', tile_ffp_msl_spec)

presence_table_spec = executable(
  'dxmt9-presence-table-spec',
  'presence_table_spec.cpp',
  include_directories: include_directories('../../../src/d3d9'),
  dependencies: [dxmt9_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-presence-table-spec', presence_table_spec,
     env: dxmt9_native_test_env)

present_ordinal_boundary_spec = executable(
  'dxmt9-present-ordinal-boundary-spec',
  'present_ordinal_boundary_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-present-ordinal-boundary-spec', present_ordinal_boundary_spec,
     env: dxmt9_native_test_env)

producer_mark_reclaim_spec = executable(
  'dxmt9-producer-mark-reclaim-spec',
  'producer_mark_reclaim_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-producer-mark-reclaim-spec', producer_mark_reclaim_spec,
     env: dxmt9_native_test_env)

buffer_mutation_offload_spec = executable(
  'dxmt9-buffer-mutation-offload-spec',
  'buffer_mutation_offload_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-buffer-mutation-offload-spec', buffer_mutation_offload_spec,
     env: dxmt9_native_test_env)

texture_upload_outcome_spec = executable(
  'dxmt9-texture-upload-outcome-spec',
  'texture_upload_outcome_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-texture-upload-outcome-spec', texture_upload_outcome_spec,
     env: dxmt9_native_test_env)

tracing_lifecycle_spec = executable(
  'dxmt9-tracing-lifecycle-spec', 'tracing_lifecycle_spec.cpp',
  include_directories: [dxmt9_inc, include_directories('../../../src')],
)
test('dxmt9-tracing-lifecycle-spec', tracing_lifecycle_spec)

tracing_gpu_spec = executable(
  'dxmt9-tracing-gpu-spec', 'tracing_gpu_spec.cpp',
  include_directories: [dxmt9_inc, include_directories('../../../src')],
  dependencies: [dxmt9_dep, dxmt9_trace_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-tracing-gpu-spec', tracing_gpu_spec, env: dxmt9_native_test_env)

tracing_config_spec = executable(
  'dxmt9-tracing-config-spec', 'tracing_config_spec.cpp',
  include_directories: [dxmt9_inc, include_directories('../../../src')],
  dependencies: [dxmt9_trace_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-tracing-config-spec', tracing_config_spec)

tracing_runtime_spec = executable(
  'dxmt9-tracing-runtime-spec', 'tracing_runtime_spec.cpp',
  '../../../src/dxmt9/dxmt9_cpu_supply_trace.cpp',
  '../../../src/dxmt9/dxmt9_wait_trace.cpp',
  '../../../src/dxmt9/dxmt9_perf_counters.cpp',
  '../../../src/dxmt9/dxmt9_perf_counters_report.cpp',
  '../../../src/d3d9/device_c_trace.cpp',
  '../../../src/dxmt9/dxmt9_queue_trace.cpp',
  '../../../src/dxmt9/dxmt9_signposts.cpp',
  include_directories: [dxmt9_inc, include_directories('../../../src')],
  cpp_args: ['-DDXMT9_TEST_PERFETTO=' + (get_option('dxmt9_perfetto') ? '1' : '0')],
  dependencies: [dxmt9_trace_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-tracing-runtime-spec', tracing_runtime_spec, env: dxmt9_native_test_env)

tracing_artifact_spec = executable(
  'dxmt9-tracing-artifact-spec', 'tracing_artifact_spec.cpp',
  include_directories: [dxmt9_inc, include_directories('../../../src')],
  dependencies: [dxmt9_trace_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-tracing-artifact-spec', tracing_artifact_spec)

tracing_session_spec = executable(
  'dxmt9-tracing-session-spec', 'tracing_session_spec.cpp',
  include_directories: [dxmt9_inc, include_directories('../../../src')],
  cpp_args: ['-DDXMT9_TEST_PERFETTO=' + (get_option('dxmt9_perfetto') ? '1' : '0')],
  dependencies: [dxmt9_trace_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-tracing-session-spec', tracing_session_spec, env: dxmt9_native_test_env, timeout: 30)

tracing_relations_spec = executable(
  'dxmt9-tracing-relations-spec', 'tracing_relations_spec.cpp',
  include_directories: [dxmt9_inc, include_directories('../../../src')],
  dependencies: [dxmt9_trace_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-tracing-relations-spec', tracing_relations_spec)

shared_observation_spec = executable(
  'dxmt9-shared-observation-spec', 'shared_observation_spec.mm',
  include_directories: [dxmt9_inc, include_directories('../../../src')],
  dependencies: [dxmt9_trace_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-shared-observation-spec', shared_observation_spec, env: dxmt9_native_test_env)

shared_snapshot_spec = executable(
  'dxmt9-shared-snapshot-spec', 'shared_snapshot_spec.cpp',
  include_directories: dxmt9_inc, dependencies: dxmt9_util_dep,
)
test('dxmt9-shared-snapshot-spec', shared_snapshot_spec, env: dxmt9_native_test_env)

shared_diagnostic_spec = executable(
  'dxmt9-shared-diagnostic-spec', 'shared_diagnostic_spec.cpp',
  '../../../src/dxmt9/dxmt9_perf_counters_report.cpp',
  include_directories: [dxmt9_inc, include_directories('../../../src')],
)
test('dxmt9-shared-diagnostic-spec', shared_diagnostic_spec)

detail_rows_spec = executable('dxmt9-detail-rows-spec', 'detail_rows_spec.cpp',
  include_directories: [dxmt9_inc, include_directories('../../../src')])
test('dxmt9-detail-rows-spec', detail_rows_spec)

value_batch_spec = executable('dxmt9-value-batch-spec', 'value_batch_spec.cpp',
  include_directories: [dxmt9_inc, include_directories('../../../src')])
test('dxmt9-value-batch-spec', value_batch_spec)

tracing_batch_transport_spec = executable('dxmt9-tracing-batch-transport-spec',
  'tracing_batch_transport_spec.cpp', include_directories: [dxmt9_inc, include_directories('../../../src')],
  dependencies: dependency('threads'))
test('dxmt9-tracing-batch-transport-spec', tracing_batch_transport_spec)

shared_upload_ring_prop_spec = executable(
  'dxmt9-shared-upload-ring-prop-spec',
  'shared_upload_ring_prop_spec.cpp',
  '../../../src/dxmt9/dxmt9_direct_encode_queue.cpp',
  '../../../src/dxmt9/dxmt9_direct_wire_storage.cpp',
  include_directories: [dxmt9_inc, include_directories('../../../src/dxmt9')],
  dependencies: dependency('threads'),
)
test('dxmt9-shared-upload-ring-prop-spec', shared_upload_ring_prop_spec,
     env: dxmt9_native_test_env)

direct_argbuf_cache_prop_spec = executable(
  'dxmt9-direct-argbuf-cache-prop-spec',
  'direct_argbuf_cache_prop_spec.cpp',
  include_directories: [dxmt9_inc, include_directories('../../../src/dxmt9')],
)
test('dxmt9-direct-argbuf-cache-prop-spec', direct_argbuf_cache_prop_spec,
     env: dxmt9_native_test_env)

chunk_pass_dag_prop_spec = executable(
  'dxmt9-chunk-pass-dag-prop-spec',
  'chunk_pass_dag_prop_spec.cpp',
  '../../../src/dxmt9/dxmt9_direct_metal_encoder_core.cpp',
  '../../../src/dxmt9/dxmt9_direct_encode_state.cpp',
  '../../../src/dxmt9/dxmt9_direct_wire_storage.cpp',
  include_directories: [dxmt9_inc, include_directories('../../../src/dxmt9')],
  dependencies: dxmt9_util_dep,
)
test('dxmt9-chunk-pass-dag-prop-spec', chunk_pass_dag_prop_spec,
     env: dxmt9_native_test_env)

shared_command_ring_prop_spec = executable(
  'dxmt9-shared-command-ring-prop-spec',
  'shared_command_ring_prop_spec.cpp',
  '../../../src/dxmt9/dxmt9_direct_encode_queue.cpp',
  '../../../src/dxmt9/dxmt9_direct_encode_state.cpp',
  '../../../src/dxmt9/dxmt9_direct_wire_storage.cpp',
  include_directories: [dxmt9_inc, include_directories('../../../src/dxmt9')],
  dependencies: [dependency('threads'), dxmt9_util_dep],
)
test('dxmt9-shared-command-ring-prop-spec', shared_command_ring_prop_spec,
     env: dxmt9_native_test_env)

vs_const_bank_split_prop_spec = executable(
  'dxmt9-vs-const-bank-split-prop-spec',
  'vs_const_bank_split_prop_spec.cpp',
  include_directories: [dxmt9_inc, include_directories('../../../src/dxmt9')],
)
test('dxmt9-vs-const-bank-split-prop-spec', vs_const_bank_split_prop_spec,
     env: dxmt9_native_test_env)

surface_upload_ring_prop_spec = executable(
  'dxmt9-surface-upload-ring-prop-spec',
  'surface_upload_ring_prop_spec.cpp',
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/d3d9'),
    include_directories('../../../src/dxmt9'),
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep,
                 dependency('threads')],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-surface-upload-ring-prop-spec', surface_upload_ring_prop_spec,
     env: dxmt9_native_test_env)

cross_chunk_render_graph_prop_spec = executable(
  'dxmt9-cross-chunk-render-graph-prop-spec',
  'cross_chunk_render_graph_prop_spec.cpp',
  '../../../src/dxmt9/dxmt9_direct_metal_encoder_core.cpp',
  '../../../src/dxmt9/dxmt9_direct_encode_state.cpp',
  '../../../src/dxmt9/dxmt9_direct_wire_storage.cpp',
  include_directories: [dxmt9_inc, include_directories('../../../src/dxmt9')],
  dependencies: dxmt9_util_dep,
)
test('dxmt9-cross-chunk-render-graph-prop-spec', cross_chunk_render_graph_prop_spec,
     env: dxmt9_native_test_env)

async_pso_prefetch_prop_spec = executable(
  'dxmt9-async-pso-prefetch-prop-spec',
  'async_pso_prefetch_prop_spec.cpp',
  include_directories: [dxmt9_inc, include_directories('../../../src/dxmt9')],
  dependencies: dependency('threads'),
)
test('dxmt9-async-pso-prefetch-prop-spec', async_pso_prefetch_prop_spec,
     env: dxmt9_native_test_env)

inline_texture_staging_prop_spec = executable(
  'dxmt9-inline-texture-staging-prop-spec',
  'inline_texture_staging_prop_spec.cpp',
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/d3d9'),
    include_directories('../../../src/dxmt9'),
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep,
                 dependency('threads')],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-inline-texture-staging-prop-spec', inline_texture_staging_prop_spec,
     env: dxmt9_native_test_env)

present_cb_split_prop_spec = executable(
  'dxmt9-present-cb-split-prop-spec',
  'present_cb_split_prop_spec.cpp',
  dependencies: dependency('threads'),
)
test('dxmt9-present-cb-split-prop-spec', present_cb_split_prop_spec,
     env: dxmt9_native_test_env)

lock_free_handle_cache_prop_spec = executable(
  'dxmt9-lock-free-handle-cache-prop-spec',
  'lock_free_handle_cache_prop_spec.cpp',
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/d3d9'),
    include_directories('../../../src/dxmt9'),
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep,
                 dependency('threads')],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-lock-free-handle-cache-prop-spec', lock_free_handle_cache_prop_spec,
     env: dxmt9_native_test_env)

wave5_metal_hw_opt_prop_spec = executable(
  'dxmt9-wave5-metal-hw-opt-prop-spec',
  'wave5_metal_hw_opt_prop_spec.mm',
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/d3d9'),
    include_directories('../../../src/dxmt9'),
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep,
    dependency('appleframeworks', modules: ['Foundation', 'Metal'])],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-wave5-metal-hw-opt-prop-spec', wave5_metal_hw_opt_prop_spec,
  env: dxmt9_native_test_env_vars + ['MTL_DEBUG_LAYER=1'],
  is_parallel: false, timeout: 60)

wave6_metal4_backend_prop_spec = executable(
  'dxmt9-wave6-metal4-backend-prop-spec',
  'wave6_metal4_backend_prop_spec.mm',
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/d3d9'),
    include_directories('../../../src/dxmt9'),
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep,
    dependency('appleframeworks', modules: ['Foundation', 'Metal'])],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-wave6-metal4-backend-prop-spec', wave6_metal4_backend_prop_spec,
  env: dxmt9_native_test_env_vars + ['MTL_DEBUG_LAYER=1'],
  is_parallel: false, timeout: 60)

tbdr_barrier_tracker_prop_spec = executable(
  'dxmt9-tbdr-barrier-tracker-prop-spec',
  'tbdr_barrier_tracker_prop_spec.cpp',
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/dxmt9'),
  ],
)
test('dxmt9-tbdr-barrier-tracker-prop-spec', tbdr_barrier_tracker_prop_spec)

zero_copy_uma_ring_prop_spec = executable(
  'dxmt9-zero-copy-uma-ring-prop-spec',
  'zero_copy_uma_ring_prop_spec.mm',
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/d3d9'),
    include_directories('../../../src/dxmt9'),
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep,
    dependency('appleframeworks', modules: ['Foundation', 'Metal'])],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-zero-copy-uma-ring-prop-spec', zero_copy_uma_ring_prop_spec,
  env: dxmt9_native_test_env_vars + ['MTL_DEBUG_LAYER=1'],
  is_parallel: false, timeout: 60)

dense_resource_id_spsc_prop_spec = executable(
  'dxmt9-dense-resource-id-spsc-prop-spec',
  'dense_resource_id_spsc_prop_spec.cpp',
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/d3d9'),
    include_directories('../../../src/dxmt9'),
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-dense-resource-id-spsc-prop-spec', dense_resource_id_spsc_prop_spec)

tier1234_structural_opt_prop_spec = executable(
  'dxmt9-tier1234-structural-opt-prop-spec',
  'tier1234_structural_opt_prop_spec.mm',
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/d3d9'),
    include_directories('../../../src/dxmt9'),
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
     timeout: 60)

stage123_deep_opt_prop_spec = executable(
  'dxmt9-stage123-deep-opt-prop-spec',
  'stage123_deep_opt_prop_spec.mm',
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/d3d9'),
    include_directories('../../../src/dxmt9'),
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
     timeout: 60)

phase123_fundamental_opt_prop_spec = executable(
  'dxmt9-phase123-fundamental-opt-prop-spec',
  'phase123_fundamental_opt_prop_spec.mm',
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/d3d9'),
    include_directories('../../../src/dxmt9'),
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
     timeout: 60)

stage123_v2_fundamental_opt_prop_spec = executable(
  'dxmt9-stage123-v2-fundamental-opt-prop-spec',
  'stage123_v2_fundamental_opt_prop_spec.mm',
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/d3d9'),
    include_directories('../../../src/dxmt9'),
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
     timeout: 60)
