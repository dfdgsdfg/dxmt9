import Dxmt9Formal

/-!
# Core-Only Axiom Audit for Tier 1b, Tier 2 & Tier 3 (`Dxmt9Formal`, R-VERIF-12..16)
-/

-- Tier 1b (R-VERIF-12): Pass Store Elision & TBDR Barriers
#print axioms Dxmt9Pass.subresourceBitIndex_lt_64
#print axioms Dxmt9Pass.subresourceBitIndex_injective
#print axioms Dxmt9Pass.subresourceMask_fail_closed
#print axioms Dxmt9Pass.barrier_no_cross_producer_clobber
#print axioms Dxmt9Pass.barrier_monotone
#print axioms Dxmt9Pass.barrier_satisfies_target
#print axioms Dxmt9Pass.raw_waw_require_device_visibility
#print axioms Dxmt9Pass.dontCare_load_refines_load
#print axioms Dxmt9Pass.dontCare_store_refines_before_clear
#print axioms Dxmt9Pass.subpassReplayGate_query_always_blocks
#print axioms Dxmt9Pass.subpassReplayGate_uma_without_ring_blocks
#print axioms Dxmt9Pass.subpassReplayGate_uma_with_ring_allows_no_hoist
#print axioms Dxmt9Pass.inOrder_split_preserves_cursor_order
#print axioms Dxmt9Pass.alphaTestIsAlwaysPass_sound
#print axioms Dxmt9Pass.stencilTestIsAlwaysPass_sound
#print axioms Dxmt9Pass.blendIsOpaqueOverwrite_sound
#print axioms Dxmt9Pass.dontCare_store_refines_before_fullscreen_overwrite
#print axioms Dxmt9Pass.isSatisfiedScalar_eq

-- Tier 2a (R-VERIF-13): Resource Lifetime, Replay Waterline, Slot Table & Warm Pin
#print axioms Dxmt9Lifetime.markStampUpper_monotone
#print axioms Dxmt9Lifetime.canReclaimRecord_sound
#print axioms Dxmt9Lifetime.isResourceRetired_sound
#print axioms Dxmt9Lifetime.canReclaimRetiredRecord_sound
#print axioms Dxmt9Lifetime.waterline_init_inv
#print axioms Dxmt9Lifetime.waterline_beginToken_inv
#print axioms Dxmt9Lifetime.waterline_endToken_inv
#print axioms Dxmt9Lifetime.waterline_unretired_is_resident
#print axioms Dxmt9Lifetime.warmPin_eviction_safe
#print axioms Dxmt9Lifetime.slotFree_invalidates_old_gen
#print axioms Dxmt9Lifetime.readbackStagingBucketBytes_zero_or_oversized
#print axioms Dxmt9Lifetime.readbackStagingBucketBytes_sound
#print axioms Dxmt9Lifetime.readbackStagingBucketBytes_monotone
#print axioms Dxmt9Lifetime.readbackStagingSlotCanReuse_sound
#print axioms Dxmt9Lifetime.readbackStagingReleaseNextState_failClosed
#print axioms Dxmt9Lifetime.readbackStagingCanReclaimRetired_sound
#print axioms Dxmt9Lifetime.readbackStagingCanEvictSlot_sound
#print axioms Dxmt9Lifetime.readbackStagingFitsBudget_bounds
#print axioms Dxmt9Lifetime.readbackSourceResidencyMode_view_transient

-- Tier 2b (R-VERIF-14): Query Lifecycle, Replay Receipt & PE Stall Hints
#print axioms Dxmt9Query.classifyReplayReceipt_ready_iff
#print axioms Dxmt9Query.classifyReplayReceipt_terminal_failed
#print axioms Dxmt9Query.classifyReplayReceipt_superseded_of_newer_issue
#print axioms Dxmt9Query.sumSamples_append
#print axioms Dxmt9Query.peQueryStall_disabled_never_hints
#print axioms Dxmt9Query.peQueryStall_epochChange_never_hints
#print axioms Dxmt9Query.peQueryStall_notePending_preserves_older_bits
#print axioms Dxmt9Query.peOcclusionBudget_spent_blocks_rearm
#print axioms Dxmt9Query.peQueryStallOnEndDecision_eq
#print axioms Dxmt9Query.peQueryStallNotePendingMask_eq
#print axioms Dxmt9Query.peOcclusionBudgetOnQualifiedEndStep_eq
#print axioms Dxmt9Query.peOcclusionBudgetBeforeDrawStep_eq

-- Tier 2c (R-VERIF-15): PE↔Unix V2 Chunk Validator Geometry
#print axioms Dxmt9Wire.validateChunkGeometry_sound
#print axioms Dxmt9Wire.validateRecordSlice_in_bounds
#print axioms Dxmt9Wire.validateSectionSlice_in_bounds
#print axioms Dxmt9Wire.validatePayloadFirstGeometry_sound
#print axioms Dxmt9Wire.validateRecordSlice_in_bounds_payloadFirst
#print axioms Dxmt9Wire.validateSectionSliceWithHeader_zero_eq
#print axioms Dxmt9Wire.validateSectionSliceWithHeader_in_bounds
#print axioms Dxmt9Wire.validateSectionSliceWithHeader_in_bounds_payloadFirst
#print axioms Dxmt9Wire.validateRecordSliceU64_eq
#print axioms Dxmt9Wire.validateSectionSliceU64_eq

-- Tier 3 (R-VERIF-16): Shader Cache Axes, Direct Constant Banks & Backend/FFP Gating
#print axioms Dxmt9ShaderPolicy.airCacheAxes_halfSampleSafe_disjoint
#print axioms Dxmt9ShaderPolicy.airCacheAxes_legacyTypes_gated
#print axioms Dxmt9ShaderPolicy.vsDirectBank_bijection
#print axioms Dxmt9ShaderPolicy.vsDirectBank_slots_pairwise_distinct
#print axioms Dxmt9ShaderPolicy.vsDirectBank_slots_disjoint_fixed
#print axioms Dxmt9ShaderPolicy.decideVsBankUpload_never_skips_stale
#print axioms Dxmt9ShaderPolicy.backend_key_isolates_msl_and_air
#print axioms Dxmt9ShaderPolicy.ps3_ffp_fog_always_off

-- Safe Reductions (Part A: Trace/Pass/Barrier Reductions & Part B: 1-Minimal Shrinker)
#print axioms Dxmt9Reduction.TraceReduction.shadow_trace_reduction_sound
#print axioms Dxmt9Reduction.TraceReduction.shadow_trace_reduction_non_expanding
#print axioms Dxmt9Reduction.TraceReduction.coalesceConstWrites_sound
#print axioms Dxmt9Reduction.TraceReduction.coalesceConstWrites_length_le
#print axioms Dxmt9Reduction.TraceReduction.uploadTrimmedElided_preserves_used_reads
#print axioms Dxmt9Reduction.PassReduction.isDeadAfter_sound
#print axioms Dxmt9Reduction.PassReduction.storeElision_backward_dead_sound
#print axioms Dxmt9Reduction.PassReduction.independent_blit_hoist_sound
#print axioms Dxmt9Reduction.PassReduction.consecutive_fullClear_elision_sound
#print axioms Dxmt9Reduction.PassReduction.fuse_clear_into_pass_sound
#print axioms Dxmt9Reduction.PassReduction.rewritePassOnce_sound
#print axioms Dxmt9Reduction.PassReduction.elideDeadStores_sound
#print axioms Dxmt9Reduction.PassReduction.reducePassPlan_sound
#print axioms Dxmt9Reduction.PassReduction.reducePassPlan_length_le
#print axioms Dxmt9Reduction.PassReduction.stepBarrierElided_covers_hazard
#print axioms Dxmt9Reduction.Shrinker.deleteChunk_length_lt
#print axioms Dxmt9Reduction.Shrinker.ddminCandidates_all_shorter
#print axioms Dxmt9Reduction.Shrinker.shrinkStep_sound
#print axioms Dxmt9Reduction.Shrinker.shrinkToFixpoint_preserves_witness
#print axioms Dxmt9Reduction.Shrinker.shrinkToFixpoint_one_minimal
#print axioms Dxmt9Reduction.Shrinker.shrinkToFixpoint_pair_minimal
#print axioms Dxmt9Reduction.FiniteBounds.ring_active_window_slot_injective
#print axioms Dxmt9Reduction.FiniteBounds.waterline_ring256_window_no_alias
#print axioms Dxmt9Reduction.FiniteBounds.fastNoStencilDss_bijective_on_canonical
#print axioms Dxmt9Reduction.FiniteBounds.packSamplerTuple_injective
#print axioms Dxmt9Reduction.FiniteBounds.packPsoBlendWord_injective
#print axioms Dxmt9Reduction.FiniteBounds.renderBits_lut_eq_switch
