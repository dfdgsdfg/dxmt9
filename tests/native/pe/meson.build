# PE COM wrapper, StateBlock shadow, retainer, and cold semantic specs.

pe_query_stall_prop_spec = executable(
  'dxmt9-pe-query-stall-prop-spec',
  'pe_query_stall_prop_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc, dxmt9_util_internal_inc],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-query-stall-prop-spec', pe_query_stall_prop_spec, suite: ['pe', 'cpu'])

pe_query_cost_prop_spec = executable(
  'dxmt9-pe-query-cost-prop-spec',
  'pe_query_cost_prop_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc, dxmt9_util_internal_inc],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-query-cost-prop-spec', pe_query_cost_prop_spec, suite: ['pe', 'cpu'])

pe_retainer_spec = executable(
  'dxmt9-pe-retainer-spec',
  'pe_retainer_spec.cpp',
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc,
    dxmt9_util_internal_inc,
  ],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-pe-retainer-spec', pe_retainer_spec, suite: ['pe', 'cpu'])

dxmt9_pe_producer_seam_test_lib = static_library(
  'dxmt9_pe_producer_seam_test',
  dxmt9_pe_producer_src,
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc,
  ],
  dependencies: [dxmt9_util_dep],
  cpp_args: ['-DDXMT9_PE_SHADOW_TEST_SEAM=1'],
  install: false,
)

# Closed constant-settlement effects: no owner mutation or callback authority.
pe_constant_settlement_spec = executable(
  'dxmt9-pe-constant-settlement-spec',
  'pe_constant_settlement_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc],
  dependencies: [dxmt9_util_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-constant-settlement-spec', pe_constant_settlement_spec, suite: ['pe', 'cpu'])

pe_append_preparation_spec = executable(
  'dxmt9-pe-append-preparation-spec',
  'pe_append_preparation_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc],
  link_with: dxmt9_pe_producer_seam_test_lib,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  cpp_args: ['-DDXMT9_PE_SHADOW_TEST_SEAM=1'],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-append-preparation-spec', pe_append_preparation_spec, suite: ['pe', 'cpu'])

pe_binding_reuse_spec = executable(
  'dxmt9-pe-binding-reuse-spec',
  'pe_binding_reuse_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc],
  dependencies: [dxmt9_util_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-binding-reuse-spec', pe_binding_reuse_spec, suite: ['pe', 'cpu'])

pe_aggregate_retainer_spec = executable(
  'dxmt9-pe-aggregate-retainer-spec',
  'pe_aggregate_retainer_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc],
  link_with: dxmt9_pe_producer_seam_test_lib,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  cpp_args: ['-DDXMT9_PE_SHADOW_TEST_SEAM=1'],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-aggregate-retainer-spec', pe_aggregate_retainer_spec, suite: ['pe', 'cpu'])

pe_stream_metadata_spec = executable(
  'dxmt9-pe-stream-metadata-spec',
  'pe_stream_metadata_spec.cpp',
  include_directories: dxmt9_d3d9_root_inc,
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-stream-metadata-spec', pe_stream_metadata_spec, suite: ['pe', 'cpu'])

pe_fvf_transaction_spec = executable(
  'dxmt9-pe-fvf-transaction-spec',
  'pe_fvf_transaction_spec.cpp',
  include_directories: dxmt9_d3d9_root_inc,
  link_args: dxmt9_test_link_args,
)

test('dxmt9-pe-fvf-transaction-spec', pe_fvf_transaction_spec, suite: ['pe', 'cpu'])

pe_level_surface_cache_spec = executable(
  'dxmt9-pe-level-surface-cache-spec',
  'pe_level_surface_cache_spec.cpp',
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc,
  ],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-pe-level-surface-cache-spec', pe_level_surface_cache_spec, suite: ['pe', 'cpu'])

pe_buffer_lock_order_spec = executable(
  'dxmt9-pe-buffer-lock-order-spec',
  'pe_buffer_lock_order_spec.cpp',
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc,
  ],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-pe-buffer-lock-order-spec',
     pe_buffer_lock_order_spec,
     env: dxmt9_native_test_env,
  suite: ['pe', 'cpu'],)

pe_subresource_lock_fsm_spec = executable(
  'dxmt9-pe-subresource-lock-fsm-spec',
  'pe_subresource_lock_fsm_spec.cpp',
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc,
  ],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-pe-subresource-lock-fsm-spec',
     pe_subresource_lock_fsm_spec,
     env: dxmt9_native_test_env,
  suite: ['pe', 'cpu'],)

# Bounded native refinement for the PE autogen-mipmap binding mask and draw
# settlement protocol. This target is host-only and has no Metal/GPU/Wine
# dependency; the source contains its independent dense state oracle.
pe_autogen_bound_slots_spec = executable(
  'dxmt9-pe-autogen-bound-slots-spec',
  'pe_autogen_bound_slots_spec.cpp',
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc,
  ],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-pe-autogen-bound-slots-spec', pe_autogen_bound_slots_spec, suite: ['pe', 'cpu'])

pe_recorder_fault_matrix_spec = executable(
  'dxmt9-pe-recorder-fault-matrix-spec',
  'pe_recorder_fault_matrix_spec.cpp',
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc,
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)

test('dxmt9-pe-recorder-fault-matrix-spec', pe_recorder_fault_matrix_spec, suite: ['pe', 'cpu'])

pe_shadow_native_spec = executable(
  'dxmt9-pe-shadow-native-spec',
  ['pe_shadow_native_spec.cpp'],
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc,
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  cpp_args: ['-DDXMT9_PE_SHADOW_TEST_SEAM=1'],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-shadow-native-spec',
     pe_shadow_native_spec,
     env: dxmt9_native_test_env,
  suite: ['pe', 'cpu'],)

pe_transition_algebra_spec = executable(
  'dxmt9-pe-transition-algebra-spec',
  ['pe_transition_algebra_spec.cpp'],
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc,
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-transition-algebra-spec',
     pe_transition_algebra_spec,
     env: dxmt9_native_test_env,
  suite: ['pe', 'cpu'],)

pe_commit_transition_spec = executable(
  'dxmt9-pe-commit-transition-spec',
  [
    'pe_commit_transition_spec.cpp',
  ],
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc,
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-commit-transition-spec',
     pe_commit_transition_spec,
     env: dxmt9_native_test_env,
  suite: ['pe', 'cpu'],)

pe_typed_slot_spec = executable(
  'dxmt9-pe-typed-slot-spec',
  ['pe_typed_slot_spec.cpp'],
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc,
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  cpp_args: ['-DDXMT9_PE_SHADOW_TEST_SEAM=1'],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-typed-slot-spec',
     pe_typed_slot_spec,
     env: dxmt9_native_test_env,
  suite: ['pe', 'cpu'],)

pe_stateblock_category_spec = executable(
  'dxmt9-pe-stateblock-category-spec',
  ['pe_stateblock_category_spec.cpp'],
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc,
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
     env: dxmt9_native_test_env,
  suite: ['pe', 'cpu'],)

pe_producer_views_spec = executable(
  'dxmt9-pe-producer-views-spec',
  'pe_producer_views_spec.cpp',
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc,
  ],
  link_with: dxmt9_pe_producer_seam_test_lib,
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  cpp_args: ['-DDXMT9_PE_SHADOW_TEST_SEAM=1'],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-producer-views-spec',
     pe_producer_views_spec,
     env: dxmt9_native_test_env,
  suite: ['pe', 'cpu'],)

pe_com_membership_spec = executable(
  'dxmt9-pe-com-membership-spec',
  ['pe_com_membership_spec.cpp'],
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc,
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-com-membership-spec',
     pe_com_membership_spec,
     env: dxmt9_native_test_env,
  suite: ['pe', 'cpu'],)

pe_shadow_capability_surface_spec = executable(
  'dxmt9-pe-shadow-capability-surface-spec',
  ['pe_shadow_capability_surface_spec.cpp'],
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc,
  ],
  dependencies: [dxmt9_dep, dxmt9_frontend_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-shadow-capability-surface-spec',
     pe_shadow_capability_surface_spec,
     env: dxmt9_native_test_env,
  suite: ['pe', 'cpu'],)


pe_com_cache_spec = executable(
  'dxmt9-pe-com-cache-spec',
  ['pe_com_cache_spec.cpp'],
  include_directories: [dxmt9_d3d9_root_inc],
  dependencies: [dxmt9_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-com-cache-spec', pe_com_cache_spec,
     env: dxmt9_native_test_env,
  suite: ['pe', 'cpu'],)

pe_public_allocation_spec = executable(
  'dxmt9-pe-public-allocation-spec',
  'pe_public_allocation_spec.cpp',
  include_directories: dxmt9_d3d9_root_inc,
  link_args: dxmt9_test_link_args,
)

test('dxmt9-pe-public-allocation-spec', pe_public_allocation_spec, suite: ['pe', 'cpu'])

# R-CORE-REC-7.42–7.43/7.46: production constant writers, interval clear and
# flush dispatch refine the six-family reference without Wine or a GPU.
pe_const_flush_spec = executable(
  'dxmt9-pe-const-flush-spec',
  'pe_const_flush_spec.cpp',
  dependencies: dxmt9_util_dep,
  include_directories: [
    dxmt9_inc,
    dxmt9_d3d9_root_inc,
  ],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-const-flush-spec', pe_const_flush_spec,
     env: dxmt9_native_test_env,
  suite: ['pe', 'cpu'],)

pe_display_modes_spec = executable(
  'dxmt9-pe-display-modes-spec',
  'pe_display_modes_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc, dxmt9_util_internal_inc],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-display-modes-spec', pe_display_modes_spec, suite: ['pe', 'cpu'])

d3d8_translate_prop_spec = executable(
  'dxmt9-d3d8-translate-prop-spec',
  'd3d8_translate_prop_spec.cpp',
  include_directories: [dxmt9_d3d8_inc],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-d3d8-translate-prop-spec', d3d8_translate_prop_spec, suite: ['pe', 'cpu', 'd3d8'])

pe_st_binding_pin_spec = executable(
  'dxmt9-pe-st-binding-pin-spec',
  'pe_st_binding_pin_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc],
  dependencies: [dxmt9_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-st-binding-pin-spec', pe_st_binding_pin_spec, suite: ['pe', 'cpu'])

pe_draw_fast_plane_spec = executable(
  'dxmt9-pe-draw-fast-plane-spec',
  'pe_draw_fast_plane_spec.cpp',
  include_directories: [dxmt9_inc, dxmt9_d3d9_root_inc],
  dependencies: [dxmt9_dep],
  link_args: dxmt9_test_link_args,
)
test('dxmt9-pe-draw-fast-plane-spec', pe_draw_fast_plane_spec, suite: ['pe', 'cpu'])
