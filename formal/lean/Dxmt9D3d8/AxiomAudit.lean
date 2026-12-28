import Dxmt9D3d8

/-!
# Core-Only Axiom Audit for D3D8 Formal Models (`Dxmt9D3d8`, `F-D3D8-1.1`–`1.4`)
-/

-- F-D3D8-1.1: D3DVSD declaration parser & vs_1_1 DCL synthesis
#print axioms Dxmt9D3d8.Decl.skip_bytes_exact
#print axioms Dxmt9D3d8.Decl.skip_token_advances_exact_4n
#print axioms Dxmt9D3d8.Decl.buggy_skip_bytes_refuted
#print axioms Dxmt9D3d8.Decl.reg_bitfield_roundtrip
#print axioms Dxmt9D3d8.Decl.buggy_reg_shifts_refuted
#print axioms Dxmt9D3d8.Decl.const_payload_truncated_rejected
#print axioms Dxmt9D3d8.Decl.const_payload_skipped_cleanly
#print axioms Dxmt9D3d8.Decl.stream_tess_and_reserved_rejected
#print axioms Dxmt9D3d8.Decl.d3dvsde_usage_total_on_valid
#print axioms Dxmt9D3d8.Decl.d3dvsde_usage_injective
#print axioms Dxmt9D3d8.Decl.synthesize_dcl_header_length
#print axioms Dxmt9D3d8.Decl.synthesize_vs11_preserves_body

-- F-D3D8-1.2: Shader handles & StateBlock shadow semantics
#print axioms Dxmt9D3d8.HandleStateBlock.allocVsHandle_nonzero
#print axioms Dxmt9D3d8.HandleStateBlock.allocVsHandle_bit0_set
#print axioms Dxmt9D3d8.HandleStateBlock.allocVsHandle_injective
#print axioms Dxmt9D3d8.HandleStateBlock.allocVsHandle_disjoint_from_fvf
#print axioms Dxmt9D3d8.HandleStateBlock.buggy_threshold_fvf_refuted
#print axioms Dxmt9D3d8.HandleStateBlock.delete_active_vs_clears_binding
#print axioms Dxmt9D3d8.HandleStateBlock.delete_fvf_rejected
#print axioms Dxmt9D3d8.HandleStateBlock.applyStateBlock_all_restores_exact
#print axioms Dxmt9D3d8.HandleStateBlock.capture_then_apply_roundtrip
#print axioms Dxmt9D3d8.HandleStateBlock.allocSbToken_nonzero
#print axioms Dxmt9D3d8.HandleStateBlock.allocSbToken_injective
#print axioms Dxmt9D3d8.HandleStateBlock.sbTokenToSlot_roundtrip
#print axioms Dxmt9D3d8.HandleStateBlock.sbTokenToSlot_zero_none
#print axioms Dxmt9D3d8.HandleStateBlock.st_sb_borrow_preserves_alive_and_refs
#print axioms Dxmt9D3d8.HandleStateBlock.mt_sb_pin_delete_release_conserves_refs
#print axioms Dxmt9D3d8.HandleStateBlock.mt_sb_unpinned_concurrent_delete_uaf_refuted

-- F-D3D8-1.3: Stateless TSS/RS/PP/Caps/CopyRects/SetRT translation
#print axioms Dxmt9D3d8.StateTranslate.sdk_version_debug_bit_invariant
#print axioms Dxmt9D3d8.StateTranslate.sdk_version_accepts_80_and_81
#print axioms Dxmt9D3d8.StateTranslate.whql_involution
#print axioms Dxmt9D3d8.StateTranslate.tss_sampler_roundtrip
#print axioms Dxmt9D3d8.StateTranslate.sampler_tss_roundtrip
#print axioms Dxmt9D3d8.StateTranslate.obsolete_rs_shadowed_not_forwarded
#print axioms Dxmt9D3d8.StateTranslate.pp8_never_emits_copy_vsync
#print axioms Dxmt9D3d8.StateTranslate.pp8_zero_multisample_quality
#print axioms Dxmt9D3d8.StateTranslate.pp8_fullscreen_copy_vsync_forces_interval_one
#print axioms Dxmt9D3d8.StateTranslate.buggy_pp8_copy_vsync_refuted
#print axioms Dxmt9D3d8.StateTranslate.caps8_clamps_versions_const_and_autogen
#print axioms Dxmt9D3d8.StateTranslate.set_rt_null_preserves_rt
#print axioms Dxmt9D3d8.StateTranslate.copy_rects_dispatch_exact
#print axioms Dxmt9D3d8.StateTranslate.fused_two_step_short_circuits_on_first_failure
#print axioms Dxmt9D3d8.StateTranslate.fused_set_rt_ds_equiv_two_step

-- F-D3D8-1.4: Wrapper identity cache & inner D3D9 refcount conservation
#print axioms Dxmt9D3d8.WrapperCache.inv_init
#print axioms Dxmt9D3d8.WrapperCache.inv_preserved_wrapGet
#print axioms Dxmt9D3d8.WrapperCache.inv_preserved_addRef
#print axioms Dxmt9D3d8.WrapperCache.inv_preserved_release
#print axioms Dxmt9D3d8.WrapperCache.cache_hit_always_alive
#print axioms Dxmt9D3d8.WrapperCache.inner_refcount_conserved
#print axioms Dxmt9D3d8.WrapperCache.buggy_release_controls_refuted
#print axioms Dxmt9D3d8.WrapperCache.inv_preserved_adoptNew
#print axioms Dxmt9D3d8.WrapperCache.adoptNew_oom_releases_inner
#print axioms Dxmt9D3d8.WrapperCache.buggy_adopt_extra_addref_violates_inv
#print axioms Dxmt9D3d8.WrapperCache.pinnedInv_init
#print axioms Dxmt9D3d8.WrapperCache.pinnedInv_preserved_wrapGet
#print axioms Dxmt9D3d8.WrapperCache.pinnedInv_preserved_addRef
#print axioms Dxmt9D3d8.WrapperCache.pinnedInv_preserved_release
#print axioms Dxmt9D3d8.WrapperCache.pinnedInv_preserved_unpin
#print axioms Dxmt9D3d8.WrapperCache.pinned_release_zero_keeps_alive_and_frees_inner
#print axioms Dxmt9D3d8.WrapperCache.pinned_unpin_after_zero_reclaims_all
#print axioms Dxmt9D3d8.WrapperCache.buggy_pinned_controls_violate_inv
