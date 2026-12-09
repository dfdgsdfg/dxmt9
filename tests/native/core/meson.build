# Core device, FFP, format, shader translator, draw-state, and DOD specs.

query_poll_snapshot_spec = executable(
  'dxmt9-query-poll-snapshot-spec', 'query_poll_snapshot_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-query-poll-snapshot-spec', query_poll_snapshot_spec,
     env: dxmt9_native_test_env_vars + ['DXMT_DEBUG_DISABLE_SHADER_ARCHIVE=1'])

uniform_dependencies_spec = executable(
  'dxmt9-uniform-dependencies-spec',
  'uniform_dependencies_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-uniform-dependencies-spec', uniform_dependencies_spec,
     env: dxmt9_native_test_env)

# R-CORE-REC-7.42–7.43/7.46: production constant writers, interval clear and
# flush dispatch refine the six-family reference without Wine or a GPU.
pe_const_flush_spec = executable(
  'dxmt9-pe-const-flush-spec',
  'pe_const_flush_spec.cpp',
  dependencies: dxmt9_util_dep,
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src'),
    include_directories('../../../src/d3d9'),
  ],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-const-flush-spec', pe_const_flush_spec,
     env: dxmt9_native_test_env)

core_device_lifecycle_spec = executable(
  'dxmt9-core-device-lifecycle-spec',
  'core_device_lifecycle_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep, dxmt9_winemetal_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-core-device-lifecycle-spec', core_device_lifecycle_spec,
     env: dxmt9_native_test_env_vars + ['DXMT_DEBUG_DISABLE_SHADER_ARCHIVE=1'])

core_device_com_spec = executable(
  'dxmt9-core-device-com-spec',
  'core_device_com_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-core-device-com-spec', core_device_com_spec,
     env: dxmt9_native_test_env_vars + ['DXMT_DEBUG_DISABLE_SHADER_ARCHIVE=1'])

# R-237.5 (present-pacing-bridge-crossing-decomposition.237): Buffer::unlock
# DISCARD-range routing behind DXMT9_DISCARD_RANGE_UPLOAD. The resolver in
# src/d3d9/core_buffer.cpp caches on first use, so the off/on states are two
# separate test() runs of the same executable (dxmt9-replay-byte-identity-
# {off,on}-spec precedent in tests/native/backend/meson.build).
discard_range_upload_spec = executable(
  'dxmt9-discard-range-upload-spec',
  'discard_range_upload_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-discard-range-upload-off-spec', discard_range_upload_spec,
     env: dxmt9_native_test_env_vars + [
       'DXMT_DEBUG_DISABLE_SHADER_ARCHIVE=1',
       'DXMT9_DISCARD_RANGE_UPLOAD=0',
     ])
test('dxmt9-discard-range-upload-on-spec', discard_range_upload_spec,
     env: dxmt9_native_test_env_vars + [
       'DXMT_DEBUG_DISABLE_SHADER_ARCHIVE=1',
       'DXMT9_DISCARD_RANGE_UPLOAD=1',
     ])

# Device-free pin on the shared D3D9 private-data store
# (dxmt9::util::ComPrivateData) used by every IDirect3DResource9 /
# IDirect3DVolume9 PE wrapper. Covers R-CORE-4.10: byte-blob
# set/overwrite/MOREDATA/NOTFOUND/null-size-query and D3DSPD_IUNKNOWN
# AddRef-on-set/get, Release-on-overwrite/free/destroy, and
# invalid-size rejection. Behavioral oracle: Wine test_private_data
# (mirrored in tests/conformance/d3d9/d3d9_conformance_resource.c).
core_private_data_spec = executable(
  'dxmt9-core-private-data-spec',
  'core_private_data_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-core-private-data-spec', core_private_data_spec,
     env: dxmt9_native_test_env_vars + ['DXMT_DEBUG_DISABLE_SHADER_ARCHIVE=1'])

core_device_coverage_spec = executable(
  'dxmt9-core-device-coverage-spec',
  'core_device_coverage_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-core-device-coverage-spec', core_device_coverage_spec,
     env: dxmt9_native_test_env_vars + ['DXMT_DEBUG_DISABLE_SHADER_ARCHIVE=1'])

# Factory HRESULT / enum validation parity. Locks the shared
# dxmt9::com / core::Factory validation contract behind the PE-side
# IDirect3D9 / IDirect3D9Ex wrapper (src/d3d9/d3d9_pe_factory.cpp):
# CheckDeviceType adapter/availability, CheckDeviceMultiSampleType NONE
# quality level + unsupported sample-count rejection, and Ex
# adapter-ordinal validation (EnumAdapterModesEx /
# GetAdapterDisplayModeEx / GetAdapterLUID / CreateDeviceEx mode
# relation). Wine oracle lives in the PE conformance functions in
# tests/conformance/d3d9 (read, not modified).
core_factory_validation_spec = executable(
  'dxmt9-core-factory-validation-spec',
  'core_factory_validation_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-core-factory-validation-spec', core_factory_validation_spec,
     env: dxmt9_native_test_env_vars + ['DXMT_DEBUG_DISABLE_SHADER_ARCHIVE=1'])

core_ffp_state_key_spec = executable(
  'dxmt9-core-ffp-state-key-spec',
  'core_ffp_state_key_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-core-ffp-state-key-spec', core_ffp_state_key_spec,
     env: dxmt9_native_test_env_vars + ['DXMT_DEBUG_DISABLE_SHADER_ARCHIVE=1'])

core_format_caps_spec = executable(
  'dxmt9-core-format-caps-spec',
  'core_format_caps_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-core-format-caps-spec', core_format_caps_spec,
     env: dxmt9_native_test_env_vars + ['DXMT_DEBUG_DISABLE_SHADER_ARCHIVE=1'])

core_shader_translator_spec = executable(
  'dxmt9-core-shader-translator-spec',
  'core_shader_translator_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-core-shader-translator-spec', core_shader_translator_spec,
     env: dxmt9_native_test_env_vars + ['DXMT_DEBUG_DISABLE_SHADER_ARCHIVE=1'])
test('dxmt9-core-shader-translator-spec-pixel-vflip-contract', core_shader_translator_spec,
     env: dxmt9_native_test_env_vars + ['DXMT9_CORE_SPEC_SOURCE_CONTRACT_ONLY=1', 'DXMT_DEBUG_FORCE_PIXEL_V_FLIP=1'])
test('dxmt9-core-shader-translator-spec-vertex-yflip-contract', core_shader_translator_spec,
     env: dxmt9_native_test_env_vars + ['DXMT9_CORE_SPEC_SOURCE_CONTRACT_ONLY=1', 'DXMT_DEBUG_FLIP_VERTEX_Y=1'])

# Byte-equal determinism + sensitivity regression guard for the MSL
# source generators (translator + FFP + dispatch wrapper). Pairs with
# the FFP variant-key determinism spec
# (tests/native/backend/ffp_key_determinism_spec.cpp), which covers
# state -> key, by covering key -> source. Pure source-level value
# comparison; no Metal device, no env-var dependencies.
shader_source_determinism_spec = executable(
  'dxmt9-shader-source-determinism-spec',
  'shader_source_determinism_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-shader-source-determinism-spec', shader_source_determinism_spec,
     env: dxmt9_native_test_env_vars + ['DXMT_DEBUG_DISABLE_SHADER_ARCHIVE=1'])

# Decoder safe-rejection spec — defense-in-depth on malformed D3DBC
# bytecode input (truncated / unsupported version / OOB register /
# missing END / invalid opcode). DXMT_PERF_COUNTERS=1 is required so
# the count*() helpers are not no-ops during the snapshot deltas.
shader_bytecode_validation_spec = executable(
  'dxmt9-shader-bytecode-validation-spec',
  'shader_bytecode_validation_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-shader-bytecode-validation-spec', shader_bytecode_validation_spec,
     env: dxmt9_native_test_env_vars + ['DXMT_DEBUG_DISABLE_SHADER_ARCHIVE=1', 'DXMT_PERF_COUNTERS=1'])

state_draw_transform_spec = executable(
  'dxmt9-state-draw-transform-spec',
  'state_draw_transform_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-state-draw-transform-spec', state_draw_transform_spec,
     env: dxmt9_native_test_env_vars)

test('dxmt9-uniform-hash-observer-spec', python3,
     args: [files('uniform_hash_observer_spec.py'), state_draw_transform_spec],
     env: dxmt9_native_test_env_vars, timeout: 180)

draw_uniforms_layout_spec = executable(
  'dxmt9-draw-uniforms-layout-spec',
  'draw_uniforms_layout_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-draw-uniforms-layout-spec', draw_uniforms_layout_spec,
     env: dxmt9_native_test_env_vars)

draw_uniforms_dirty_spec = executable(
  'dxmt9-draw-uniforms-dirty-spec',
  'draw_uniforms_dirty_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-draw-uniforms-dirty-spec', draw_uniforms_dirty_spec,
     env: dxmt9_native_test_env_vars)

dod_state_format_spec = executable(
  'dxmt9-dod-state-format-spec',
  'dod_state_format_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-dod-state-format-spec', dod_state_format_spec,
     env: dxmt9_native_test_env_vars)

resource_format_boundary_spec = executable(
  'dxmt9-resource-format-boundary-spec',
  'resource_format_boundary_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-resource-format-boundary-spec', resource_format_boundary_spec,
     env: dxmt9_native_test_env_vars + ['DXMT_DEBUG_DISABLE_SHADER_ARCHIVE=1'])

# G2-D unknown-disposition audit follow-up: regression guard for the
# IDirect3DBaseTexture9::GenerateMipSubLevels promotion across Texture,
# CubeTexture, and VolumeTexture (PE wrappers in
# src/d3d9/d3d9_pe_device_child_surface.cpp). Exercises the C ABI
# (dxmt9c_texture_generate_mip_sublevels) and the AUTOGENMIPMAP usage
# round-trip the PE-side gate depends on.
core_d3d9_generate_mipmaps_spec = executable(
  'dxmt9-core-d3d9-generate-mipmaps-spec',
  'core_d3d9_generate_mipmaps_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-core-d3d9-generate-mipmaps-spec', core_d3d9_generate_mipmaps_spec,
     env: dxmt9_native_test_env_vars + ['DXMT_DEBUG_DISABLE_SHADER_ARCHIVE=1'])

core_stateblock_restore_spec = executable(
  'dxmt9-core-stateblock-restore-spec',
  'core_stateblock_restore_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-core-stateblock-restore-spec', core_stateblock_restore_spec,
     env: dxmt9_native_test_env_vars + ['DXMT_DEBUG_DISABLE_SHADER_ARCHIVE=1'])

# Wine D3D9 behavioral oracle: test_miptree_layout. Pure value-level
# pin on the NPOT mip-chain dimension / pitch / byte-size contract for
# A8R8G8B8 and DXT1 textures; mirrors the observable lock-rect layout
# without touching a device.
core_d3d9_miptree_layout_spec = executable(
  'dxmt9-core-d3d9-miptree-layout-spec',
  'core_d3d9_miptree_layout_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

# IDirect3DDevice9::Set/GetGammaRamp PE-side shadow round-trip (G2-B
# track, Option B). Mirrors the D3DGAMMARAMP-shaped
# { WORD red[256]; WORD green[256]; WORD blue[256]; } byte layout at
# value level so we do not need to instantiate D3D9DeviceImpl
# (Windows-only build).
core_d3d9_gamma_ramp_spec = executable(
  'dxmt9-core-d3d9-gamma-ramp-spec',
  'core_d3d9_gamma_ramp_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-core-d3d9-miptree-layout-spec', core_d3d9_miptree_layout_spec,
     env: dxmt9_native_test_env_vars + ['DXMT_DEBUG_DISABLE_SHADER_ARCHIVE=1'])

test('dxmt9-core-d3d9-gamma-ramp-spec', core_d3d9_gamma_ramp_spec,
     env: dxmt9_native_test_env_vars + ['DXMT_DEBUG_DISABLE_SHADER_ARCHIVE=1'])

# Wine D3D9 behavioral oracle: test_multiply_transform. Pure value-level
# pin on the row-major 4x4 multiply convention used by
# IDirect3DDevice9::MultiplyTransform (M_current * M_new) — companion
# to the stateblock conformance test
# tests/conformance/d3d9/d3d9_conformance_query_stateblock.c::
# test_stateblock_multiply_transform_capture.
core_d3d9_multiply_transform_spec = executable(
  'dxmt9-core-d3d9-multiply-transform-spec',
  'core_d3d9_multiply_transform_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-core-d3d9-multiply-transform-spec', core_d3d9_multiply_transform_spec,
     env: dxmt9_native_test_env_vars + ['DXMT_DEBUG_DISABLE_SHADER_ARCHIVE=1'])

# Wine-free native coverage of IDirect3DDevice9::ProcessVertices
# (src/d3d9/d3d9_pe_process_vertices.cpp), the fixed-function
# WORLD*VIEW*PROJ + viewport map, the XYZRHW output contract (rhw = 1/w,
# including the w==0 fallback and the D3DRS_CLIPPING z-clamp), the simple-VS
# interpreter's composition rule (no implicit transform is applied to either
# the input or output position register on the programmable path -- this is
# the property Wine cannot arbitrate, because wined3d_device_process_vertices
# nulls the vertex shader and only ever exercises fixed-function), and the
# SHORT2/UBYTE4N/D3DCOLOR declaration-decode formulas independent of any
# transform. d3d9_pe_process_vertices.cpp is a Windows-only TU (built only
# into dxmt9_pe_core_srcs), so its pure value-level core is mirrored here
# byte-for-byte, following the pattern of
# core_d3d9_multiply_transform_spec.cpp / core_d3d9_device_validation_spec.cpp
# above.
core_d3d9_process_vertices_spec = executable(
  'dxmt9-core-d3d9-process-vertices-spec',
  'core_d3d9_process_vertices_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-core-d3d9-process-vertices-spec', core_d3d9_process_vertices_spec,
     env: dxmt9_native_test_env_vars + ['DXMT_DEBUG_DISABLE_SHADER_ARCHIVE=1'])

# Wine D3D9 behavioral oracle: present-parameter validation
# (test_present_parameter_validation / test_present_parameter_normalization),
# Ex create/reset mode validation (test_ex_create_reset_mode_validation),
# and query GetDataSize per-type sizes (test_query_get_data_size_policy /
# occlusion_query_public_sizes / timestamp_query_public_sizes). Pure
# value-level pins on the PE-side validators in
# src/d3d9/d3d9_pe_device.cpp (pePresentParamsHResult /
# peResetExModeHResult / peNormalizeBackBufferCount /
# peQueryDataSizeForType) — d3d9_pe_device.cpp is a Windows-only TU so
# the helpers are mirrored here at value level.
core_d3d9_device_validation_spec = executable(
  'dxmt9-core-d3d9-device-validation-spec',
  'core_d3d9_device_validation_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-core-d3d9-device-validation-spec', core_d3d9_device_validation_spec,
     env: dxmt9_native_test_env_vars + ['DXMT_DEBUG_DISABLE_SHADER_ARCHIVE=1'])

# Pure value-level pin on the PE-side recorder-lock resolution predicate
# (dxmt9PeRecorderLockRequired in src/d3d9/d3d9_pe_device.cpp) that gates
# whether recorderMutex_ is taken on the hot PE-append path: flag x env ->
# locked/unlocked. d3d9_pe_device.cpp is a Windows-only TU so the predicate
# is mirrored here at value level.
core_d3d9_recorder_lock_spec = executable(
  'dxmt9-core-d3d9-recorder-lock-spec',
  'core_d3d9_recorder_lock_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-core-d3d9-recorder-lock-spec', core_d3d9_recorder_lock_spec,
     env: dxmt9_native_test_env_vars + ['DXMT_DEBUG_DISABLE_SHADER_ARCHIVE=1'])

# Pure bookkeeping pin on the wow64 low-4GB shadow-lock block pool
# (src/d3d9/device_c_low4gb_pool.hpp): bucket sizing, hit/miss/eviction
# accounting, and the per-bucket/total-byte caps. The real OS-backed
# allocator (allocateLow4GB/freeLow4GB in device_c_marshal.cpp) needs
# __APPLE__/Wine symbol resolution and is not host-testable, so only this
# policy core is pinned here.
device_c_low4gb_pool_spec = executable(
  'dxmt9-device-c-low4gb-pool-spec',
  'device_c_low4gb_pool_spec.cpp',
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/d3d9'),
  ],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-device-c-low4gb-pool-spec', device_c_low4gb_pool_spec)

low4gb_texture_backing_prop_spec = executable(
  'dxmt9-low4gb-texture-backing-prop-spec',
  'low4gb_texture_backing_prop_spec.cpp',
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src'),
    include_directories('../../../src/d3d9'),
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-low4gb-texture-backing-prop-spec', low4gb_texture_backing_prop_spec,
     env: dxmt9_native_test_env_vars + ['DXMT_DEBUG_DISABLE_SHADER_ARCHIVE=1'])

# Wine D3D9 behavioral oracle: shared-handle / user-memory argument
# validation (test_shared_handle_policy / test_ex_shared_handle_policy).
# Pure value-level pins on the PE-side validators in
# src/d3d9/d3d9_pe_device.cpp (validateSharedHandleForTexture /
# validateSharedHandleForBuffer / validateSharedHandleForSurface /
# validateSharedHandleForDefaultSurface) — d3d9_pe_device.cpp is a
# Windows-only TU so the helpers are mirrored here at value level.
# Guards the extended + D3DPOOL_DEFAULT validation contract before the
# provider performs same-process token create/open handling, and prevents a
# regression to the former blanket E_NOTIMPL placeholder.
core_d3d9_shared_handle_spec = executable(
  'dxmt9-core-d3d9-shared-handle-spec',
  'core_d3d9_shared_handle_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-core-d3d9-shared-handle-spec', core_d3d9_shared_handle_spec,
     env: dxmt9_native_test_env_vars + ['DXMT_DEBUG_DISABLE_SHADER_ARCHIVE=1'])

# CPU-only canonical chunk-build microbenchmark (boundary B1). Times typed sparse
# record construction, sealing, and canonical preflight without bridge/Metal/GPU. Output
# scrape line: `[chunk_record_micro] iterations=... mean_ns=... ...`.
chunk_record_micro_spec = executable(
  'dxmt9-chunk-record-micro-spec',
  'chunk_record_micro_spec.cpp',
  include_directories: dxmt9_inc,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-chunk-record-micro-spec', chunk_record_micro_spec,
     env: dxmt9_native_test_env_vars)
