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

-- Phase B.1 (R-VERIF-23): Vertex Declaration & Stream-Source Instancing Semantics
#print axioms Dxmt9Semantics.Vertex.vertex_decl_all_paths_preserve_d3d9
#print axioms Dxmt9Semantics.Vertex.vertex_decl_bgra_and_dec3_w_one
#print axioms Dxmt9Semantics.Vertex.vertex_decl_align_divides_size
#print axioms Dxmt9Semantics.Vertex.stream_step_preserves_d3d9
#print axioms Dxmt9Semantics.Vertex.draw_instance_count_sound
#print axioms Dxmt9Semantics.Vertex.buggy_indexed_bit_inverts_stream_stepping

-- Phase B.2 (R-VERIF-24): Sampler State Translation & Cache-Key Soundness
#print axioms Dxmt9Semantics.Sampler.sampler_address_preserves_d3d9
#print axioms Dxmt9Semantics.Sampler.sampler_anisotropy_in_metal_bounds
#print axioms Dxmt9Semantics.Sampler.sampler_anisotropy_gated_by_filter_and_compare
#print axioms Dxmt9Semantics.Sampler.sampler_border_color_canonical
#print axioms Dxmt9Semantics.Sampler.sampler_mip_none_ignores_max_mip_level
#print axioms Dxmt9Semantics.Sampler.sampler_mip_none_nonzero_lod_pins_exact_level
#print axioms Dxmt9Semantics.Sampler.sampler_mip_active_combines_max_lod
#print axioms Dxmt9Semantics.Sampler.sampler_cache_key_sound
#print axioms Dxmt9Semantics.Sampler.sampler_l0_skip_requires_depth_compare_match

-- Phase B.3 (R-VERIF-25): Resource Pool / Copy Matrix & UpdateTexture Mip-Chain Soundness
#print axioms Dxmt9Semantics.ResourceCopy.storage_mode_preserves_cpu_access
#print axioms Dxmt9Semantics.ResourceCopy.copy_op_pool_matrix_laws
#print axioms Dxmt9Semantics.ResourceCopy.mipDim_step
#print axioms Dxmt9Semantics.ResourceCopy.update_texture_mip_plan_sound
#print axioms Dxmt9Semantics.ResourceCopy.update_texture_mip_tail_streaming_witness

-- Phase B.4 (R-VERIF-26): D3DBC Modifiers, ps_1_x Result Shift & Special Opcodes
#print axioms Dxmt9Semantics.D3dbc.src_mod_algebraic_laws
#print axioms Dxmt9Semantics.D3dbc.src_mod_abs_and_not_laws
#print axioms Dxmt9Semantics.D3dbc.ps1_result_shift_positive_and_inverse
#print axioms Dxmt9Semantics.D3dbc.texkill_sm1_ignores_w_and_sm2_preserves_mask
#print axioms Dxmt9Semantics.D3dbc.lit_specular_guarantees_positive_pow_base
#print axioms Dxmt9Semantics.D3dbc.buggy_lit_only_sx_activates_zero_base

-- Phase B.5 (R-VERIF-27): FFP TSS, TexGen & Material Color Source Semantics
#print axioms Dxmt9Semantics.Ffp.ffp_arg_flags_alpha_rep_then_comp
#print axioms Dxmt9Semantics.Ffp.ffp_all_26_texops_sound
#print axioms Dxmt9Semantics.Ffp.ffp_six_new_ops_distinct_from_arg1_fallback
#print axioms Dxmt9Semantics.Ffp.ffp_ttff_divisor_in_bounds
#print axioms Dxmt9Semantics.Ffp.ffp_material_source_exhaustive

-- Safe Intermediate Optimization & Reduction Soundness (R-VERIF-28)
#print axioms Dxmt9Semantics.Opt.swizzle_compose_exact
#print axioms Dxmt9Semantics.Opt.swizzle_id_exact
#print axioms Dxmt9Semantics.Opt.swizzle_writeMaskMerge_forwarding_sound
#print axioms Dxmt9Semantics.Opt.writeMaskMerge_reductions_exact
#print axioms Dxmt9Semantics.Opt.sampleTex_demanded_mask_sound
#print axioms Dxmt9Semantics.Opt.lb_transfer_functions_sound
#print axioms Dxmt9Semantics.Opt.buggy_unconditional_sqrt_lb_refuted
#print axioms Dxmt9Semantics.Opt.opt_unary_and_minmax_sound
#print axioms Dxmt9Semantics.Opt.opt_cmp_offset_fold_sound
#print axioms Dxmt9Semantics.Opt.opt_d3d9_mad_zero_sound
#print axioms Dxmt9Semantics.Opt.opt_ieee_mul_zero_unsound_refuted
#print axioms Dxmt9Semantics.Opt.opt_pow_strength_reduction_sound
#print axioms Dxmt9Semantics.Opt.buggy_unguarded_pow_negative_base_refuted
#print axioms Dxmt9Semantics.Opt.opt_lrp_endpoints_sound

-- R-VERIF-29: StateBlock Capture/Apply Set Algebra & D3D9 Default State
#print axioms Dxmt9Semantics.StateBlock.stateBlock_disposition_mapping
#print axioms Dxmt9Semantics.StateBlock.stateBlock_renderState_exact_counts
#print axioms Dxmt9Semantics.StateBlock.stateBlock_pixel_critical_states_included
#print axioms Dxmt9Semantics.StateBlock.stateBlock_vertex_critical_states_included
#print axioms Dxmt9Semantics.StateBlock.stateBlock_tss_exact_partition
#print axioms Dxmt9Semantics.StateBlock.stateBlock_sampler_disjoint_cover
#print axioms Dxmt9Semantics.StateBlock.stateBlock_category_partition
#print axioms Dxmt9Semantics.StateBlock.stateBlock_default_state_invariants
#print axioms Dxmt9Semantics.StateBlock.stateBlock_capture_apply_laws
#print axioms Dxmt9Semantics.StateBlock.buggy_pre_fix_stateblock_omissions_refuted

-- R-VERIF-30: FVF-to-VertexDeclaration Synthesis & Primitive Topology Algebra
#print axioms Dxmt9Semantics.FvfTopology.fvf_position_mask_distinguishes_xyzw_from_xyz
#print axioms Dxmt9Semantics.FvfTopology.fvf_texcoord_format_table_exact
#print axioms Dxmt9Semantics.FvfTopology.fvf_elements_contiguous_and_aligned
#print axioms Dxmt9Semantics.FvfTopology.fvf_xyzb_total_bytes_exact
#print axioms Dxmt9Semantics.FvfTopology.fvf_stride_and_xyzw_shift_exact
#print axioms Dxmt9Semantics.FvfTopology.primitive_vertex_count_zero_is_zero
#print axioms Dxmt9Semantics.FvfTopology.primitive_vertex_count_monotone_and_exact
#print axioms Dxmt9Semantics.FvfTopology.triangle_fan_expansion_bounds_and_distinct

-- R-VERIF-31: Direct AIR Cache Key Non-Interference & FP16 Promotion Soundness
#print axioms Dxmt9Semantics.AirCacheFp16.air_cache_key_non_interference
#print axioms Dxmt9Semantics.AirCacheFp16.buggy_fc_masks_fog_cache_collision_refuted
#print axioms Dxmt9Semantics.AirCacheFp16.half_sample_safe_excludes_precision_sensitive_samplers
#print axioms Dxmt9Semantics.AirCacheFp16.half_sample_safe_idempotent
#print axioms Dxmt9Semantics.AirCacheFp16.shadow_compare_implies_sampled_depth
#print axioms Dxmt9Semantics.AirCacheFp16.fc_alpha_test_sharing_sound
#print axioms Dxmt9Semantics.AirCacheFp16.bound_texture_mask_irrelevant_without_fallback
#print axioms Dxmt9Semantics.AirCacheFp16.legacy_texture_types_irrelevant_for_sm2_plus
#print axioms Dxmt9Semantics.AirCacheFp16.sm3_fog_irrelevant_for_air_cache

-- R-VERIF-32: FFP Vertex Lighting, Clip-Plane & Fog Precedence Semantics
#print axioms Dxmt9Semantics.FfpLighting.ffp_material_source_routing_exact
#print axioms Dxmt9Semantics.FfpLighting.ffp_pretransformed_bypasses_lighting
#print axioms Dxmt9Semantics.FfpLighting.ffp_clip_plane_dual_mask_agreement
#print axioms Dxmt9Semantics.FfpLighting.ffp_clip_min_collapse_exact
#print axioms Dxmt9Semantics.FfpLighting.ffp_clip_plane_covector_invariance
#print axioms Dxmt9Semantics.FfpLighting.ffp_fog_precedence_exact
#print axioms Dxmt9Semantics.FfpLighting.ffp_spot_cone_bounds
#print axioms Dxmt9Semantics.FfpLighting.ffp_safe_half_vector_nonzero

-- R-VERIF-33: Depth/Stencil, Two-Sided Stencil & Write-Predicate Soundness
#print axioms Dxmt9Semantics.DepthStencil.effective_two_sided_stencil_requires_cull_none
#print axioms Dxmt9Semantics.DepthStencil.buggy_twosided_stencil_ignores_cull_mode_refuted
#print axioms Dxmt9Semantics.DepthStencil.depth_disabled_forces_no_write_and_always_compare
#print axioms Dxmt9Semantics.DepthStencil.depth_stencil_translation_preserves_d3d9
#print axioms Dxmt9Semantics.DepthStencil.stencil_can_write_sound
#print axioms Dxmt9Semantics.DepthStencil.stencil_always_pass_sound
#print axioms Dxmt9Semantics.DepthStencil.invalid_stencil_op_zero_is_keep_and_depth_write_exact
#print axioms Dxmt9Semantics.DepthStencil.stencil_mask_truncation_8bit

-- R-VERIF-34: D3D9 Texture/Surface Byte Layout, Mip Halving & Sub-Rect Bounds
#print axioms Dxmt9Semantics.FormatLayout.mip_dim_positive_and_monotone
#print axioms Dxmt9Semantics.FormatLayout.compressed_block_geometry_exact
#print axioms Dxmt9Semantics.FormatLayout.format_row_pitch_divisible_and_positive
#print axioms Dxmt9Semantics.FormatLayout.format_slice_bytes_exact_and_positive
#print axioms Dxmt9Semantics.FormatLayout.compressed_volume_slice_pitch_uses_row_count
#print axioms Dxmt9Semantics.FormatLayout.lock_subrect_offset_in_bounds
#print axioms Dxmt9Semantics.FormatLayout.lock_subrect_full_rect_zero_offset
#print axioms Dxmt9Semantics.FormatLayout.uma_direct_upload_layout_agrees_with_core

-- R-VERIF-35: D3D9 Format Capabilities, CheckDeviceFormat & MSAA Soundness
#print axioms Dxmt9Semantics.FormatCaps.check_format_rt_implies_valid_metal_color
#print axioms Dxmt9Semantics.FormatCaps.check_format_ds_implies_metal_depth_aspect
#print axioms Dxmt9Semantics.FormatCaps.check_format_autogen_excludes_ds_compressed_f32_null
#print axioms Dxmt9Semantics.FormatCaps.check_format_post_ps_blend_excludes_g32_a32_null
#print axioms Dxmt9Semantics.FormatCaps.check_format_unsupported_always_rejected
#print axioms Dxmt9Semantics.FormatCaps.check_format_df_nvidia_policy_exact
#print axioms Dxmt9Semantics.FormatCaps.check_format_depth_as_texture_and_autogen_policy
#print axioms Dxmt9Semantics.FormatCaps.check_msaa_requires_rt_or_ds_and_supported_count

-- R-VERIF-36: D3D9 Shader Control Flow, defi/defb & IFC/BREAKC Parity
#print axioms Dxmt9Semantics.ShaderControlFlow.loop_count_clamp_bounds
#print axioms Dxmt9Semantics.ShaderControlFlow.loop_al_recurrence_exact
#print axioms Dxmt9Semantics.ShaderControlFlow.loop_execution_terminates_exact_iterations
#print axioms Dxmt9Semantics.ShaderControlFlow.defi_defb_static_overlay_precedence
#print axioms Dxmt9Semantics.ShaderControlFlow.bool_const_bitmask_roundtrip
#print axioms Dxmt9Semantics.ShaderControlFlow.ifc_compare_msl_air_extval_parity
#print axioms Dxmt9Semantics.ShaderControlFlow.buggy_fcmp_one_diverges_from_msl_ne_on_nan_refuted
#print axioms Dxmt9Semantics.ShaderControlFlow.compare_control_complement_laws
