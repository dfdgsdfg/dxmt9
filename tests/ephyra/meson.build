# Entire subtree is opt-in; neither Cargo nor Rust is discovered by Meson.
coverage_args = ['-fprofile-instr-generate', '-fcoverage-mapping']
if not meson.get_compiler('cpp').has_multi_arguments(coverage_args)
  error('dxmt9_ephyra requires Clang LLVM source-based coverage support')
endif
v2_validator = shared_library(
  'dxmt9_ephyra_v2_validator',
  ['v2_validator_abi.cpp', '../../src/d3d9/device_c_chunk_validate.cpp'],
  include_directories: [dxmt9_inc, include_directories('../../src/d3d9')],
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
