# Metal 4 backend, DirectWire encoder/DAG, pass lowering, and GPU oracle specs.

direct_wire_metal_oracle_spec = executable(
  'dxmt9-direct-wire-metal-oracle-spec', 'direct_wire_metal_oracle_gpu_spec.mm',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep,
    dependency('appleframeworks', modules: ['Foundation', 'Metal'])],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-direct-wire-metal-oracle-spec', direct_wire_metal_oracle_spec,
  env: dxmt9_native_test_env_vars + ['MTL_DEBUG_LAYER=1'],
  is_parallel: false, timeout: 60,
  suite: ['metal', 'gpu'],)
test('dxmt9-direct-wire-certified-gpu-oracle-spec', direct_wire_metal_oracle_spec,
  env: dxmt9_native_test_env_vars + [
    'MTL_DEBUG_LAYER=1',
    'DXMT9_CERTIFY_TBDR=strict',
    'DXMT9_CERTIFY_TBDR_VALIDATOR=' + join_paths(meson.project_source_root(),
                                                 'formal/lean/.lake/build/bin/dxmt9-tbdr-validator'),
    'DXMT9_CERTIFY_CROSS=strict',
    'DXMT9_CERTIFY_CROSS_VALIDATOR=' + join_paths(meson.project_source_root(),
                                                  'formal/lean/.lake/build/bin/dxmt9-cross-validator'),
  ],
  is_parallel: false, timeout: 180,
  suite: ['verification', 'metal', 'gpu'],)

test('dxmt9-command-stream-metal-oracle-spec', direct_wire_metal_oracle_spec,
  args: ['--command-stream'],
  env: dxmt9_native_test_env_vars + ['MTL_DEBUG_LAYER=1'],
  is_parallel: false, timeout: 60,
  suite: ['metal', 'gpu'])

pass_lowering_differential_oracle_spec = executable(
  'dxmt9-pass-lowering-differential-oracle-spec', 'pass_lowering_differential_oracle_gpu_spec.mm',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep,
    dependency('appleframeworks', modules: ['Foundation', 'Metal'])],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pass-lowering-differential-oracle-spec', pass_lowering_differential_oracle_spec,
  env: dxmt9_native_test_env_vars + ['MTL_DEBUG_LAYER=1'],
  is_parallel: false, timeout: 60,
  suite: ['metal', 'gpu'],)
test('dxmt9-pass-lowering-certified-gpu-oracle-spec', pass_lowering_differential_oracle_spec,
  env: dxmt9_native_test_env_vars + [
    'MTL_DEBUG_LAYER=1',
    'DXMT9_CERTIFY_TBDR=strict',
    'DXMT9_CERTIFY_TBDR_VALIDATOR=' + join_paths(meson.project_source_root(),
                                                 'formal/lean/.lake/build/bin/dxmt9-tbdr-validator'),
    'DXMT9_CERTIFY_CROSS=strict',
    'DXMT9_CERTIFY_CROSS_VALIDATOR=' + join_paths(meson.project_source_root(),
                                                  'formal/lean/.lake/build/bin/dxmt9-cross-validator'),
  ],
  is_parallel: false, timeout: 180,
  suite: ['verification', 'metal', 'gpu'],)

direct_wire_metal_lifecycle_spec = executable(
  'dxmt9-direct-wire-metal-lifecycle-spec', 'direct_wire_metal_lifecycle_gpu_spec.mm',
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

command_stream_prop_spec = executable(
  'dxmt9-command-stream-prop-spec', 'command_stream_prop_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc],
  dependencies: [dxmt9_util_dep, dxmt9_direct_wire_cpu_test_dep],
)
test('dxmt9-command-stream-prop-spec', command_stream_prop_spec, suite: ['metal', 'cpu'])

direct_wire_encode_spec = executable(
  'dxmt9-direct-wire-encode-spec', 'direct_wire_encode_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_d3d9_wire_inc, dxmt9_runtime_root_inc, dxmt9_benchmarks_inc],
  dependencies: [dxmt9_util_dep, dxmt9_direct_wire_cpu_test_dep],
)
test('dxmt9-direct-wire-encode-spec', direct_wire_encode_spec, suite: ['metal', 'cpu'])

direct_wire_queue_spec = executable(
  'dxmt9-direct-wire-queue-spec', 'direct_wire_queue_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dependency('threads'), dxmt9_direct_wire_cpu_test_dep],
)
test('dxmt9-direct-wire-queue-spec', direct_wire_queue_spec, suite: ['metal', 'cpu'])

progress_ledger_spec = executable(
  'dxmt9-progress-ledger-spec', 'progress_ledger_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-progress-ledger-spec', progress_ledger_spec, suite: ['metal', 'cpu'])

ring_concurrency_stress_spec = executable(
  'dxmt9-ring-concurrency-stress-spec', 'ring_concurrency_stress_spec.cpp',
  include_directories: [
    dxmt9_inc,
    dxmt9_runtime_root_inc,
    dxmt9_d3d9_wire_inc,
    dxmt9_util_internal_inc,
  ],
  dependencies: [dependency('threads'), dxmt9_direct_wire_cpu_test_dep],
)
test('dxmt9-ring-concurrency-stress-spec', ring_concurrency_stress_spec, suite: ['metal', 'cpu'])

subsystem_concurrency_stress_spec = executable(
  'dxmt9-subsystem-concurrency-stress-spec', 'subsystem_concurrency_stress_spec.cpp',
  include_directories: [
    dxmt9_inc,
    dxmt9_runtime_root_inc,
    dxmt9_d3d9_root_inc,
  ],
  dependencies: [dependency('threads')],
)
test('dxmt9-subsystem-concurrency-stress-spec', subsystem_concurrency_stress_spec,
     suite: ['metal', 'cpu'])

direct_wire_storage_spec = executable(
  'dxmt9-direct-wire-storage-spec', 'direct_wire_storage_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: dxmt9_direct_wire_cpu_test_dep,
)
test('dxmt9-direct-wire-storage-spec', direct_wire_storage_spec, suite: ['metal', 'cpu'])

uma_flat_overlay_prop_spec = executable(
  'dxmt9-uma-flat-overlay-prop-spec', 'uma_flat_overlay_prop_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_d3d9_wire_inc],
  dependencies: dxmt9_direct_wire_cpu_test_dep,
)
test('dxmt9-uma-flat-overlay-prop-spec', uma_flat_overlay_prop_spec, suite: ['metal', 'cpu'])

direct_pso_memo_prop_spec = executable(
  'dxmt9-direct-pso-memo-prop-spec', 'direct_pso_memo_prop_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_d3d9_wire_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-direct-pso-memo-prop-spec', direct_pso_memo_prop_spec,
     env: dxmt9_native_test_env, suite: ['metal', 'cpu'])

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

query_replay_receipt_spec = executable(
  'dxmt9-query-replay-receipt-spec', 'query_replay_receipt_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
)
test('dxmt9-query-replay-receipt-spec', query_replay_receipt_spec,
     env: dxmt9_native_test_env,
  suite: ['metal', 'cpu'],)

query_end_marker_spec = executable(
  'dxmt9-query-end-marker-spec', 'query_end_marker_spec.cpp',
  include_directories: dxmt9_inc,
)
test('dxmt9-query-end-marker-spec', query_end_marker_spec,
     env: dxmt9_native_test_env,
  suite: ['metal', 'cpu'],)

query_upload_tracker_spec = executable(
  'dxmt9-query-upload-tracker-spec', 'query_upload_tracker_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
)
test('dxmt9-query-upload-tracker-spec', query_upload_tracker_spec,
     env: dxmt9_native_test_env,
  suite: ['metal', 'cpu'],)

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

sampler_implicit_lod_metal_spec = executable(
  'dxmt9-sampler-implicit-lod-metal-spec',
  'sampler_implicit_lod_metal_gpu_spec.mm',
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

render_pass_roundtrip_metal_spec = executable(
  'dxmt9-render-pass-roundtrip-metal-spec',
  'render_pass_roundtrip_metal_gpu_spec.mm',
  dependencies: [dependency('appleframeworks', modules: ['Foundation', 'Metal'])],
  objcpp_args: ['-fobjc-arc'],
)
test('dxmt9-render-pass-roundtrip-metal-spec',
     render_pass_roundtrip_metal_spec,
     env: ['MTL_DEBUG_LAYER=1'],
     is_parallel: false,
     timeout: 60,
  suite: ['metal', 'gpu'],)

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

semantics_metal_gpu_oracle_spec = executable(
  'dxmt9-semantics-metal-gpu-oracle-spec',
  'semantics_metal_oracle_gpu_spec.mm',
  objcpp_args: ['-fobjc-arc'],
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep,
    dependency('appleframeworks', modules: ['Foundation', 'IOSurface', 'Metal'])],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-semantics-metal-gpu-oracle-spec', semantics_metal_gpu_oracle_spec,
     env: dxmt9_native_test_env_vars + ['MTL_DEBUG_LAYER=1'],
     is_parallel: false, timeout: 60,
     suite: ['verification', 'metal', 'gpu'],)

cross_chunk_render_graph_prop_spec = executable(
  'dxmt9-cross-chunk-render-graph-prop-spec',
  'cross_chunk_render_graph_prop_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc],
  dependencies: [dxmt9_util_dep, dxmt9_direct_wire_cpu_test_dep],
)
test('dxmt9-cross-chunk-render-graph-prop-spec', cross_chunk_render_graph_prop_spec,
     env: dxmt9_native_test_env,
  suite: ['metal', 'cpu'],)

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
  'wave5_metal_hw_opt_prop_gpu_spec.mm',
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
  'wave6_metal4_backend_prop_gpu_spec.mm',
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
  'tier1234_structural_opt_prop_gpu_spec.mm',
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
  'stage123_deep_opt_prop_gpu_spec.mm',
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
  'phase123_fundamental_opt_prop_gpu_spec.mm',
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
  'stage123_v2_fundamental_opt_prop_gpu_spec.mm',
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
  'pe_const_cut_and_uma_ring_prop_gpu_spec.mm',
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
  'packed_ring_trim_upload_cursor_prop_gpu_spec.mm',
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

bump_ring_policy_prop_spec = executable(
  'dxmt9-bump-ring-policy-prop-spec',
  'bump_ring_policy_prop_spec.cpp',
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc,
    dxmt9_runtime_root_inc,
  ],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-bump-ring-policy-prop-spec', bump_ring_policy_prop_spec, suite: ['metal', 'cpu'])

tbdr_pass_scheduler_prop_spec = executable(
  'dxmt9-tbdr-pass-scheduler-prop-spec',
  'tbdr_pass_scheduler_prop_spec.cpp',
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_wire_inc,
    dxmt9_runtime_root_inc,
    dxmt9_benchmarks_inc,
  ],
  dependencies: [dxmt9_util_dep, dxmt9_direct_wire_cpu_test_dep],
)
test('dxmt9-tbdr-pass-scheduler-prop-spec', tbdr_pass_scheduler_prop_spec,
     suite: ['metal', 'cpu'])
