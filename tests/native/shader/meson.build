# Shader translator transform spec.

shader_transform_spec = executable(
  'dxmt9-shader-transform-spec',
  'shader_transform_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-shader-transform-spec', shader_transform_spec, suite: ['shader', 'cpu'])

shader_opcode_audit_spec = executable(
  'dxmt9-shader-opcode-audit-spec',
  'opcode_audit_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-shader-opcode-audit-spec', shader_opcode_audit_spec, suite: ['shader', 'audits', 'cpu'])
test('dxmt9-opcode-audit-spec', shader_opcode_audit_spec, suite: ['shader', 'audits', 'cpu'])

shader_ir_opt_prop_spec = executable(
  'dxmt9-shader-ir-opt-prop-spec',
  ['shader_ir_opt_prop_spec.cpp', dxmt9_ssa_opt_diff_abi_src, dxmt9_shader_ssa_msl_test_src],
  include_directories: [
    dxmt9_inc,
    dxmt9_runtime_root_inc,
    dxmt9_verification_fuzz_inc,
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-shader-ir-opt-prop-spec', shader_ir_opt_prop_spec,
     env: [
       'DXMT9_MSL_VALIDATOR_BIN=' + join_paths(
         meson.project_source_root(), 'formal/lean/.lake/build/bin/dxmt9-shader-msl-validator'),
     ],
     suite: ['shader', 'cpu'])

shader_ssa_ir_spec = executable(
  'dxmt9-shader-ssa-ir-spec',
  ['shader_ssa_ir_spec.cpp', dxmt9_shader_ssa_msl_test_src],
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-shader-ssa-ir-spec', shader_ssa_ir_spec, suite: ['shader', 'cpu'])

shader_dual_backend_prop_spec = executable(
  'dxmt9-shader-dual-backend-prop-spec',
  ['shader_dual_backend_prop_spec.cpp', dxmt9_shader_ssa_msl_test_src],
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
  install: false,
)

test('dxmt9-shader-dual-backend-prop-spec', shader_dual_backend_prop_spec, suite: ['shader', 'cpu'])

if host_machine.system() == 'darwin' and not meson.is_cross_build()
  shader_air_smoke_spec = executable(
    'dxmt9-shader-air-smoke-spec',
    ['shader_air_smoke_gpu_spec.mm', dxmt9_shader_ssa_msl_test_src],
    objcpp_args: ['-fobjc-arc'],
    include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
    dependencies: [
      dxmt9_dep,
      dxmt9_frontend_dep,
      dependency('appleframeworks', modules: ['Foundation', 'Metal']),
    ],
    link_args: dxmt9_test_link_args,
    install: false,
  )

  test('dxmt9-shader-air-smoke-spec', shader_air_smoke_spec, suite: ['shader', 'gpu'])
endif

if host_machine.system() == 'darwin' and not meson.is_cross_build()
  applegpu_sub = subproject('applegpu')
  applegpu_extractor = applegpu_sub.get_variable('metal_archive_extractor')

  agx_case_emitter = executable(
    'dxmt9-agx-case-emitter',
    'agx_case_emitter.cpp',
    include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
    dependencies: [dxmt9_dep, dxmt9_frontend_dep],
    link_args: dxmt9_test_link_args,
    install: false,
  )

  agx_archive_compile = executable(
    'dxmt9-agx-archive-compile',
    'agx_archive_compile.mm',
    objc_args: ['-fobjc-arc'],
    objcpp_args: ['-fobjc-arc'],
    dependencies: [dependency('appleframeworks', modules: ['Foundation', 'Metal'])],
    install: false,
  )

  test('dxmt9-shader-agx-audit', python3,
       args: [
         join_paths(meson.project_source_root(), 'scripts/check/audit_shader_agx.py'),
         '--manifest', join_paths(meson.project_source_root(), 'tests/native/shader/agx/MANIFEST.toml'),
         '--extractor', applegpu_extractor.full_path(),
         '--compiler', agx_archive_compile.full_path(),
         '--emitter', agx_case_emitter.full_path(),
         '--receipt-out', join_paths(meson.current_build_dir(), 'agx_audit_receipt.json'),
         '--meson-test',
       ],
       depends: [applegpu_extractor, agx_archive_compile, agx_case_emitter],
       suite: ['shader', 'agx', 'gpu'],
       is_parallel: false,
       timeout: 60)

  shader_air_diff_spec = executable(
    'dxmt9-shader-air-diff-spec',
    ['shader_air_diff_gpu_spec.mm', dxmt9_shader_ssa_msl_test_src],
    objcpp_args: ['-fobjc-arc'],
    include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
    dependencies: [
      dxmt9_dep,
      dxmt9_frontend_dep,
      dependency('appleframeworks', modules: ['Foundation', 'Metal']),
    ],
    link_args: dxmt9_test_link_args,
    install: false,
  )

  test('dxmt9-shader-air-diff-spec', shader_air_diff_spec,
       args: [
         '--extractor', applegpu_extractor.full_path(),
         '--compiler', agx_archive_compile.full_path(),
         '--python', python3.full_path(),
         '--disasm', join_paths(meson.project_source_root(), 'subprojects/applegpu/disassemble.py'),
       ],
       depends: [applegpu_extractor, agx_archive_compile],
       suite: ['shader', 'agx', 'gpu'],
       is_parallel: false,
       timeout: 120)

  shader_air_runtime_abi_spec = executable(
    'dxmt9-shader-air-runtime-abi-spec',
    ['shader_air_runtime_abi_gpu_spec.mm', dxmt9_shader_ssa_msl_test_src],
    objcpp_args: ['-fobjc-arc'],
    include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
    dependencies: [
      dxmt9_dep,
      dxmt9_frontend_dep,
      dependency('appleframeworks', modules: ['Foundation', 'Metal']),
    ],
    link_args: dxmt9_test_link_args,
    install: false,
  )

  test('dxmt9-shader-air-runtime-abi-spec', shader_air_runtime_abi_spec,
       suite: ['shader', 'gpu'],
       timeout: 60)

  shader_air_adversarial_spec = executable(
    'dxmt9-shader-air-adversarial-spec',
    ['shader_air_adversarial_gpu_spec.mm', dxmt9_shader_ssa_msl_test_src],
    objcpp_args: ['-fobjc-arc'],
    include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
    dependencies: [
      dxmt9_dep,
      dxmt9_frontend_dep,
      dependency('appleframeworks', modules: ['Foundation', 'Metal']),
    ],
    link_args: dxmt9_test_link_args,
    install: false,
  )

  test('dxmt9-shader-air-adversarial-spec', shader_air_adversarial_spec,
       args: [
         '--extractor', applegpu_extractor.full_path(),
         '--compiler', agx_archive_compile.full_path(),
         '--python', python3.full_path(),
         '--disasm', join_paths(meson.project_source_root(), 'subprojects/applegpu/disassemble.py'),
       ],
       depends: [applegpu_extractor, agx_archive_compile],
       suite: ['shader', 'agx', 'gpu'],
       is_parallel: false,
       timeout: 120)

  shader_air_batch_gate = executable(
    'dxmt9-shader-air-batch-gate',
    ['shader_air_batch_gate.mm', dxmt9_shader_ssa_msl_test_src],
    objcpp_args: ['-fobjc-arc'],
    include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
    dependencies: [
      dxmt9_dep,
      dxmt9_frontend_dep,
      dependency('appleframeworks', modules: ['Foundation', 'Metal']),
    ],
    link_args: dxmt9_test_link_args,
    install: false,
  )

  shader_air_batch_gate_selftest = executable(
    'dxmt9-shader-air-batch-gate-selftest',
    'shader_air_batch_gate_selftest.cpp',
    include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
    dependencies: [dxmt9_dep, dxmt9_frontend_dep],
    link_args: dxmt9_test_link_args,
    install: false,
  )

  test('dxmt9-shader-air-batch-gate-selftest', shader_air_batch_gate_selftest,
       args: [
         '--gate', shader_air_batch_gate.full_path(),
         '--extractor', applegpu_extractor.full_path(),
         '--python', python3.full_path(),
         '--disasm', join_paths(meson.project_source_root(), 'subprojects/applegpu/disassemble.py'),
         '--certify-d3dbc', join_paths(meson.project_source_root(),
                                       'formal/lean/.lake/build/bin/dxmt9-shader-d3dbc-validator'),
         '--certify-air', join_paths(meson.project_source_root(),
                                     'formal/lean/.lake/build/bin/dxmt9-shader-air-validator'),
         '--certify-msl', join_paths(meson.project_source_root(),
                                     'formal/lean/.lake/build/bin/dxmt9-shader-msl-validator'),
       ],
       depends: [shader_air_batch_gate, applegpu_extractor],
       suite: ['shader', 'agx', 'gpu'],
       is_parallel: false,
       timeout: 120)
endif

# Consolidated CPU shader contract and FFP MSL specs.

# Byte-equal determinism + sensitivity regression guard for the MSL
# source generators (translator + FFP + dispatch wrapper). Pairs with
# the FFP variant-key determinism spec
# (tests/native/backend/ffp_key_determinism_spec.cpp), which covers
# state -> key, by covering key -> source. Pure source-level value
# comparison; no Metal device, no env-var dependencies.
shader_source_determinism_spec = executable(
  'dxmt9-shader-source-determinism-spec',
  'shader_source_determinism_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-shader-source-determinism-spec', shader_source_determinism_spec,
     env: dxmt9_native_test_env_vars + ['DXMT9_DEBUG_DISABLE_SHADER_ARCHIVE=1'],
  suite: ['shader', 'cpu'],)

draw_uniforms_layout_spec = executable(
  'dxmt9-draw-uniforms-layout-spec',
  'draw_uniforms_layout_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-draw-uniforms-layout-spec', draw_uniforms_layout_spec,
     env: dxmt9_native_test_env_vars,
  suite: ['shader', 'cpu'],)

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

vs_const_bank_split_prop_spec = executable(
  'dxmt9-vs-const-bank-split-prop-spec',
  'vs_const_bank_split_prop_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
)
test('dxmt9-vs-const-bank-split-prop-spec', vs_const_bank_split_prop_spec,
     env: dxmt9_native_test_env,
  suite: ['shader', 'cpu'],)
