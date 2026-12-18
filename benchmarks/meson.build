dxmt9_benchmarks_inc = include_directories('.')

# Compile production validation directly, never reuse an instrumented test library.
bench_flags = ' '.join(get_option('cpp_args') + get_option('cpp_link_args'))
if get_option('b_sanitize') != 'none' or get_option('b_coverage') or get_option('b_pgo') != 'off' or bench_flags.contains('sanitize') or bench_flags.contains('coverage') or bench_flags.contains('profile')
  message('dxmt9-bench unavailable: use a clean, uninstrumented build directory')
else
  executable('dxmt9-bench',
    ['dxmt9_bench.cpp', 'seed_loader.cpp'] +
    dxmt9_chunk_validate_src +
    dxmt9_direct_metal_encoder_core_src +
    dxmt9_direct_encode_state_src +
    dxmt9_direct_wire_storage_src +
    dxmt9_util_log_srcs,
    include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc, dxmt9_runtime_root_inc, dxmt9_util_internal_inc],
    cpp_args: ['-O3', '-DNDEBUG', '-DDXMT9_BENCH_SOURCE_ROOT="' + meson.project_source_root() + '"'],
    override_options: ['buildtype=release', 'optimization=3', 'debug=false',
                      'b_ndebug=true', 'b_sanitize=none', 'b_coverage=false', 'b_lto=false'],
    build_by_default: false)

  if host_machine.system() == 'darwin'
    executable('dxmt9-bench-gpu',
      ['dxmt9_bench_gpu.mm', 'seed_loader.cpp'],
      include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc, dxmt9_runtime_root_inc],
      dependencies: [
        dxmt9_dep,
        dxmt9_frontend_dep,
        dxmt9_winemetal_dep,
        dependency('appleframeworks', modules: ['Foundation', 'Metal']),
      ],
      link_args: dxmt9_native_link_args,
      cpp_args: ['-O3', '-DNDEBUG', '-DDXMT9_BENCH_SOURCE_ROOT="' + meson.project_source_root() + '"'],
      objcpp_args: ['-O3', '-DNDEBUG', '-DDXMT9_BENCH_SOURCE_ROOT="' + meson.project_source_root() + '"'],
      override_options: ['buildtype=release', 'optimization=3', 'debug=false',
                        'b_ndebug=true', 'b_sanitize=none', 'b_coverage=false', 'b_lto=false'],
      build_by_default: false)
  endif
endif
