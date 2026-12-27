# Pipeline key, archive prewarm, async prefetch, blend, and compile profile specs.

metal_shader_compile_profile_spec = executable(
  'dxmt9-metal-shader-compile-profile-spec',
  'metal_shader_compile_profile_gpu_spec.mm',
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

air_pso_msl_fallback_gpu_spec = executable(
  'dxmt9-air-pso-msl-fallback-gpu-spec',
  'air_pso_msl_fallback_gpu_spec.mm',
  objcpp_args: ['-fobjc-arc'],
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep,
    dependency('appleframeworks', modules: ['Foundation', 'Metal'])],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-air-pso-msl-fallback-gpu-spec', air_pso_msl_fallback_gpu_spec,
  env: dxmt9_native_test_env_vars + ['DXMT9_PERF_COUNTERS=1'],
  is_parallel: false,
  timeout: 30,
  suite: ['pipeline', 'gpu'],)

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

archive_clear_cache_spec = executable(
  'dxmt9-archive-clear-cache-spec',
  'archive_clear_cache_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-archive-clear-cache-spec', archive_clear_cache_spec,
     env: dxmt9_native_test_env,
  suite: ['pipeline', 'cpu'],)

archive_lru_prune_spec = executable(
  'dxmt9-archive-lru-prune-spec',
  'archive_lru_prune_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-archive-lru-prune-spec', archive_lru_prune_spec,
     env: dxmt9_native_test_env,
  suite: ['pipeline', 'cpu'],)

blend_op_family_spec = executable(
  'dxmt9-blend-op-family-spec',
  'blend_op_family_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-blend-op-family-spec', blend_op_family_spec, suite: ['pipeline', 'cpu'])

async_pso_prefetch_prop_spec = executable(
  'dxmt9-async-pso-prefetch-prop-spec',
  'async_pso_prefetch_prop_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_util_internal_inc],
  dependencies: dependency('threads'),
)
test('dxmt9-async-pso-prefetch-prop-spec', async_pso_prefetch_prop_spec,
     env: dxmt9_native_test_env,
  suite: ['pipeline', 'cpu'],)
