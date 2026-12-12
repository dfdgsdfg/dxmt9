# Entire subtree is opt-in; neither Cargo nor Rust is discovered by Meson.
coverage_args = ['-fprofile-instr-generate', '-fcoverage-mapping']
if not meson.get_compiler('cpp').has_multi_arguments(coverage_args)
  error('dxmt9_ephyra requires Clang LLVM source-based coverage support')
endif
v2_validator = shared_library(
  'dxmt9_ephyra_v2_validator',
  ['v2_validator_abi.cpp', '../../src/d3d9/provider/device_c_chunk_validate.cpp'],
  include_directories: [dxmt9_inc, dxmt9_d3d9_internal_inc],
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
test('dxmt9-ephyra-v2-validator-smoke', v2_smoke)

direct_state = shared_library(
  'dxmt9_ephyra_direct_state',
  ['direct_state_abi.cpp', '../../src/dxmt9/metal/dxmt9_direct_encode_state.cpp'],
  include_directories: [dxmt9_inc],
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
test('dxmt9-ephyra-direct-state-smoke', direct_smoke)

direct_encoder = shared_library(
  'dxmt9_ephyra_direct_encoder',
  ['direct_encoder_abi.cpp', '../../src/dxmt9/metal/dxmt9_direct_metal_encoder_core.cpp',
   '../../src/dxmt9/metal/dxmt9_direct_encode_state.cpp', '../../src/dxmt9/metal/dxmt9_direct_wire_storage.cpp'],
  include_directories: [dxmt9_inc],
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
test('dxmt9-ephyra-direct-encoder-smoke', encoder_smoke)

direct_binding_shadow = shared_library(
  'dxmt9_ephyra_direct_binding_shadow',
  ['direct_binding_shadow_abi.cpp'],
  include_directories: [dxmt9_inc],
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
test('dxmt9-ephyra-direct-binding-shadow-smoke', shadow_smoke)

buffer_rename_ring = shared_library(
  'dxmt9_ephyra_buffer_rename_ring',
  ['buffer_rename_ring_abi.cpp'],
  include_directories: [dxmt9_inc],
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
test('dxmt9-ephyra-buffer-rename-ring-smoke', rename_smoke)

pass_store_elision = shared_library(
  'dxmt9_ephyra_pass_store_elision',
  ['pass_store_elision_abi.cpp', '../../src/dxmt9/metal/dxmt9_direct_encode_state.cpp',
   '../../src/dxmt9/metal/dxmt9_direct_wire_storage.cpp'],
  include_directories: [dxmt9_inc],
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
test('dxmt9-ephyra-pass-store-elision-smoke', elision_smoke)

pe_recorder_stateblock = shared_library(
  'dxmt9_ephyra_pe_recorder_stateblock',
  ['pe_recorder_stateblock_abi.cpp'],
  include_directories: [
    dxmt9_inc,
    include_directories('../../src'),
    dxmt9_d3d9_internal_inc,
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
test('dxmt9-ephyra-pe-recorder-stateblock-smoke', pe_sb_smoke)

query_lifecycle = shared_library(
  'dxmt9_ephyra_query_lifecycle',
  ['query_lifecycle_abi.cpp'],
  include_directories: [dxmt9_inc],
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
test('dxmt9-ephyra-query-lifecycle-smoke', query_smoke)

d3dbc_msl_lowering = shared_library(
  'dxmt9_ephyra_d3dbc_msl_lowering',
  [
    'd3dbc_msl_lowering_abi.cpp',
    '../../src/dxmt9/shader/dxmt9_draw_shader.cpp',
    '../../src/dxmt9/shader/dxmt9_ffp_shaders.cpp',
    '../../src/dxmt9/shader/dxmt9_shader_decoder.cpp',
    '../../src/dxmt9/shader/dxmt9_shader_request.cpp',
    '../../src/dxmt9/shader/dxmt9_shader_runtime_abi.cpp',
    '../../src/dxmt9/shader/dxmt9_shader_runtime_msl.cpp',
    '../../src/dxmt9/shader/dxmt9_shader_sources.cpp',
    '../../src/dxmt9/shader/dxmt9_shader_ssa_ir.cpp',
    '../../src/dxmt9/shader/dxmt9_shader_translator.cpp',
  ],
  include_directories: [dxmt9_inc, dxmt9_runtime_internal_inc],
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
test('dxmt9-ephyra-d3dbc-msl-lowering-smoke', d3dbc_smoke)

resource_lifetime_reclaim = shared_library(
  'dxmt9_ephyra_resource_lifetime_reclaim',
  ['resource_lifetime_reclaim_abi.cpp'],
  include_directories: [
    dxmt9_inc,
    dxmt9_runtime_internal_inc,
    dxmt9_d3d9_internal_inc,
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
test('dxmt9-ephyra-resource-lifetime-reclaim-smoke', rl_smoke)

segmented_transport_registry = shared_library(
  'dxmt9_ephyra_segmented_transport_registry',
  [
    'segmented_transport_registry_abi.cpp',
    '../../src/d3d9/provider/device_c_chunk_registry.cpp',
    '../../src/d3d9/provider/device_c_chunk_validate.cpp',
  ],
  include_directories: [
    dxmt9_inc,
    include_directories('../../src'),
    dxmt9_d3d9_internal_inc,
    dxmt9_runtime_internal_inc,
  ],
  dependencies: [dxmt9_util_dep],
  cpp_args: coverage_args,
  link_args: ['-fprofile-instr-generate'],
  install: false,
)
alias_target('dxmt9-ephyra-segmented-transport-registry', segmented_transport_registry)
str_smoke_source = configure_file(
  input: 'segmented_transport_registry_abi.h',
  output: 'segmented_transport_registry_smoke.c',
  copy: true,
)
str_smoke = executable(
  'dxmt9-ephyra-segmented-transport-registry-smoke',
  str_smoke_source,
  c_args: ['-DDXMT9_EPHYRA_SMOKE_MAIN'],
  link_with: segmented_transport_registry,
  install: false,
)
test('dxmt9-ephyra-segmented-transport-registry-smoke', str_smoke)

present_wsi_tokens = shared_library(
  'dxmt9_ephyra_present_wsi_tokens',
  ['present_wsi_tokens_abi.cpp'],
  include_directories: [dxmt9_inc, dxmt9_runtime_internal_inc],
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
test('dxmt9-ephyra-present-wsi-tokens-smoke', pwt_smoke)

queue_mipmap_tracing = shared_library(
  'dxmt9_ephyra_queue_mipmap_tracing',
  [
    'queue_mipmap_tracing_abi.cpp',
    '../../src/dxmt9/metal/dxmt9_direct_encode_queue.cpp',
    '../../src/dxmt9/metal/dxmt9_direct_wire_storage.cpp',
  ],
  include_directories: [
    dxmt9_inc,
    dxmt9_runtime_internal_inc,
    dxmt9_d3d9_internal_inc,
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
test('dxmt9-ephyra-queue-mipmap-tracing-smoke', qmt_smoke)
