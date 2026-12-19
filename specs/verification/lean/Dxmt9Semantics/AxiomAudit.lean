import Dxmt9Semantics

/-!
# Core-Only Axiom Audit for Semantic Translation Proofs (`Dxmt9Semantics`, R-VERIF-18..21)
-/

-- Priority 1 (R-VERIF-18): Coordinate, Rasterization & Screen-Space Semantics
#print axioms Dxmt9Semantics.Coord.half_pixel_fixup_lifts_d3d9_to_metal_center
#print axioms Dxmt9Semantics.Coord.wrong_positive_y_fixup_shifts_up_by_half
#print axioms Dxmt9Semantics.Coord.half_pixel_fixup_clip_div_equiv
#print axioms Dxmt9Semantics.Coord.fullscreen_quad_covers_exact_viewport_rows
#print axioms Dxmt9Semantics.Coord.positiont_matches_half_pixel_fixup
#print axioms Dxmt9Semantics.Coord.vpos_recovers_d3d9_pixel_coord
#print axioms Dxmt9Semantics.Coord.cull_and_vface_preserve_d3d9_orientation
#print axioms Dxmt9Semantics.Coord.scissor_clip_contained
#print axioms Dxmt9Semantics.Coord.clip_z_preserved
#print axioms Dxmt9Semantics.Coord.depth_bias_scale_positive
#print axioms Dxmt9Semantics.Coord.depth_bias_preserves_sign_and_zero
#print axioms Dxmt9Semantics.Coord.fixed24_depth_bias_uses_24bit_scale

-- Priority 2 (R-VERIF-19): Shader Constant, Address-Clamp & ALU Semantics
#print axioms Dxmt9Semantics.Shader.const_idx_clamp_bounds
#print axioms Dxmt9Semantics.Shader.const_idx_clamp_exact
#print axioms Dxmt9Semantics.Shader.scratch_idx_in_bounds
#print axioms Dxmt9Semantics.Shader.static_def_overlay_sound
#print axioms Dxmt9Semantics.Shader.flat_relative_def_overlay_sound
#print axioms Dxmt9Semantics.Shader.banked_relative_def_overlay_sound
#print axioms Dxmt9Semantics.Shader.dual_backend_const_load_equiv
#print axioms Dxmt9Semantics.Shader.d3d9_mul_zero_absorbs_nan_inf
#print axioms Dxmt9Semantics.Shader.d3d9_mul_finite_exact
#print axioms Dxmt9Semantics.Shader.d3d9_cmp_threshold_sound
#print axioms Dxmt9Semantics.Shader.d3d9_slt_sge_complement
#print axioms Dxmt9Semantics.Shader.d3d9_sat_bounds_and_idempotent
#print axioms Dxmt9Semantics.Shader.fs_volatile_alpha_test_preserves_d3d9
#print axioms Dxmt9Semantics.Shader.alpha_test_mode_token_preserves_d3d9
#print axioms Dxmt9Semantics.Shader.ffp_fog_resolution_sound
#print axioms Dxmt9Semantics.Shader.sm3_varying_roundtrip_sound
#print axioms Dxmt9Semantics.Shader.sm3_varying_pair_disjoint_locations
#print axioms Dxmt9Semantics.Shader.sm3_varying_location_in_metal_budget
#print axioms Dxmt9Semantics.Shader.sm3_untrimmed_preserves_all_live_varyings
#print axioms Dxmt9Semantics.Shader.sm3_ue3_color2_and_tangent_order_independent
#print axioms Dxmt9Semantics.Shader.sm3_legacy_color2_bug_refuted

-- Priority 3 (R-VERIF-20): State, Format, Swizzle & Color-Channel Semantics
#print axioms Dxmt9Semantics.StateFormat.format_swizzle_preserves_d3d9_rgba
#print axioms Dxmt9Semantics.StateFormat.x8_formats_force_alpha_one
#print axioms Dxmt9Semantics.StateFormat.x1r5g5b5_forces_alpha_one
#print axioms Dxmt9Semantics.StateFormat.format_aspects_sound
#print axioms Dxmt9Semantics.StateFormat.compare_function_preserves_d3d9
#print axioms Dxmt9Semantics.StateFormat.blend_operation_preserves_d3d9
#print axioms Dxmt9Semantics.StateFormat.blend_factor_lane_sound
#print axioms Dxmt9Semantics.StateFormat.legacy_both_blend_pair_preserves_d3d9
#print axioms Dxmt9Semantics.StateFormat.stencil_operation_preserves_d3d9
#print axioms Dxmt9Semantics.StateFormat.color_write_mask_preserves_channels
#print axioms Dxmt9Semantics.StateFormat.srgb_format_mapping_sound
#print axioms Dxmt9Semantics.StateFormat.format_policy_view_usage_sound
#print axioms Dxmt9Semantics.StateFormat.lock_flags_normalize_idempotent
#print axioms Dxmt9Semantics.StateFormat.lock_flags_discard_mutually_exclusive
#print axioms Dxmt9Semantics.StateFormat.lock_flags_nooverwrite_dominates_discard
#print axioms Dxmt9Semantics.StateFormat.lock_flags_readonly_never_discards
#print axioms Dxmt9Semantics.StateFormat.lock_flags_pe_unix_core_agree
#print axioms Dxmt9Semantics.StateFormat.unnormalized_discard_nooverwrite_clobbers_offset
