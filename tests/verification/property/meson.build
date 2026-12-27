# Cross-cutting Lean 4 executable oracle <-> C++ differential specs (R-VERIF-41.4).

ring_lean_differential_prop_spec = executable(
  'dxmt9-ring-lean-differential-spec',
  'ring_lean_differential_prop_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-ring-lean-differential-spec', ring_lean_differential_prop_spec,
     args: [join_paths(meson.project_source_root(),
                       'formal/lean/.lake/build/bin/dxmt9-ring-lean-oracle')],
     env: dxmt9_native_test_env,
     suite: ['verification', 'cpu'])

state_lean_differential_prop_spec = executable(
  'dxmt9-state-lean-differential-spec',
  'state_lean_differential_prop_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc],
)
test('dxmt9-state-lean-differential-spec', state_lean_differential_prop_spec,
     args: [join_paths(meson.project_source_root(),
                       'formal/lean/.lake/build/bin/dxmt9-state-lean-oracle')],
     env: dxmt9_native_test_env,
     suite: ['verification', 'cpu'])

formal_lean_differential_prop_spec = executable(
  'dxmt9-formal-lean-differential-spec',
  ['formal_lean_differential_prop_spec.cpp', dxmt9_chunk_validate_src],
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc],
  dependencies: [dxmt9_util_dep, dxmt9_direct_wire_cpu_test_dep],
)
test('dxmt9-formal-lean-differential-spec', formal_lean_differential_prop_spec,
     args: [join_paths(meson.project_source_root(),
                       'formal/lean/.lake/build/bin/dxmt9-formal-lean-oracle')],
     env: dxmt9_native_test_env,
     suite: ['verification', 'cpu'])

semantics_lean_differential_prop_spec = executable(
  'dxmt9-semantics-lean-differential-spec',
  [
    'semantics_lean_differential_prop_spec.cpp',
    'semantics_lean_diff_core_format.cpp',
    'semantics_lean_diff_shader_ffp.cpp',
    'semantics_lean_diff_runtime.cpp',
  ],
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-semantics-lean-differential-spec', semantics_lean_differential_prop_spec,
     args: [join_paths(meson.project_source_root(),
                       'formal/lean/.lake/build/bin/dxmt9-semantics-lean-oracle')],
     env: dxmt9_native_test_env,
     suite: ['verification', 'cpu'])

shader_air_certified_validation_spec = executable(
  'dxmt9-shader-air-certified-validation-spec',
  ['shader_air_certified_validation_spec.cpp'],
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-shader-air-certified-validation-spec', shader_air_certified_validation_spec,
     args: [join_paths(meson.project_source_root(),
                       'formal/lean/.lake/build/bin/dxmt9-shader-air-validator')],
     env: dxmt9_native_test_env,
     suite: ['verification', 'cpu'])

shader_msl_certified_validation_spec = executable(
  'dxmt9-shader-msl-certified-validation-spec',
  ['shader_msl_certified_validation_spec.cpp'],
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-shader-msl-certified-validation-spec', shader_msl_certified_validation_spec,
     args: [join_paths(meson.project_source_root(),
                       'formal/lean/.lake/build/bin/dxmt9-shader-msl-validator')],
     env: dxmt9_native_test_env,
     suite: ['verification', 'cpu'])

shader_d3dbc_certified_validation_spec = executable(
  'dxmt9-shader-d3dbc-certified-validation-spec',
  ['shader_d3dbc_certified_validation_spec.cpp'],
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-shader-d3dbc-certified-validation-spec', shader_d3dbc_certified_validation_spec,
     args: [join_paths(meson.project_source_root(),
                       'formal/lean/.lake/build/bin/dxmt9-shader-d3dbc-validator')],
     env: dxmt9_native_test_env,
     suite: ['verification', 'cpu'])

tbdr_certified_validation_spec = executable(
  'dxmt9-tbdr-certified-validation-spec',
  ['tbdr_certified_validation_spec.cpp'],
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-tbdr-certified-validation-spec', tbdr_certified_validation_spec,
     args: [join_paths(meson.project_source_root(),
                       'formal/lean/.lake/build/bin/dxmt9-tbdr-validator')],
     env: dxmt9_native_test_env,
     suite: ['verification', 'cpu'])

shader_tbdr_cross_certified_spec = executable(
  'dxmt9-shader-tbdr-cross-certified-spec',
  ['shader_tbdr_cross_certified_spec.cpp'],
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-shader-tbdr-cross-certified-spec', shader_tbdr_cross_certified_spec,
     args: [join_paths(meson.project_source_root(),
                       'formal/lean/.lake/build/bin/dxmt9-cross-validator')],
     env: dxmt9_native_test_env,
     suite: ['verification', 'cpu'])

d3d8_lean_differential_prop_spec = executable(
  'dxmt9-d3d8-lean-differential-spec',
  'd3d8_lean_differential_prop_spec.cpp',
  include_directories: [dxmt9_d3d8_inc],
)
test('dxmt9-d3d8-lean-differential-spec', d3d8_lean_differential_prop_spec,
     args: [join_paths(meson.project_source_root(),
                       'formal/lean/.lake/build/bin/dxmt9-d3d8-lean-oracle')],
     env: dxmt9_native_test_env,
     suite: ['verification', 'cpu'])
