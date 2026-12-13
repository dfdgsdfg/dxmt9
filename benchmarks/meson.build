# Compile production validation directly, never reuse an instrumented test library.
bench_flags = ' '.join(get_option('cpp_args') + get_option('cpp_link_args'))
if get_option('b_sanitize') != 'none' or get_option('b_coverage') or get_option('b_pgo') != 'off' or bench_flags.contains('sanitize') or bench_flags.contains('coverage') or bench_flags.contains('profile')
  message('dxmt9-bench unavailable: use a clean, uninstrumented build directory')
else
  executable('dxmt9-bench',
    ['dxmt9_bench.cpp', 'seed_loader.cpp', '../src/d3d9/provider/device_c_chunk_validate.cpp',
     '../src/dxmt9/metal/dxmt9_direct_metal_encoder_core.cpp',
     '../src/dxmt9/metal/dxmt9_direct_encode_state.cpp',
     '../src/dxmt9/metal/dxmt9_direct_wire_storage.cpp',
     '../src/util/log/log.cpp',
     '../src/util/util_string.cpp'],
    include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc, dxmt9_d3d9_wire_inc, dxmt9_runtime_root_inc, dxmt9_util_internal_inc, include_directories('../tests/native/backend')],
    cpp_args: ['-O3', '-DNDEBUG', '-DDXMT9_BENCH_SOURCE_ROOT="' + meson.project_source_root() + '"'],
    override_options: ['buildtype=release', 'optimization=3', 'debug=false',
                      'b_ndebug=true', 'b_sanitize=none', 'b_coverage=false', 'b_lto=false'],
    build_by_default: false)
endif
