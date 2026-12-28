import Dxmt9State

/-!
# Core-Only Axiom Audit for Tier 1a (`Dxmt9State`, R-VERIF-11.1..11.3)
-/

-- R-VERIF-11.1: Draw-Time Direct Binding Shadow
#print axioms Dxmt9State.BindingShadow.resetPass_matches_any_hw
#print axioms Dxmt9State.BindingShadow.resetPassPreserveMetal4Tables_sound
#print axioms Dxmt9State.BindingShadow.invalidateAuxFsSlot0_sound
#print axioms Dxmt9State.BindingShadow.decidePsoBind_sound
#print axioms Dxmt9State.BindingShadow.decideConstBind_sound
#print axioms Dxmt9State.BindingShadow.decideStreamBind_sound
#print axioms Dxmt9State.BindingShadow.decideVsBankBind_sound
#print axioms Dxmt9State.BindingShadow.decideRasterizerBindDelta_sound
#print axioms Dxmt9State.BindingShadow.decidePsoBindScalar_eq
#print axioms Dxmt9State.BindingShadow.decideConstSlotBindAction_eq
#print axioms Dxmt9State.BindingShadow.decideStreamSlotBindAction_eq
#print axioms Dxmt9State.BindingShadow.decideSimpleHandleSlotBind_vsBank_eq
#print axioms Dxmt9State.BindingShadow.decideRasterizerDeltaScalar_eq

-- R-VERIF-11.2: Direct PSO Memo
#print axioms Dxmt9State.PsoMemo.memo_empty_valid
#print axioms Dxmt9State.PsoMemo.memo_clear_valid
#print axioms Dxmt9State.PsoMemo.memo_insert_zero_noop
#print axioms Dxmt9State.PsoMemo.memo_insert_preserves_valid
#print axioms Dxmt9State.PsoMemo.memo_find_sound
#print axioms Dxmt9State.PsoMemo.psoMemoLookupWay_eq_find
#print axioms Dxmt9State.PsoMemo.psoMemoInsertTargetWay_zero_iff
#print axioms Dxmt9State.PsoMemo.ffpKeyCache_hit_refines_oracle
#print axioms Dxmt9State.PsoMemo.unified_memo_find_sound
#print axioms Dxmt9State.PsoMemo.unified_modes_never_collide
#print axioms Dxmt9State.PsoMemo.buggy_omitting_hasProgVs_in_ffp_ps_cache_refuted

-- R-VERIF-11.3: PE Constant Dirty-Mask & Chunk-Cut Settlement
#print axioms Dxmt9State.ConstDirty.constInv_init
#print axioms Dxmt9State.ConstDirty.markDirtyRange_preserves_inv
#print axioms Dxmt9State.ConstDirty.clearDirtyRange_preserves_inv
#print axioms Dxmt9State.ConstDirty.dirtyRangeBelow_sound
