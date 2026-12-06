# Wine/PE bridge chunk-record, ops-dispatch, and setBytes wiring specs.

direct_wire_routing_spec = executable(
  'dxmt9-direct-wire-routing-spec',
  'direct_wire_routing_spec.cpp',
  include_directories: [dxmt9_inc, include_directories('../../../src/d3d9')],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-direct-wire-routing-spec', direct_wire_routing_spec,
     env: dxmt9_native_test_env, is_parallel: false)

shader_bytecode_word_count_spec = executable(
  'dxmt9-shader-bytecode-word-count-spec',
  'shader_bytecode_word_count_spec.cpp',
  include_directories: [dxmt9_inc, include_directories('../../../src/d3d9')],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-shader-bytecode-word-count-spec', shader_bytecode_word_count_spec,
     env: dxmt9_native_test_env)


pe_retainer_spec = executable(
  'dxmt9-pe-retainer-spec',
  'pe_retainer_spec.cpp',
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/d3d9'),
  ],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-pe-retainer-spec', pe_retainer_spec)

pe_semantic_projection_spec = executable(
  'dxmt9-pe-semantic-projection-spec',
  'pe_semantic_projection_spec.cpp',
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/d3d9'),
  ],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-pe-semantic-projection-spec', pe_semantic_projection_spec)

# Fixed-role SegmentedTransportV1 semantic-batch seam. This host-only target
# feeds every production producer family through the immutable owner and
# compares ExactFixed with canonical contiguous D9C V2 bytes.
pe_semantic_batch_spec = executable(
  'dxmt9-pe-semantic-batch-spec',
  [
    'pe_semantic_batch_spec.cpp',
    '../../../src/d3d9/d3d9_pe_chunk_builder.cpp',
    '../../../src/d3d9/d3d9_pe_batch.cpp',
    '../../../src/d3d9/d3d9_pe_chunk_draw.cpp',
    '../../../src/d3d9/d3d9_pe_chunk_nondraw.cpp',
  ],
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/d3d9'),
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  cpp_args: ['-DDXMT9_PE_SHADOW_TEST_SEAM=1'],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-pe-semantic-batch-spec', pe_semantic_batch_spec)

# P1 host-only semantic owner coverage. Admission copies typed fixed values,
# constants/UP bytes, rectangles, and sparse rows while typed physical pins
# stay owned until reset/settlement. The real sparse producer is wired here for
# the compact max-family differential; the generic builder remains its oracle.
pe_semantic_owner_spec = executable(
  'dxmt9-pe-semantic-owner-spec',
  [
    'pe_semantic_owner_spec.cpp',
    '../../../src/d3d9/d3d9_pe_producer.cpp',
    '../../../src/d3d9/d3d9_pe_chunk_builder.cpp',
    '../../../src/d3d9/d3d9_pe_chunk_draw.cpp',
    '../../../src/d3d9/d3d9_pe_chunk_nondraw.cpp',
  ],
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/d3d9'),
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  cpp_args: ['-DDXMT9_PE_SHADOW_TEST_SEAM=1'],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-pe-semantic-owner-spec', pe_semantic_owner_spec)
foreach ledger_gate : ['0', '1']
  test('dxmt9-pe-semantic-owner-ledger-' + ledger_gate + '-spec',
       pe_semantic_owner_spec,
       env: ['DXMT9_PERF_COPY_MATERIALIZATION_LEDGER=' + ledger_gate])
endforeach

# Closed constant-settlement effects: no owner mutation or callback authority.
pe_constant_settlement_spec = executable(
  'dxmt9-pe-constant-settlement-spec',
  'pe_constant_settlement_spec.cpp',
  include_directories: [dxmt9_inc, include_directories('../../../src/d3d9')],
  dependencies: [dxmt9_util_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-constant-settlement-spec', pe_constant_settlement_spec)

pe_append_preparation_spec = executable(
  'dxmt9-pe-append-preparation-spec',
  ['pe_append_preparation_spec.cpp',
   '../../../src/d3d9/d3d9_pe_producer.cpp',
   '../../../src/d3d9/d3d9_pe_chunk_builder.cpp',
   '../../../src/d3d9/d3d9_pe_chunk_draw.cpp',
   '../../../src/d3d9/d3d9_pe_chunk_nondraw.cpp'],
  include_directories: [dxmt9_inc, include_directories('../../../src/d3d9')],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  cpp_args: ['-DDXMT9_PE_SHADOW_TEST_SEAM=1'],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-append-preparation-spec', pe_append_preparation_spec)

pe_binding_reuse_spec = executable(
  'dxmt9-pe-binding-reuse-spec',
  'pe_binding_reuse_spec.cpp',
  include_directories: [dxmt9_inc, include_directories('../../../src/d3d9')],
  dependencies: [dxmt9_util_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-binding-reuse-spec', pe_binding_reuse_spec)

pe_aggregate_retainer_spec = executable(
  'dxmt9-pe-aggregate-retainer-spec',
  ['pe_aggregate_retainer_spec.cpp', '../../../src/d3d9/d3d9_pe_producer.cpp'],
  include_directories: [dxmt9_inc, include_directories('../../../src/d3d9')],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  cpp_args: ['-DDXMT9_PE_SHADOW_TEST_SEAM=1'],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-aggregate-retainer-spec', pe_aggregate_retainer_spec)

pe_stream_metadata_spec = executable(
  'dxmt9-pe-stream-metadata-spec',
  'pe_stream_metadata_spec.cpp',
  include_directories: include_directories('../../../src/d3d9'),
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-stream-metadata-spec', pe_stream_metadata_spec)

pe_fvf_transaction_spec = executable(
  'dxmt9-pe-fvf-transaction-spec',
  'pe_fvf_transaction_spec.cpp',
  include_directories: include_directories('../../../src/d3d9'),
  link_args: dxmt9_test_link_args,
)

test('dxmt9-pe-fvf-transaction-spec', pe_fvf_transaction_spec)

pe_level_surface_cache_spec = executable(
  'dxmt9-pe-level-surface-cache-spec',
  'pe_level_surface_cache_spec.cpp',
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/d3d9'),
  ],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-pe-level-surface-cache-spec', pe_level_surface_cache_spec)

pe_buffer_lock_order_spec = executable(
  'dxmt9-pe-buffer-lock-order-spec',
  'pe_buffer_lock_order_spec.cpp',
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/d3d9'),
  ],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-pe-buffer-lock-order-spec',
     pe_buffer_lock_order_spec,
     env: dxmt9_native_test_env)

# Regression guard for DXMT9_PE_DRAW_FULL_SNAPSHOT (Phase 16 debug knob).
# Runs the real producer in both modes over identical inputs and proves the
# snapshot record is self-contained and the delta record is a subset of it. See
# the header comment in the spec source for what this covers, and for what the
# earlier mirror-based version covered that this does not.


# Host coverage for the pure core of DXMT9_PE_THREAD_SAMPLER: module-range
# normalization, PC -> module classification, the bounded self-PC histogram,
# and the deterministic top-N selections. The Win32 sampling thread in the same
# header is compile-checked only by the PE lanes.
pe_thread_sampler_spec = executable(
  'dxmt9-pe-thread-sampler-spec',
  'pe_thread_sampler_spec.cpp',
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/d3d9'),
  ],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-pe-thread-sampler-spec', pe_thread_sampler_spec)

# Bounded native refinement for the PE autogen-mipmap binding mask and draw
# settlement protocol. This target is host-only and has no Metal/GPU/Wine
# dependency; the source contains its independent dense state oracle.
pe_autogen_bound_slots_spec = executable(
  'dxmt9-pe-autogen-bound-slots-spec',
  'pe_autogen_bound_slots_spec.cpp',
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/d3d9'),
  ],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-pe-autogen-bound-slots-spec', pe_autogen_bound_slots_spec)

pe_diagnostics_spec = executable(
  'dxmt9-pe-diagnostics-spec',
  'pe_diagnostics_spec.cpp',
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src'),
    include_directories('../../../src/d3d9'),
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-pe-diagnostics-spec',
     pe_diagnostics_spec,
     args: [meson.project_source_root()])
foreach ledger_gate : ['0', '1']
  test('dxmt9-pe-diagnostics-ledger-' + ledger_gate + '-spec',
       pe_diagnostics_spec,
       args: [meson.project_source_root()],
       env: ['DXMT9_PERF_COPY_MATERIALIZATION_LEDGER=' + ledger_gate])
endforeach

pe_recorder_fault_matrix_spec = executable(
  'dxmt9-pe-recorder-fault-matrix-spec',
  'pe_recorder_fault_matrix_spec.cpp',
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src'),
    include_directories('../../../src/d3d9'),
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-pe-recorder-fault-matrix-spec', pe_recorder_fault_matrix_spec)

test('dxmt9-d3d9-fault-matrix-script-spec', python3,
     args: [join_paths(meson.project_source_root(),
                       'tests/scripts/test_d3d9_fault_matrix.py')],
     env: dxmt9_native_test_env)

wsi_surface_protocol_spec = executable(
  'dxmt9-wsi-surface-protocol-spec',
  'wsi_surface_protocol_spec.cpp',
  include_directories: dxmt9_inc,
  link_args: dxmt9_test_link_args,
)

test('dxmt9-wsi-surface-protocol-spec', wsi_surface_protocol_spec)

bridge_ops_spec = executable(
  'dxmt9-bridge-ops-spec',
  'bridge_ops_spec.cpp',
  bridge_codegen[0],
  include_directories: [
    dxmt9_inc,
    bridge_gen_inc,
    include_directories('../../../src'),
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-bridge-ops-spec', bridge_ops_spec)

# Codegen-owned ABI fingerprint coverage: declaration order and pointed POD
# record mutations must invalidate the handshake, while identical schemas stay
# deterministic. The test uses temporary headers and never edits generated
# build outputs.
test('dxmt9-bridge-codegen-abi-spec', python3,
     args: [join_paths(meson.project_source_root(),
                       'tests/scripts/test_bridge_codegen_abi.py')],
     env: dxmt9_native_test_env)

# PE ABI/codegen source audit is deliberately source-only here. Native tests
# must not require PE artifacts; the same script accepts a true builtin x64/x86
# build directory in the cross verification lane.
test('dxmt9-pe-device-abi-source-spec', python3,
     args: [join_paths(meson.project_source_root(),
                       'scripts/check/audit_d3d9_pe_abi_codegen.py'),
            '--source-only'],
     env: dxmt9_native_test_env)

test('dxmt9-pe-device-abi-audit-negative-spec', python3,
     args: [join_paths(meson.project_source_root(),
                       'tests/native/bridge/pe_abi_codegen_audit_spec.py')],
     env: dxmt9_native_test_env)

bridge_marshalling_value_spec = executable(
  'dxmt9-bridge-marshalling-value-spec',
  'bridge_marshalling_value_spec.cpp',
  bridge_codegen[0],
  include_directories: [
    dxmt9_inc,
    bridge_gen_inc,
    include_directories('../../../src'),
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-bridge-marshalling-value-spec', bridge_marshalling_value_spec)

# Stand-alone PE-side bridge test: links no provider, instead overriding
# the unix-call thunk so we can observe the wmtcmd struct that the
# RenderCommandEncoder wrappers in Metal.hpp produce. Keeps the
# setVertexBytes / setFragmentBytes discriminators honest without needing
# a live Metal device.
wmt_setbytes_dispatch_spec = executable(
  'dxmt9-wmt-setbytes-dispatch-spec',
  'wmt_setbytes_dispatch_spec.cpp',
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src'),
  ],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-wmt-setbytes-dispatch-spec', wmt_setbytes_dispatch_spec)

wmt_store_action_dispatch_spec = executable(
  'dxmt9-wmt-store-action-dispatch-spec',
  'wmt_store_action_dispatch_spec.cpp',
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src'),
  ],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-wmt-store-action-dispatch-spec', wmt_store_action_dispatch_spec)

# R-FORMAT-11 — winemetal depth-resolve ABI surface. Header-only: pins the
# WMTDepthAttachmentInfo resolve_texture / resolve_filter fields and the
# WMTMultisampleDepthResolveFilter enum added for the RESZ depth resolve.
wmt_depth_resolve_abi_spec = executable(
  'dxmt9-wmt-depth-resolve-abi-spec',
  'wmt_depth_resolve_abi_spec.cpp',
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src'),
  ],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-wmt-depth-resolve-abi-spec', wmt_depth_resolve_abi_spec)

# Regression test for the wow64 texture-lock shadow allocation size.
# SFIV crashed at 0x1A4B1000 because a BC3 1x1 mip's shadow was sized
# to one 4KB page yet the game wrote past it. The helper that backs
# the fix is unit-tested here so the size formula stays honest.
texture_lock_shadow_spec = executable(
  'dxmt9-texture-lock-shadow-spec',
  'texture_lock_shadow_spec.cpp',
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src'),
    include_directories('../../../src/d3d9'),
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-texture-lock-shadow-spec', texture_lock_shadow_spec)

foreach spec : [
  ['chunk-record-layout', 'chunk_record_layout_spec.cpp'],
  ['chunk-record-registry', 'chunk_record_registry_spec.cpp'],
  ['chunk-record-validation', 'chunk_record_validation_spec.cpp'],
  ['direct-wire-ingress', 'direct_wire_ingress_spec.cpp'],
]
  target = executable('dxmt9-' + spec[0] + '-spec', spec[1],
    include_directories: dxmt9_inc,
    dependencies: [dxmt9_dep, dxmt9_frontend_dep],
    link_args: dxmt9_test_link_args)
  test('dxmt9-' + spec[0] + '-spec', target, env: dxmt9_native_test_env)
endforeach

# Private, single-run original-input V4 qualification. This executable is not
# registered as a routine test: the authenticated workload bundle is external.
test('dxmt9-render-tape-cpu-v4-semantics-cli-spec', python3,
  args: [join_paths(meson.project_source_root(),
                   'scripts/check/test_render_tape_cpu_v4_semantics.py')],
  timeout: 60,
)

test('dxmt9-render-tape-v4-capture-diagnostic-cli-spec', python3,
     args: [join_paths(meson.project_source_root(),
                      'scripts/check/test_render_tape_v4_capture_diagnostic.py')],
     env: dxmt9_native_test_env)

test('dxmt9-render-tape-v4-paired-cli-spec', python3,
     args: [join_paths(meson.project_source_root(),
                      'scripts/check/test_render_tape_v4_paired.py')],
     timeout: 60,
     env: dxmt9_native_test_env)

test('dxmt9-render-tape-cpu-v4-execute-cli-spec', python3,
     args: [join_paths(meson.project_source_root(),
                      'scripts/check/test_render_tape_cpu_v4_execute.py')],
     timeout: 60,
     env: dxmt9_native_test_env)

test('dxmt9-render-tape-v4-experiment-cli-spec', python3,
     args: [join_paths(meson.project_source_root(),
                      'scripts/check/test_render_tape_v4_experiment.py')],
     timeout: 60,
     env: dxmt9_native_test_env)

test('dxmt9-render-tape-v4-capacity-experiment-cli-spec', python3,
     args: [join_paths(meson.project_source_root(),
                      'scripts/check/test_render_tape_v4_capacity_experiment.py')],
     timeout: 60,
     env: dxmt9_native_test_env)

render_tape_query_test_env = environment()
render_tape_d24s8_test_env = environment()
render_tape_d24s8_test_env.set('DXMT9_UPDATE_PE_PRODUCER_GOLDEN', '0')
render_tape_d24s8_test_env.set('DXMT_DEBUG_DISABLE_SHADER_ARCHIVE', '1')
render_tape_d24s8_test_env.set('DXMT9_ASYNC_QUERY_FENCES', '1')
render_tape_d24s8_test_env.set('MTL_DEBUG_LAYER', '1')
if host_machine.system() == 'darwin' and dxmt9_wine_install_path != ''
  render_tape_d24s8_test_env.set('DYLD_LIBRARY_PATH', dxmt9_wine_unix_runtime_path)
endif
render_tape_query_test_env.set('DXMT9_UPDATE_PE_PRODUCER_GOLDEN', '0')
render_tape_query_test_env.set('DXMT_DEBUG_DISABLE_SHADER_ARCHIVE', '1')
render_tape_query_test_env.set('DXMT9_METAL_OCCLUSION', '1')
if host_machine.system() == 'darwin' and dxmt9_wine_install_path != ''
  render_tape_query_test_env.set('DYLD_LIBRARY_PATH', dxmt9_wine_unix_runtime_path)
endif
render_tape_event_checkpoint_test_env = environment()
render_tape_event_checkpoint_test_env.set('DXMT9_UPDATE_PE_PRODUCER_GOLDEN', '0')
render_tape_event_checkpoint_test_env.set('DXMT_DEBUG_DISABLE_SHADER_ARCHIVE', '1')
render_tape_event_checkpoint_test_env.set('DXMT9_ASYNC_QUERY_FENCES', '1')
render_tape_event_checkpoint_test_env.set('DXMT9_RENDER_TAPE_CAPTURE', '1')
render_tape_event_checkpoint_test_env.set('MTL_DEBUG_LAYER', '1')
if host_machine.system() == 'darwin' and dxmt9_wine_install_path != ''
  render_tape_event_checkpoint_test_env.set('DYLD_LIBRARY_PATH', dxmt9_wine_unix_runtime_path)
endif

render_tape_seed_reference_env = environment()
render_tape_seed_reference_env.set('DXMT9_UPDATE_PE_PRODUCER_GOLDEN', '0')
render_tape_seed_reference_env.set('DXMT_DEBUG_DISABLE_SHADER_ARCHIVE', '1')
render_tape_seed_reference_env.set('DXMT9_ASYNC_QUERY_FENCES', '0')
if host_machine.system() == 'darwin' and dxmt9_wine_install_path != ''
  render_tape_seed_reference_env.set('DYLD_LIBRARY_PATH', dxmt9_wine_unix_runtime_path)
endif

test('dxmt9-render-tape-query-receipts', python3,
     args: [join_paths(meson.project_source_root(),
                      'scripts/check/test_render_tape_query_receipts.py')],
     env: dxmt9_native_test_env)












test('dxmt9-render-tape-primary-backbuffer-alias-pe-spec', python3,
     args: [join_paths(meson.project_source_root(),
                      'scripts/check/test_render_tape_primary_backbuffer_alias_pe.py')],
     env: dxmt9_native_test_env)

test('dxmt9-render-tape-snapshot-budget-pe-spec', python3,
     args: [join_paths(meson.project_source_root(),
                      'scripts/check/test_render_tape_snapshot_budget_pe.py')],
     env: dxmt9_native_test_env)



test('dxmt9-render-tape-cpu-policy-python-spec', python3,
     args: [join_paths(meson.project_source_root(),
                      'scripts/check/test_render_tape_cpu_policy.py')],
     env: dxmt9_native_test_env)


test('dxmt9-render-tape-gpu-policy-python-spec', python3,
     args: [join_paths(meson.project_source_root(),
                      'scripts/check/test_render_tape_gpu_policy.py')],
     env: dxmt9_native_test_env)





pe_chunk_record_value_spec = executable(
  'dxmt9-pe-chunk-record-value-spec',
  [
    'pe_chunk_record_value_spec.cpp',
    '../../../src/d3d9/d3d9_pe_chunk_builder.cpp',
    '../../../src/d3d9/d3d9_pe_batch.cpp',
    '../../../src/d3d9/d3d9_pe_chunk_draw.cpp',
    '../../../src/d3d9/d3d9_pe_chunk_nondraw.cpp',
  ],
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/d3d9'),
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  cpp_args: ['-DDXMT9_PE_SHADOW_TEST_SEAM=1'],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-chunk-record-value-spec',
     pe_chunk_record_value_spec,
     env: dxmt9_native_test_env)

pe_shadow_native_spec = executable(
  'dxmt9-pe-shadow-native-spec',
  ['pe_shadow_native_spec.cpp'],
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/d3d9'),
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  cpp_args: ['-DDXMT9_PE_SHADOW_TEST_SEAM=1'],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-shadow-native-spec',
     pe_shadow_native_spec,
     env: dxmt9_native_test_env)

pe_transition_algebra_spec = executable(
  'dxmt9-pe-transition-algebra-spec',
  ['pe_transition_algebra_spec.cpp'],
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/d3d9'),
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-transition-algebra-spec',
     pe_transition_algebra_spec,
     env: dxmt9_native_test_env)

pe_commit_transition_spec = executable(
  'dxmt9-pe-commit-transition-spec',
  [
    'pe_commit_transition_spec.cpp',
    '../../../src/d3d9/d3d9_pe_chunk_builder.cpp',
    '../../../src/d3d9/d3d9_pe_chunk_nondraw.cpp',
  ],
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/d3d9'),
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-commit-transition-spec',
     pe_commit_transition_spec,
     env: dxmt9_native_test_env)

pe_typed_slot_spec = executable(
  'dxmt9-pe-typed-slot-spec',
  ['pe_typed_slot_spec.cpp'],
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/d3d9'),
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  cpp_args: ['-DDXMT9_PE_SHADOW_TEST_SEAM=1'],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-typed-slot-spec',
     pe_typed_slot_spec,
     env: dxmt9_native_test_env)

pe_stateblock_category_spec = executable(
  'dxmt9-pe-stateblock-category-spec',
  ['pe_stateblock_category_spec.cpp'],
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/d3d9'),
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  cpp_args: [
    '-DDXMT9_STATEBLOCK_TEST_SEAM=1',
    '-DDXMT9_PE_SHADOW_TEST_SEAM=1',
  ],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-stateblock-category-spec',
     pe_stateblock_category_spec,
     env: dxmt9_native_test_env)

pe_producer_views_spec = executable(
  'dxmt9-pe-producer-views-spec',
  [
    'pe_producer_views_spec.cpp',
    '../../../src/d3d9/d3d9_pe_producer.cpp',
  ],
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/d3d9'),
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  cpp_args: ['-DDXMT9_PE_SHADOW_TEST_SEAM=1'],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-producer-views-spec',
     pe_producer_views_spec,
     env: dxmt9_native_test_env)

pe_producer_differential_spec = executable(
  'dxmt9-pe-producer-differential-spec',
  [
    'pe_producer_differential_spec.cpp',
    '../../../src/d3d9/d3d9_pe_producer.cpp',
    '../../../src/d3d9/d3d9_pe_chunk_builder.cpp',
    '../../../src/d3d9/d3d9_pe_chunk_draw.cpp',
    '../../../src/d3d9/d3d9_pe_chunk_nondraw.cpp',
  ],
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/d3d9'),
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  cpp_args: [
    '-DDXMT9_PE_SHADOW_TEST_SEAM=1',
    '-DDXMT9_PE_GOLDEN_PATH="' + meson.current_source_dir() +
    '/pe_producer_golden.txt"',
  ],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-producer-differential-spec',
     pe_producer_differential_spec,
     env: dxmt9_native_test_env)

pe_com_membership_spec = executable(
  'dxmt9-pe-com-membership-spec',
  ['pe_com_membership_spec.cpp'],
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/d3d9'),
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-com-membership-spec',
     pe_com_membership_spec,
     env: dxmt9_native_test_env)

pe_shadow_capability_surface_spec = executable(
  'dxmt9-pe-shadow-capability-surface-spec',
  ['pe_shadow_capability_surface_spec.cpp'],
  include_directories: [
    dxmt9_inc,
    include_directories('../../../src/d3d9'),
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-shadow-capability-surface-spec',
     pe_shadow_capability_surface_spec,
     env: dxmt9_native_test_env)


pe_com_cache_spec = executable(
  'dxmt9-pe-com-cache-spec',
  ['pe_com_cache_spec.cpp'],
  include_directories: [include_directories('../../../src/d3d9')],
  dependencies: [dxmt9_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-com-cache-spec', pe_com_cache_spec,
     env: dxmt9_native_test_env)

pe_public_allocation_spec = executable(
  'dxmt9-pe-public-allocation-spec',
  'pe_public_allocation_spec.cpp',
  include_directories: include_directories('../../../src/d3d9'),
  link_args: dxmt9_test_link_args,
)

test('dxmt9-pe-public-allocation-spec', pe_public_allocation_spec)

draw_parent_completion_spec = executable(
  'dxmt9-draw-parent-completion-spec',
  'draw_parent_completion_spec.cpp',
  link_args: dxmt9_test_link_args,
)

test('dxmt9-draw-parent-completion-spec', draw_parent_completion_spec)

tracing_batch_spec = executable(
  'dxmt9-tracing-batch-spec', 'tracing_batch_spec.cpp',
  include_directories: dxmt9_inc,
)
test('dxmt9-tracing-batch-spec', tracing_batch_spec)
