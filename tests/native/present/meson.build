# Present acquisition, boundary, vsync, and CB split specs.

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

present_qol_spec = executable(
  'dxmt9-present-qol-spec',
  'present_qol_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_util_internal_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_util_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-present-qol-spec', present_qol_spec,
     env: dxmt9_native_test_env,
  suite: ['present', 'cpu'],)

present_cb_split_prop_spec = executable(
  'dxmt9-present-cb-split-prop-spec',
  'present_cb_split_prop_spec.cpp',
  dependencies: dependency('threads'),
)
test('dxmt9-present-cb-split-prop-spec', present_cb_split_prop_spec,
     env: dxmt9_native_test_env,
  suite: ['present', 'cpu'],)
