# Wine PE/unix wire chunk, provider/pool, and ingress boundary specs.

# Wine/PE bridge chunk-record, ops-dispatch, and setBytes wiring specs.

direct_wire_routing_spec = executable(
  'dxmt9-direct-wire-routing-spec',
  'direct_wire_routing_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-direct-wire-routing-spec', direct_wire_routing_spec,
     env: dxmt9_native_test_env, is_parallel: false,
  suite: ['bridge', 'gpu'],)

shader_bytecode_word_count_spec = executable(
  'dxmt9-shader-bytecode-word-count-spec',
  'shader_bytecode_word_count_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-shader-bytecode-word-count-spec', shader_bytecode_word_count_spec,
     env: dxmt9_native_test_env,
  suite: ['bridge', 'cpu'],)

# P1 host-only semantic owner coverage. Admission copies typed fixed values,
# constants/UP bytes, rectangles, and sparse rows while typed physical pins
# stay owned until reset/settlement. The real sparse producer is wired here for
# the compact max-family differential; the generic builder remains its oracle.
pe_semantic_owner_spec = executable(
  'dxmt9-pe-semantic-owner-spec',
  'pe_semantic_owner_spec.cpp',
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc,
  ],
  link_with: dxmt9_pe_producer_seam_test_lib,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  cpp_args: ['-DDXMT9_PE_SHADOW_TEST_SEAM=1'],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-pe-semantic-owner-spec', pe_semantic_owner_spec, suite: ['bridge', 'cpu'])
foreach ledger_gate : ['0', '1']
  test('dxmt9-pe-semantic-owner-ledger-' + ledger_gate + '-spec',
       pe_semantic_owner_spec,
       env: ['DXMT9_PERF_COPY_MATERIALIZATION_LEDGER=' + ledger_gate],
    suite: ['bridge', 'cpu'],)
endforeach

wsi_surface_protocol_spec = executable(
  'dxmt9-wsi-surface-protocol-spec',
  'wsi_surface_protocol_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-wsi-surface-protocol-spec', wsi_surface_protocol_spec, suite: ['bridge', 'cpu'])

bridge_ops_spec = executable(
  'dxmt9-bridge-ops-spec',
  'bridge_ops_spec.cpp',
  bridge_codegen[0],
  include_directories: [
    dxmt9_inc,
    bridge_gen_inc,
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-bridge-ops-spec', bridge_ops_spec, suite: ['bridge', 'cpu'])

# PE ABI/codegen source audit and fault-matrix / bridge-codegen Python harnesses
# live in tests/scripts/meson.build.

bridge_marshalling_value_spec = executable(
  'dxmt9-bridge-marshalling-value-spec',
  'bridge_marshalling_value_spec.cpp',
  bridge_codegen[0],
  include_directories: [
    dxmt9_inc,
    bridge_gen_inc,
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-bridge-marshalling-value-spec', bridge_marshalling_value_spec, suite: ['bridge', 'cpu'])

# Regression test for the wow64 texture-lock shadow allocation size.
# SFIV crashed at 0x1A4B1000 because a BC3 1x1 mip's shadow was sized
# to one 4KB page yet the game wrote past it. The helper that backs
# the fix is unit-tested here so the size formula stays honest.
texture_lock_shadow_spec = executable(
  'dxmt9-texture-lock-shadow-spec',
  'texture_lock_shadow_spec.cpp',
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc,
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-texture-lock-shadow-spec', texture_lock_shadow_spec, suite: ['bridge', 'cpu'])

foreach spec : [
  ['chunk-record-layout', 'chunk_record_layout_spec.cpp'],
  ['chunk-record-registry', 'chunk_record_registry_spec.cpp'],
  ['chunk-record-validation', 'chunk_record_validation_spec.cpp'],
  ['direct-wire-ingress', 'direct_wire_ingress_spec.cpp'],
]
  target = executable('dxmt9-' + spec[0] + '-spec', spec[1],
    include_directories: dxmt9_inc,
    dependencies: [dxmt9_dep, dxmt9_frontend_dep],
    link_args: dxmt9_test_link_args)
  test('dxmt9-' + spec[0] + '-spec', target, env: dxmt9_native_test_env, suite: ['bridge', 'cpu'])
endforeach

draw_parent_completion_spec = executable(
  'dxmt9-draw-parent-completion-spec',
  'draw_parent_completion_spec.cpp',
  include_directories: [dxmt9_tests_conformance_d3d9_inc],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-draw-parent-completion-spec', draw_parent_completion_spec, suite: ['bridge', 'cpu'])

tracing_batch_spec = executable(
  'dxmt9-tracing-batch-spec', 'tracing_batch_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc, dxmt9_util_internal_inc],
)
test('dxmt9-tracing-batch-spec', tracing_batch_spec, suite: ['bridge', 'observability', 'cpu'])

wave4_pe_ring_warm_pin_prop_spec = executable(
  'dxmt9-wave4-pe-ring-warm-pin-prop-spec',
  'wave4_pe_ring_warm_pin_prop_spec.cpp',
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc,
  ],
  link_with: dxmt9_pe_producer_seam_test_lib,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dependency('threads')],
  cpp_args: ['-DDXMT9_PE_SHADOW_TEST_SEAM=1'],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-wave4-pe-ring-warm-pin-prop-spec', wave4_pe_ring_warm_pin_prop_spec,
     env: dxmt9_native_test_env,
  suite: ['bridge', 'cpu'],)

shared_query_table_prop_spec = executable(
  'dxmt9-shared-query-table-prop-spec',
  'shared_query_table_prop_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: dependency('threads'),
  link_args: dxmt9_test_link_args,
)
test('dxmt9-shared-query-table-prop-spec', shared_query_table_prop_spec,
     env: dxmt9_native_test_env,
  suite: ['bridge', 'cpu'],)

# Pure bookkeeping pin on the wow64 low-4GB shadow-lock block pool
# (src/d3d9/provider/device_c_low4gb_pool.hpp): bucket sizing, hit/miss/eviction
# accounting, and the per-bucket/total-byte caps. The real OS-backed
# allocator (allocateLow4GB/freeLow4GB in device_c_marshal.cpp) needs
# __APPLE__/Wine symbol resolution and is not host-testable, so only this
# policy core is pinned here.
device_c_low4gb_pool_spec = executable(
  'dxmt9-device-c-low4gb-pool-spec',
  'device_c_low4gb_pool_spec.cpp',
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc,
  ],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-device-c-low4gb-pool-spec', device_c_low4gb_pool_spec, suite: ['bridge', 'cpu'])

low4gb_texture_backing_prop_spec = executable(
  'dxmt9-low4gb-texture-backing-prop-spec',
  'low4gb_texture_backing_prop_spec.cpp',
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc,
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-low4gb-texture-backing-prop-spec', low4gb_texture_backing_prop_spec,
     env: dxmt9_native_test_env_vars + ['DXMT9_DEBUG_DISABLE_SHADER_ARCHIVE=1'],
  suite: ['bridge', 'cpu'],)

# CPU-only canonical chunk-build microbenchmark (boundary B1). Times typed sparse
# record construction, sealing, and canonical preflight without bridge/Metal/GPU. Output
# scrape line: `[chunk_record_micro] iterations=... mean_ns=... ...`.
chunk_record_micro_spec = executable(
  'dxmt9-chunk-record-micro-spec',
  'chunk_record_micro_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-chunk-record-micro-spec', chunk_record_micro_spec,
     env: dxmt9_native_test_env_vars,
  suite: ['bridge', 'cpu'],)
