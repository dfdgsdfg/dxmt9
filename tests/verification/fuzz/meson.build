# Entire subtree is opt-in; neither Cargo nor Rust is discovered by Meson.
coverage_args = ['-fprofile-instr-generate', '-fcoverage-mapping']
if not meson.get_compiler('cpp').has_multi_arguments(coverage_args)
  error('dxmt9_ephyra requires Clang LLVM source-based coverage support')
endif
v2_validator = shared_library(
  'dxmt9_ephyra_v2_validator',
  ['v2_validator_abi.cpp'] + dxmt9_chunk_validate_src,
  include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc],
  cpp_args: coverage_args,
  link_args: ['-fprofile-instr-generate'],
  install: false,
)
# Compile the header-embedded smoke main as C, ensuring this really is a C ABI.
smoke_source = configure_file(input: 'v2_validator_abi.h', output: 'v2_validator_smoke.c', copy: true)
v2_smoke = executable(
  'dxmt9-ephyra-v2-validator-smoke', smoke_source,
  c_args: ['-DDXMT9_EPHYRA_SMOKE_MAIN'],
  link_with: v2_validator,
  install: false,
)
test('dxmt9-ephyra-v2-validator-smoke', v2_smoke, suite: ['ephyra', 'cpu'])

direct_state = shared_library(
  'dxmt9_ephyra_direct_state',
  ['direct_state_abi.cpp'] + dxmt9_direct_encode_state_src,
  include_directories: [dxmt9_inc, dxmt9_d3d9_wire_inc, dxmt9_runtime_root_inc],
  cpp_args: coverage_args,
  link_args: ['-fprofile-instr-generate'],
  install: false,
)
direct_smoke_source = configure_file(input: 'direct_state_abi.h', output: 'direct_state_smoke.c', copy: true)
direct_smoke = executable(
  'dxmt9-ephyra-direct-state-smoke', direct_smoke_source,
  c_args: ['-DDXMT9_EPHYRA_SMOKE_MAIN'],
  link_with: direct_state,
  install: false,
)
test('dxmt9-ephyra-direct-state-smoke', direct_smoke, suite: ['ephyra', 'cpu'])

direct_encoder = shared_library(
  'dxmt9_ephyra_direct_encoder',
  ['direct_encoder_abi.cpp'] + dxmt9_chunk_validate_src + dxmt9_direct_metal_encoder_core_src +
  dxmt9_direct_encode_state_src + dxmt9_direct_wire_storage_src,
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc,
    dxmt9_d3d9_wire_inc,
    dxmt9_runtime_root_inc,
    dxmt9_benchmarks_inc,
  ],
  dependencies: dxmt9_util_dep,
  cpp_args: coverage_args,
  link_args: ['-fprofile-instr-generate'],
  install: false,
)
# Meson library target spelling uses underscores, like the other two ABI libraries.
# Alias supplies the public hyphenated compile target without changing the FFI name.
alias_target('dxmt9-ephyra-direct-encoder', direct_encoder)
encoder_smoke_source = configure_file(input: 'direct_encoder_abi.h', output: 'direct_encoder_smoke.c', copy: true)
encoder_smoke = executable(
  'dxmt9-ephyra-direct-encoder-smoke', encoder_smoke_source,
  c_args: ['-DDXMT9_EPHYRA_SMOKE_MAIN'],
  link_with: direct_encoder,
  install: false,
)
test('dxmt9-ephyra-direct-encoder-smoke', encoder_smoke, suite: ['ephyra', 'cpu'])
test('dxmt9-ephyra-wire-cost', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_hunt_ephyra.py'),
            '--native', direct_encoder],
     suite: ['ephyra', 'cpu'])

direct_binding_shadow = shared_library(
  'dxmt9_ephyra_direct_binding_shadow',
  ['direct_binding_shadow_abi.cpp'],
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  cpp_args: coverage_args,
  link_args: ['-fprofile-instr-generate'],
  install: false,
)
alias_target('dxmt9-ephyra-direct-binding-shadow', direct_binding_shadow)
shadow_smoke_source = configure_file(
  input: 'direct_binding_shadow_abi.h',
  output: 'direct_binding_shadow_smoke.c',
  copy: true,
)
shadow_smoke = executable(
  'dxmt9-ephyra-direct-binding-shadow-smoke',
  shadow_smoke_source,
  c_args: ['-DDXMT9_EPHYRA_SMOKE_MAIN'],
  link_with: direct_binding_shadow,
  install: false,
)
test('dxmt9-ephyra-direct-binding-shadow-smoke', shadow_smoke, suite: ['ephyra', 'cpu'])

buffer_rename_ring = shared_library(
  'dxmt9_ephyra_buffer_rename_ring',
  ['buffer_rename_ring_abi.cpp'],
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  cpp_args: coverage_args,
  link_args: ['-fprofile-instr-generate'],
  install: false,
)
alias_target('dxmt9-ephyra-buffer-rename-ring', buffer_rename_ring)
rename_smoke_source = configure_file(
  input: 'buffer_rename_ring_abi.h',
  output: 'buffer_rename_ring_smoke.c',
  copy: true,
)
rename_smoke = executable(
  'dxmt9-ephyra-buffer-rename-ring-smoke',
  rename_smoke_source,
  c_args: ['-DDXMT9_EPHYRA_SMOKE_MAIN'],
  link_with: buffer_rename_ring,
  install: false,
)
test('dxmt9-ephyra-buffer-rename-ring-smoke', rename_smoke, suite: ['ephyra', 'cpu'])

pass_store_elision = shared_library(
  'dxmt9_ephyra_pass_store_elision',
  ['pass_store_elision_abi.cpp', 'pass_elision_rules.cpp'] +
  dxmt9_direct_metal_encoder_core_src + dxmt9_direct_encode_state_src +
  dxmt9_direct_wire_storage_src,
  include_directories: [dxmt9_inc, dxmt9_d3d9_wire_inc, dxmt9_runtime_root_inc],
  dependencies: dxmt9_util_dep,
  cpp_args: coverage_args,
  link_args: ['-fprofile-instr-generate'],
  install: false,
)
alias_target('dxmt9-ephyra-pass-store-elision', pass_store_elision)
elision_smoke_source = configure_file(
  input: 'pass_store_elision_abi.h',
  output: 'pass_store_elision_smoke.c',
  copy: true,
)
elision_smoke = executable(
  'dxmt9-ephyra-pass-store-elision-smoke',
  elision_smoke_source,
  c_args: ['-DDXMT9_EPHYRA_SMOKE_MAIN'],
  link_with: pass_store_elision,
  install: false,
)
test('dxmt9-ephyra-pass-store-elision-smoke', elision_smoke, suite: ['ephyra', 'cpu'])

pe_recorder_stateblock = shared_library(
  'dxmt9_ephyra_pe_recorder_stateblock',
  ['pe_recorder_stateblock_abi.cpp'],
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc,
  ],
  dependencies: [dxmt9_util_dep],
  cpp_args: coverage_args,
  link_args: ['-fprofile-instr-generate'],
  install: false,
)
alias_target('dxmt9-ephyra-pe-recorder-stateblock', pe_recorder_stateblock)
pe_sb_smoke_source = configure_file(
  input: 'pe_recorder_stateblock_abi.h',
  output: 'pe_recorder_stateblock_smoke.c',
  copy: true,
)
pe_sb_smoke = executable(
  'dxmt9-ephyra-pe-recorder-stateblock-smoke',
  pe_sb_smoke_source,
  c_args: ['-DDXMT9_EPHYRA_SMOKE_MAIN'],
  link_with: pe_recorder_stateblock,
  install: false,
)
test('dxmt9-ephyra-pe-recorder-stateblock-smoke', pe_sb_smoke, suite: ['ephyra', 'cpu'])

query_lifecycle = shared_library(
  'dxmt9_ephyra_query_lifecycle',
  ['query_lifecycle_abi.cpp', 'query_schedule.cpp'],
  include_directories: [
    dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_d3d9_root_inc, dxmt9_util_internal_inc,
    dxmt9_native_pe_test_inc,
  ],
  cpp_args: coverage_args,
  link_args: ['-fprofile-instr-generate'],
  install: false,
)
alias_target('dxmt9-ephyra-query-lifecycle', query_lifecycle)
query_smoke_source = configure_file(
  input: 'query_lifecycle_abi.h',
  output: 'query_lifecycle_smoke.c',
  copy: true,
)
query_smoke = executable(
  'dxmt9-ephyra-query-lifecycle-smoke',
  query_smoke_source,
  c_args: ['-DDXMT9_EPHYRA_SMOKE_MAIN'],
  link_with: query_lifecycle,
  install: false,
)
test('dxmt9-ephyra-query-lifecycle-smoke', query_smoke, suite: ['ephyra', 'cpu'])

d3dbc_msl_lowering = shared_library(
  'dxmt9_ephyra_d3dbc_msl_lowering',
  ['d3dbc_msl_lowering_abi.cpp'] + dxmt9_ephyra_shader_msl_srcs,
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  cpp_args: coverage_args,
  link_args: ['-fprofile-instr-generate'],
  install: false,
)
alias_target('dxmt9-ephyra-d3dbc-msl-lowering', d3dbc_msl_lowering)
d3dbc_smoke_source = configure_file(
  input: 'd3dbc_msl_lowering_abi.h',
  output: 'd3dbc_msl_lowering_smoke.c',
  copy: true,
)
d3dbc_smoke = executable(
  'dxmt9-ephyra-d3dbc-msl-lowering-smoke',
  d3dbc_smoke_source,
  c_args: ['-DDXMT9_EPHYRA_SMOKE_MAIN'],
  link_with: d3dbc_msl_lowering,
  install: false,
)
test('dxmt9-ephyra-d3dbc-msl-lowering-smoke', d3dbc_smoke, suite: ['ephyra', 'cpu'])

resource_lifetime_reclaim = shared_library(
  'dxmt9_ephyra_resource_lifetime_reclaim',
  ['resource_lifetime_reclaim_abi.cpp'],
  include_directories: [
    dxmt9_inc,
    dxmt9_runtime_root_inc,
    dxmt9_d3d9_root_inc,
    dxmt9_d3d9_wire_inc,
  ],
  cpp_args: coverage_args,
  link_args: ['-fprofile-instr-generate'],
  install: false,
)
alias_target('dxmt9-ephyra-resource-lifetime-reclaim', resource_lifetime_reclaim)
rl_smoke_source = configure_file(
  input: 'resource_lifetime_reclaim_abi.h',
  output: 'resource_lifetime_reclaim_smoke.c',
  copy: true,
)
rl_smoke = executable(
  'dxmt9-ephyra-resource-lifetime-reclaim-smoke',
  rl_smoke_source,
  c_args: ['-DDXMT9_EPHYRA_SMOKE_MAIN'],
  link_with: resource_lifetime_reclaim,
  install: false,
)
test('dxmt9-ephyra-resource-lifetime-reclaim-smoke', rl_smoke, suite: ['ephyra', 'cpu'])

present_wsi_tokens = shared_library(
  'dxmt9_ephyra_present_wsi_tokens',
  ['present_wsi_tokens_abi.cpp'],
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_d3d9_wire_inc, dxmt9_util_internal_inc],
  cpp_args: coverage_args,
  link_args: ['-fprofile-instr-generate'],
  install: false,
)
alias_target('dxmt9-ephyra-present-wsi-tokens', present_wsi_tokens)
pwt_smoke_source = configure_file(
  input: 'present_wsi_tokens_abi.h',
  output: 'present_wsi_tokens_smoke.c',
  copy: true,
)
pwt_smoke = executable(
  'dxmt9-ephyra-present-wsi-tokens-smoke',
  pwt_smoke_source,
  c_args: ['-DDXMT9_EPHYRA_SMOKE_MAIN'],
  link_with: present_wsi_tokens,
  install: false,
)
test('dxmt9-ephyra-present-wsi-tokens-smoke', pwt_smoke, suite: ['ephyra', 'cpu'])

queue_mipmap_tracing = shared_library(
  'dxmt9_ephyra_queue_mipmap_tracing',
  ['queue_mipmap_tracing_abi.cpp'] + dxmt9_direct_encode_queue_src +
  dxmt9_direct_wire_storage_src,
  dependencies: [dxmt9_util_dep, dxmt9_trace_dep],
  include_directories: [
    dxmt9_inc,
    dxmt9_runtime_root_inc,
    dxmt9_d3d9_root_inc,
    dxmt9_d3d9_wire_inc,
  ],
  cpp_args: coverage_args,
  link_args: ['-fprofile-instr-generate'],
  install: false,
)
alias_target('dxmt9-ephyra-queue-mipmap-tracing', queue_mipmap_tracing)
qmt_smoke_source = configure_file(
  input: 'queue_mipmap_tracing_abi.h',
  output: 'queue_mipmap_tracing_smoke.c',
  copy: true,
)
qmt_smoke = executable(
  'dxmt9-ephyra-queue-mipmap-tracing-smoke',
  qmt_smoke_source,
  c_args: ['-DDXMT9_EPHYRA_SMOKE_MAIN'],
  link_with: queue_mipmap_tracing,
  install: false,
)
test('dxmt9-ephyra-queue-mipmap-tracing-smoke', qmt_smoke, suite: ['ephyra', 'cpu'])

ring_proof = shared_library(
  'dxmt9_ephyra_ring_proof',
  ['ring_proof_abi.cpp'],
  include_directories: [
    dxmt9_inc,
    dxmt9_runtime_root_inc,
    dxmt9_d3d9_wire_inc,
  ],
  cpp_args: coverage_args,
  link_args: ['-fprofile-instr-generate'],
  install: false,
)
alias_target('dxmt9-ephyra-ring-proof', ring_proof)
ring_proof_smoke_source = configure_file(
  input: 'ring_proof_abi.h',
  output: 'ring_proof_smoke.c',
  copy: true,
)
ring_proof_smoke = executable(
  'dxmt9-ephyra-ring-proof-smoke',
  ring_proof_smoke_source,
  c_args: ['-DDXMT9_EPHYRA_SMOKE_MAIN'],
  link_with: ring_proof,
  install: false,
)
test('dxmt9-ephyra-ring-proof-smoke', ring_proof_smoke, suite: ['ephyra', 'cpu'])

ring_lifecycle = shared_library(
  'dxmt9_ephyra_ring_lifecycle',
  ['ring_lifecycle_abi.cpp'] + dxmt9_direct_wire_storage_src,
  dependencies: [dxmt9_util_dep],
  include_directories: [
    dxmt9_inc,
    dxmt9_runtime_root_inc,
    dxmt9_d3d9_root_inc,
    dxmt9_d3d9_wire_inc,
    dxmt9_util_internal_inc,
  ],
  cpp_args: coverage_args,
  link_args: ['-fprofile-instr-generate'],
  install: false,
)
alias_target('dxmt9-ephyra-ring-lifecycle', ring_lifecycle)
ring_lifecycle_smoke_source = configure_file(
  input: 'ring_lifecycle_abi.h',
  output: 'ring_lifecycle_smoke.c',
  copy: true,
)
ring_lifecycle_smoke = executable(
  'dxmt9-ephyra-ring-lifecycle-smoke',
  ring_lifecycle_smoke_source,
  c_args: ['-DDXMT9_EPHYRA_SMOKE_MAIN'],
  link_with: ring_lifecycle,
  install: false,
)
test('dxmt9-ephyra-ring-lifecycle-smoke', ring_lifecycle_smoke, suite: ['ephyra', 'cpu'])

ssa_opt_diff = shared_library(
  'dxmt9_ephyra_ssa_opt_diff',
  ['ssa_opt_diff_abi.cpp'] + dxmt9_ephyra_shader_msl_srcs,
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  cpp_args: coverage_args,
  link_args: ['-fprofile-instr-generate'],
  install: false,
)
alias_target('dxmt9-ephyra-ssa-opt-diff', ssa_opt_diff)
ssa_opt_diff_smoke_source = configure_file(
  input: 'ssa_opt_diff_abi.h',
  output: 'ssa_opt_diff_smoke.c',
  copy: true,
)
ssa_opt_diff_smoke = executable(
  'dxmt9-ephyra-ssa-opt-diff-smoke',
  ssa_opt_diff_smoke_source,
  c_args: ['-DDXMT9_EPHYRA_SMOKE_MAIN'],
  link_with: ssa_opt_diff,
  install: false,
)
test('dxmt9-ephyra-ssa-opt-diff-smoke', ssa_opt_diff_smoke, suite: ['ephyra', 'cpu'])

shader_air_ffp = shared_library(
  'dxmt9_ephyra_shader_air_ffp',
  ['shader_air_ffp_abi.cpp'],
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_d3d9_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  cpp_args: coverage_args,
  link_args: ['-fprofile-instr-generate'],
  install: false,
)
alias_target('dxmt9-ephyra-shader-air-ffp', shader_air_ffp)
shader_air_ffp_smoke_source = configure_file(
  input: 'shader_air_ffp_abi.h',
  output: 'shader_air_ffp_smoke.c',
  copy: true,
)
shader_air_ffp_smoke = executable(
  'dxmt9-ephyra-shader-air-ffp-smoke',
  shader_air_ffp_smoke_source,
  c_args: ['-DDXMT9_EPHYRA_SMOKE_MAIN'],
  link_with: shader_air_ffp,
  install: false,
)
test('dxmt9-ephyra-shader-air-ffp-smoke', shader_air_ffp_smoke, suite: ['ephyra', 'cpu'])

format_swvp_pipeline = shared_library(
  'dxmt9_ephyra_format_swvp_pipeline',
  ['format_swvp_pipeline_abi.cpp'],
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  cpp_args: coverage_args,
  link_args: ['-fprofile-instr-generate'],
  install: false,
)
alias_target('dxmt9-ephyra-format-swvp-pipeline', format_swvp_pipeline)
format_swvp_pipeline_smoke_source = configure_file(
  input: 'format_swvp_pipeline_abi.h',
  output: 'format_swvp_pipeline_smoke.c',
  copy: true,
)
format_swvp_pipeline_smoke = executable(
  'dxmt9-ephyra-format-swvp-pipeline-smoke',
  format_swvp_pipeline_smoke_source,
  c_args: ['-DDXMT9_EPHYRA_SMOKE_MAIN'],
  link_with: format_swvp_pipeline,
  install: false,
)
test('dxmt9-ephyra-format-swvp-pipeline-smoke', format_swvp_pipeline_smoke, suite: ['ephyra', 'cpu'])

com_slots_lease = shared_library(
  'dxmt9_ephyra_com_slots_lease',
  ['com_slots_lease_abi.cpp'],
  include_directories: [
    dxmt9_inc,
    dxmt9_runtime_root_inc,
    dxmt9_d3d9_root_inc,
    dxmt9_util_internal_inc,
  ],
  dependencies: [dxmt9_util_dep],
  cpp_args: coverage_args,
  link_args: ['-fprofile-instr-generate'],
  install: false,
)
alias_target('dxmt9-ephyra-com-slots-lease', com_slots_lease)
com_slots_lease_smoke_source = configure_file(
  input: 'com_slots_lease_abi.h',
  output: 'com_slots_lease_smoke.c',
  copy: true,
)
com_slots_lease_smoke = executable(
  'dxmt9-ephyra-com-slots-lease-smoke',
  com_slots_lease_smoke_source,
  c_args: ['-DDXMT9_EPHYRA_SMOKE_MAIN'],
  link_with: com_slots_lease,
  install: false,
)
test('dxmt9-ephyra-com-slots-lease-smoke', com_slots_lease_smoke, suite: ['ephyra', 'cpu'])

tbdr_chunk_certified = shared_library(
  'dxmt9_ephyra_tbdr_chunk_certified',
  ['tbdr_chunk_certified_abi.cpp'],
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  cpp_args: coverage_args,
  link_args: ['-fprofile-instr-generate'],
  install: false,
)
alias_target('dxmt9-ephyra-tbdr-chunk-certified', tbdr_chunk_certified)
tbdr_chunk_certified_smoke_source = configure_file(
  input: 'tbdr_chunk_certified_abi.h',
  output: 'tbdr_chunk_certified_smoke.c',
  copy: true,
)
tbdr_chunk_certified_smoke = executable(
  'dxmt9-ephyra-tbdr-chunk-certified-smoke',
  tbdr_chunk_certified_smoke_source,
  c_args: ['-DDXMT9_EPHYRA_SMOKE_MAIN'],
  link_with: tbdr_chunk_certified,
  install: false,
)
test('dxmt9-ephyra-tbdr-chunk-certified-smoke', tbdr_chunk_certified_smoke,
     env: ['DXMT9_TBDR_VALIDATOR_BIN=' + join_paths(meson.project_source_root(),
                                                   'formal/lean/.lake/build/bin/dxmt9-tbdr-validator')],
     suite: ['ephyra', 'cpu'])

d3d8_shim = shared_library(
  'dxmt9_ephyra_d3d8_shim',
  ['d3d8_shim_abi.cpp'],
  include_directories: [dxmt9_inc, dxmt9_d3d8_inc],
  cpp_args: coverage_args,
  link_args: ['-fprofile-instr-generate'],
  install: false,
)
alias_target('dxmt9-ephyra-d3d8-shim', d3d8_shim)
d3d8_shim_smoke_source = configure_file(
  input: 'd3d8_shim_abi.h',
  output: 'd3d8_shim_smoke.c',
  copy: true,
)
d3d8_shim_smoke = executable(
  'dxmt9-ephyra-d3d8-shim-smoke',
  d3d8_shim_smoke_source,
  c_args: ['-DDXMT9_EPHYRA_SMOKE_MAIN'],
  link_with: d3d8_shim,
  install: false,
)
test('dxmt9-ephyra-d3d8-shim-smoke', d3d8_shim_smoke, suite: ['ephyra', 'cpu'])

fp16_pp_certified = shared_library(
  'dxmt9_ephyra_fp16_pp_certified',
  ['fp16_pp_certified_abi.cpp'],
  include_directories: [dxmt9_inc, dxmt9_runtime_root_inc, dxmt9_d3d9_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  cpp_args: coverage_args,
  link_args: ['-fprofile-instr-generate'],
  install: false,
)
alias_target('dxmt9-ephyra-fp16-pp-certified', fp16_pp_certified)
fp16_pp_certified_smoke_source = configure_file(
  input: 'fp16_pp_certified_abi.h',
  output: 'fp16_pp_certified_smoke.c',
  copy: true,
)
fp16_pp_certified_smoke = executable(
  'dxmt9-ephyra-fp16-pp-certified-smoke',
  fp16_pp_certified_smoke_source,
  c_args: ['-DDXMT9_EPHYRA_SMOKE_MAIN'],
  link_with: fp16_pp_certified,
  install: false,
)
test('dxmt9-ephyra-fp16-pp-certified-smoke', fp16_pp_certified_smoke,
     env: [
       'DXMT9_CERTIFY_MSL_VALIDATOR=' + join_paths(meson.project_source_root(),
                                                   'formal/lean/.lake/build/bin/dxmt9-shader-msl-validator'),
       'DXMT9_CERTIFY_AIR_VALIDATOR=' + join_paths(meson.project_source_root(),
                                                   'formal/lean/.lake/build/bin/dxmt9-shader-air-validator'),
     ],
     suite: ['ephyra', 'cpu'])

test('dxmt9-ephyra-temporal-hunt', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_temporal_hunt.py'),
            '--native', query_lifecycle, queue_mipmap_tracing, resource_lifetime_reclaim,
            present_wsi_tokens, buffer_rename_ring, pass_store_elision, direct_binding_shadow,
            d3d8_shim],
     suite: ['ephyra', 'cpu'])
