# Perfetto tracing, observation sinks, query observers, and perf counter specs.

query_receipt_observer_spec = executable(
  'dxmt9-query-receipt-observer-spec', 'query_receipt_observer_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc], dependencies: [dxmt9_util_dep, dxmt9_trace_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-query-receipt-observer-spec', query_receipt_observer_spec,
     env: dxmt9_native_test_env,
  suite: ['observability', 'cpu'],)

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

tracing_concurrency_spec = executable(
  'dxmt9-tracing-concurrency-spec', 'tracing_concurrency_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: dependency('threads'),
)
test('dxmt9-tracing-concurrency-spec', tracing_concurrency_spec, suite: ['observability', 'cpu'])

tracing_gpu_retirement_spec = executable(
  'dxmt9-tracing-gpu-retirement-spec', 'tracing_gpu_retirement_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
)
test('dxmt9-tracing-gpu-retirement-spec', tracing_gpu_retirement_spec, suite: ['observability', 'cpu'])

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
test('dxmt9-shared-diagnostic-capture', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_shared_diagnostic_capture.py'),
            tracing_runtime_spec.full_path()],
     env: dxmt9_native_test_env, timeout: 60, suite: ['observability', 'scripts'])
tracing_production_capture_spec = executable(
  'dxmt9-tracing-production-capture-spec', 'tracing_production_capture_gpu_spec.mm',
  include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc, dxmt9_runtime_root_inc],
  objcpp_args: ['-DDXMT9_TEST_PERFETTO=' + (get_option('dxmt9_perfetto') ? '1' : '0')],
  dependencies: [dxmt9_winemetal_dep, dxmt9_dep, dxmt9_frontend_dep,
    dependency('appleframeworks', modules: ['Foundation', 'Metal'])],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-tracing-production-capture', python3,
     args: [join_paths(meson.project_source_root(),
            'tests/scripts/test_tracing_production_capture.py'),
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

tracing_trigger_spec = executable(
  'dxmt9-tracing-trigger-spec', 'tracing_trigger_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  cpp_args: ['-DDXMT9_TEST_PERFETTO=' + (get_option('dxmt9_perfetto') ? '1' : '0')],
  dependencies: [dxmt9_trace_dep, dxmt9_perf_cpu_test_dep, dxmt9_util_dep, dependency('threads')],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-tracing-trigger-spec', tracing_trigger_spec, env: dxmt9_native_test_env, timeout: 30, suite: ['observability', 'cpu'])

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

flight_recorder_spec = executable(
  'dxmt9-flight-recorder-spec',
  'flight_recorder_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_perf_cpu_test_dep, dxmt9_util_dep, dependency('threads')],
)
test('dxmt9-flight-recorder-spec', flight_recorder_spec, suite: ['observability', 'cpu'])
