# Resource pool, MTLHeap, lifetime/hazard FSM, and upload ring specs.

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

wmt_generate_mipmaps_metal_spec = executable(
  'dxmt9-wmt-generate-mipmaps-metal-spec',
  'generate_mipmaps_gpu_spec.mm',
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

heap_pooling_spec = executable(
  'dxmt9-heap-pooling-spec',
  'heap_pooling_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-heap-pooling-spec', heap_pooling_spec, suite: ['resources', 'cpu'])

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
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-texture-upload-outcome-spec', texture_upload_outcome_spec,
     env: dxmt9_native_test_env,
  suite: ['resources', 'cpu'],)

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

zero_copy_uma_ring_prop_spec = executable(
  'dxmt9-zero-copy-uma-ring-prop-spec',
  'zero_copy_uma_ring_prop_gpu_spec.mm',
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

buffer_read_proof_spec = executable(
  'dxmt9-buffer-read-proof-spec',
  'buffer_read_proof_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep, dependency('threads')],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-buffer-read-proof-spec', buffer_read_proof_spec,
  env: dxmt9_native_test_env,
  is_parallel: false,
  timeout: 30,
  suite: ['resources', 'gpu'],)
