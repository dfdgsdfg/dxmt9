dxmt9_test_link_args = []
dxmt9_native_test_env = environment()
# Golden regeneration must never happen inside a test run: update mode
# asserts nothing. Pinning this off means a leaked shell/CI variable cannot
# silently re-baseline pe_producer_differential_spec's certification.
dxmt9_native_test_env.set('DXMT9_UPDATE_PE_PRODUCER_GOLDEN', '0')
dxmt9_native_test_env_vars = ['DXMT9_UPDATE_PE_PRODUCER_GOLDEN=0']
# Isolate native test binaries from the user's shared shader archive cache
# (`~/Library/Caches/dxmt9/`) so `meson test` never overwrites or compacts
# production game shader archives with small test pipelines.
dxmt9_native_test_env.set('DXMT9_PREWARM', 'disabled')
dxmt9_native_test_env_vars += 'DXMT9_PREWARM=disabled'
# Disable automatic flight-record dumps in native tests so negative controls
# never pollute ~/Library/Logs/dxmt9/.
dxmt9_native_test_env.set('DXMT9_FLIGHT', '0')
dxmt9_native_test_env_vars += 'DXMT9_FLIGHT=0'
# TSan halt-on-error: without this, a race caught under -Db_sanitize=thread
# prints a report to stderr but the test binary still exits 0, so `meson test`
# reports OK. TSAN_OPTIONS is inert on a non-TSan build, so this is safe to set
# unconditionally for every configuration. (No pre-existing ASan/UBSan/MSan
# halt-on-error block was found in this file to mirror at HEAD; this is net-new,
# tracked by the "C++ memory-order harness" row in
# specs/backend/producer-concurrency/gap.md.)
dxmt9_native_test_env.set('TSAN_OPTIONS', 'halt_on_error=1:abort_on_error=1')
dxmt9_native_test_env_vars += 'TSAN_OPTIONS=halt_on_error=1:abort_on_error=1'
dxmt9_native_test_env.set('UBSAN_OPTIONS',
                          'halt_on_error=1:abort_on_error=1:print_stacktrace=1')
dxmt9_native_test_env_vars += 'UBSAN_OPTIONS=halt_on_error=1:abort_on_error=1:print_stacktrace=1'
if host_machine.system() == 'darwin'
  dxmt9_test_link_args += meson.get_compiler('cpp').get_supported_link_arguments([
    '-Wl,-no_warn_duplicate_libraries',
  ])
  dxmt9_wine_unix_runtime_subdir = host_machine.cpu_family() == 'x86_64' ? 'x86_64-unix' : host_machine.cpu_family() + '-unix'
  dxmt9_c_args = get_option('c_args')
  if dxmt9_c_args.length() >= 2
    foreach i : range(dxmt9_c_args.length() - 1)
      if dxmt9_c_args[i] == '-arch'
        dxmt9_arch_name = dxmt9_c_args[i + 1]
        if dxmt9_arch_name == 'x86_64'
          dxmt9_wine_unix_runtime_subdir = 'x86_64-unix'
        elif dxmt9_arch_name == 'arm64'
          dxmt9_wine_unix_runtime_subdir = 'aarch64-unix'
        endif
      endif
    endforeach
  endif
  dxmt9_wine_install_path = get_option('wine_install_path')
  if dxmt9_wine_install_path != ''
    if not dxmt9_wine_install_path.startswith('/')
      dxmt9_wine_install_path = join_paths(meson.project_source_root(), dxmt9_wine_install_path)
    endif
    dxmt9_wine_unix_runtime_path = join_paths(dxmt9_wine_install_path, 'lib/wine', dxmt9_wine_unix_runtime_subdir)
    dxmt9_native_test_env.prepend(
      'DYLD_LIBRARY_PATH',
      dxmt9_wine_unix_runtime_path,
      separator: ':')
    dxmt9_native_test_env_vars += 'DYLD_LIBRARY_PATH=' + dxmt9_wine_unix_runtime_path
  endif
endif

bash = find_program('bash', required: true)

dxmt9_native_test_support_inc = include_directories('native/support')
dxmt9_verification_fuzz_inc = include_directories('verification/fuzz')
dxmt9_ssa_opt_diff_abi_src = files('verification/fuzz/ssa_opt_diff_abi.cpp')
dxmt9_native_test_support_lib = static_library(
  'dxmt9_native_test_support',
  files(
    'native/support/com.cpp',
    'native/support/core_factory_test.cpp',
    'native/support/core_ffp_keys.cpp',
    'native/support/core_state.cpp',
    'native/support/core_state_test.cpp',
    'native/support/dxmt9_perf_counters_test.cpp',
    'native/support/dxmt9_shader_test_helpers.cpp',
  ),
  include_directories: [
    dxmt9_inc,
    dxmt9_native_test_support_inc,
    dxmt9_d3d9_root_inc,
    dxmt9_d3d9_wire_inc,
    dxmt9_runtime_root_inc,
  ],
  dependencies: [dxmt9_util_dep, dxmt9_trace_dep],
  install: false,
)
dxmt9_dep = declare_dependency(
  link_with: dxmt9_native_test_support_lib,
  include_directories: [dxmt9_native_test_support_inc],
  dependencies: [dxmt9_dep],
)

smoke = executable(
  'dxmt9-smoke',
  'native/smoke/smoke.cpp',
  include_directories: dxmt9_inc,
  dependencies: dxmt9_dep,
  link_args: dxmt9_test_link_args,
)

test('dxmt9-smoke', smoke, suite: ['smoke', 'cpu'])

dxmt9_tests_conformance_d3d9_inc = include_directories('conformance/d3d9')
dxmt9_native_pe_test_inc = include_directories('native/pe')

subdir('native/pe')
subdir('native/bridge')
subdir('native/core')
subdir('native/shader')
subdir('native/resources')
subdir('native/pipeline')
subdir('native/present')
subdir('native/metal')
subdir('native/observability')
subdir('verification')
subdir('scripts')

if meson.get_compiler('cpp').get_id() == 'clang' and get_option('dxmt9_werror')
  test('dxmt9-clang-contracts', python3,
       args: [join_paths(meson.project_source_root(), 'tests/scripts/test_clang_contracts.py'),
              meson.project_build_root()],
       suite: ['scripts', 'audits'], timeout: 60)
endif

shader_runner = executable(
  'shader_runner_dxmt9',
  'shader_runner/shader_runner_dxmt9.cpp',
  include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc, dxmt9_runtime_root_inc],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

if host_machine.system() == 'darwin'
  shader_corpus_root = join_paths(meson.project_source_root(), 'tests/shader_runner/corpus')
  shader_manifest = join_paths(shader_corpus_root, 'MANIFEST.toml')
  # shader_runner_dxmt9 accepts individual .shader_test files; shard the
  # manifest so Meson applies timeout per case instead of to the full corpus.
  shader_corpus_tool = join_paths(meson.project_source_root(), 'scripts/tools/shader_corpus_tool.py')
  shader_corpus_files = run_command(
    python3,
    shader_corpus_tool,
    'list-files',
    '--manifest',
    shader_manifest,
    '--status',
    'passing',
    check: true,
  ).stdout().strip().split('\n')

  shader_corpus_direct_wire_env = environment(dxmt9_native_test_env_vars)
  shader_corpus_direct_wire_files = [
    'arithmetic/add.shader_test',
    'arithmetic/dxmt9_ps30_arithmetic_readback.shader_test',
    'texture/dxmt9_ffp_pixel_texture_readback.shader_test',
  ]

  foreach shader_corpus_file : shader_corpus_files
    if shader_corpus_file == ''
      continue
    endif
    if shader_corpus_file.startswith('direct_wire/') or shader_corpus_file in shader_corpus_direct_wire_files
      test('dxmt9-shader-corpus-direct-wire-' + shader_corpus_file.replace('/', '-').replace('.shader_test', ''),
           shader_runner,
           args: [join_paths(shader_corpus_root, shader_corpus_file)],
           env: shader_corpus_direct_wire_env,
           is_parallel: false,
           suite: ['shader-corpus-direct-wire', 'gpu'],
           timeout: 60)
    endif
  endforeach

  test('dxmt9-shader-corpus-air-diff',
       shader_runner,
       args: [
         '--diff-air-manifest', shader_manifest,
         '--certify-d3dbc', join_paths(meson.project_source_root(),
                                       'formal/lean/.lake/build/bin/dxmt9-shader-d3dbc-validator'),
         '--certify-air', join_paths(meson.project_source_root(),
                                     'formal/lean/.lake/build/bin/dxmt9-shader-air-validator'),
         '--certify-msl', join_paths(meson.project_source_root(),
                                     'formal/lean/.lake/build/bin/dxmt9-shader-msl-validator'),
       ],
       env: shader_corpus_direct_wire_env,
       is_parallel: false,
       suite: ['shader', 'shader-corpus', 'gpu'],
       timeout: 180)


endif
