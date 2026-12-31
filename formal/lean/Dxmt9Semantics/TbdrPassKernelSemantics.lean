import Dxmt9Semantics.ApiConstants

/-!
# TBDR Pass-Coalescing, Store-Elision & Barrier Sync Decision Kernel (`R-VERIF-12`, `R-BACK-46`)

Pure total decision functions and core-only theorems reflected directly into
`src/dxmt9/metal_base/generated/dxmt9_state_tables.generated.hpp` and bound by
`src/dxmt9/metal/dxmt9_direct_wire_predicates.hpp` and
`src/dxmt9/metal/dxmt9_tbdr_barrier_tracker.hpp`:

1. `canCoalescePendingClear` — full-attachment clear coalescing eligibility.
2. `computePassCloseDiscardAspects` — safe Depth/Stencil `MTLStoreActionDontCare`
   elision when closing a render pass directly into a full clear.
3. `mustFlushPendingClearBefore` — pending-clear flush obligation across pass,
   barrier, surface-op, readback, present, and chunk-end events.
4. `decideTbdrBarrierSync` — Apple Silicon TBDR RAW/WAW device-visibility vs
   WAR execution-only barrier synthesis.
-/

namespace Dxmt9Semantics.TbdrPassKernel

open Dxmt9Semantics.ApiConstants

inductive PendingClearFlushReason where
  | compatibleDraw
  | compatibleClear
  | renderTargetSwitch
  | barrier
  | surfaceOp
  | readback
  | present
  | incompatiblePartialClear
  | chunkEnd
  deriving DecidableEq, Repr

def PendingClearFlushReason.ofNat? : Nat → Option PendingClearFlushReason
  | 0 => some .compatibleDraw
  | 1 => some .compatibleClear
  | 2 => some .renderTargetSwitch
  | 3 => some .barrier
  | 4 => some .surfaceOp
  | 5 => some .readback
  | 6 => some .present
  | 7 => some .incompatiblePartialClear
  | 8 => some .chunkEnd
  | _ => none

/-- Full-attachment clear coalescing eligibility (`dxmt9_direct_wire_predicates.hpp`). -/
def canCoalescePendingClear
    (rectCount : Nat)
    (scissorEnabled scissorCovers viewportCovers : Bool)
    (requestedAspects backingPresentAspects : Nat)
    (activePassOpen preservesUncleared : Bool) : Bool :=
  (rectCount == 0) &&
  (!scissorEnabled || scissorCovers) &&
  viewportCovers &&
  (requestedAspects != 0) &&
  (requestedAspects ≤ 7) &&
  ((requestedAspects &&& backingPresentAspects) == requestedAspects) &&
  !activePassOpen &&
  preservesUncleared

/-- Safe Depth(2) / Stencil(4) store-discard aspects when closing a pass into a full clear. -/
def computePassCloseDiscardAspects
    (sameNonNullDs : Bool)
    (viewportCovers scissorEnabled scissorCovers preservesUncleared : Bool)
    (requestedAspects backingPresentAspects clearRectCount : Nat) : Nat :=
  if !sameNonNullDs || clearRectCount != 0 || !viewportCovers ||
     (scissorEnabled && !scissorCovers) || !preservesUncleared then
    0
  else
    (requestedAspects &&& backingPresentAspects) &&& 6

/-- Pending-clear flush obligation before an incoming render-graph event. -/
def mustFlushPendingClearBefore
    (reason : PendingClearFlushReason)
    (hasPendingClear preservedAttachment : Bool) : Bool :=
  if !hasPendingClear then
    false
  else
    match reason with
    | .compatibleDraw | .compatibleClear => false
    | .chunkEnd => preservedAttachment
    | _ => true

def mustFlushPendingClearBeforeOrd
    (reasonCode : Nat) (hasPendingClear preservedAttachment : Bool) : Bool :=
  if !hasPendingClear then
    false
  else if reasonCode == 0 || reasonCode == 1 then
    false
  else if reasonCode == 8 then
    preservedAttachment
  else
    true

structure TbdrBarrierDecision where
  waitNeeded : Bool
  needsDeviceVisibility : Bool
  deriving DecidableEq, Repr

/-- Pure Apple Silicon TBDR epoch barrier decision:
    RAW/WAW (`isWriteHazard = true`) requires device visibility whenever unwaited;
    WAR (`isWriteHazard = false`) is execution-only (`needsDeviceVisibility = false`). -/
def decideTbdrBarrierSync (hazardEpoch waitedEpoch : Nat) (isWriteHazard : Bool) :
    TbdrBarrierDecision :=
  let wait := hazardEpoch > waitedEpoch
  { waitNeeded := wait, needsDeviceVisibility := wait && isWriteHazard }

-- ============================================================================
-- Core-Only Theorems (10 theorems, zero axioms outside Lean core)
-- ============================================================================

theorem canCoalescePendingClear_requires_closed_pass
    (rectCount req back : Nat)
    (scEn scCov vpCov pres : Bool) :
    canCoalescePendingClear rectCount scEn scCov vpCov req back true pres = false := by
  simp [canCoalescePendingClear]

theorem canCoalescePendingClear_requires_zero_rects
    (rectCount req back : Nat)
    (scEn scCov vpCov act pres : Bool)
    (h : rectCount ≠ 0) :
    canCoalescePendingClear rectCount scEn scCov vpCov req back act pres = false := by
  have hbeq : (rectCount == 0) = false := beq_false_of_ne h
  simp [canCoalescePendingClear, hbeq]

theorem canCoalescePendingClear_requires_backing_and_bounds
    (rectCount req back : Nat)
    (scEn scCov vpCov act pres : Bool)
    (h : canCoalescePendingClear rectCount scEn scCov vpCov req back act pres = true) :
    rectCount = 0 ∧ req ≠ 0 ∧ req ≤ 7 ∧ (req &&& back) = req ∧ act = false ∧ pres = true := by
  simp only [canCoalescePendingClear, Bool.and_eq_true, Bool.not_eq_true',
             beq_iff_eq, bne_iff_ne, decide_eq_true_eq] at h
  exact ⟨h.1.1.1.1.1.1.1, h.1.1.1.1.2, h.1.1.1.2, h.1.1.2, h.1.2, h.2⟩

theorem computePassCloseDiscardAspects_subset_ds
    (sameDs vpCov scEn scCov pres : Bool)
    (req back rects : Nat) :
    computePassCloseDiscardAspects sameDs vpCov scEn scCov pres req back rects ≤ 6 := by
  unfold computePassCloseDiscardAspects
  split
  · omega
  · exact Nat.and_le_right

theorem computePassCloseDiscardAspects_zero_on_partial_rect
    (sameDs vpCov scEn scCov pres : Bool)
    (req back rects : Nat)
    (h : rects ≠ 0) :
    computePassCloseDiscardAspects sameDs vpCov scEn scCov pres req back rects = 0 := by
  have hne : (rects != 0) = true := bne_iff_ne.mpr h
  simp [computePassCloseDiscardAspects, hne]

theorem computePassCloseDiscardAspects_zero_on_mismatched_ds
    (vpCov scEn scCov pres : Bool)
    (req back rects : Nat) :
    computePassCloseDiscardAspects false vpCov scEn scCov pres req back rects = 0 := by
  simp [computePassCloseDiscardAspects]

theorem mustFlushPendingClearBefore_false_without_pending
    (reason : PendingClearFlushReason) (pres : Bool) :
    mustFlushPendingClearBefore reason false pres = false := by
  simp [mustFlushPendingClearBefore]

theorem mustFlushPendingClearBefore_hazard_events_always_flush
    (pres : Bool) :
    mustFlushPendingClearBefore .renderTargetSwitch true pres = true ∧
    mustFlushPendingClearBefore .barrier true pres = true ∧
    mustFlushPendingClearBefore .surfaceOp true pres = true ∧
    mustFlushPendingClearBefore .readback true pres = true ∧
    mustFlushPendingClearBefore .present true pres = true ∧
    mustFlushPendingClearBefore .incompatiblePartialClear true pres = true := by
  cases pres <;> decide

theorem decideTbdrBarrierSync_write_requires_visibility
    (hz wt : Nat) :
    (decideTbdrBarrierSync hz wt true).waitNeeded = decide (hz > wt) ∧
    (decideTbdrBarrierSync hz wt true).needsDeviceVisibility = decide (hz > wt) := by
  simp [decideTbdrBarrierSync]

theorem decideTbdrBarrierSync_war_is_exec_only
    (hz wt : Nat) :
    (decideTbdrBarrierSync hz wt false).waitNeeded = decide (hz > wt) ∧
    (decideTbdrBarrierSync hz wt false).needsDeviceVisibility = false := by
  simp [decideTbdrBarrierSync]

-- ============================================================================
-- Stage 1a: Deferred Texture Hazard 5-Bitmask FSM (`draw.mm` / `pass.mm`)
-- ============================================================================

def kTbdrAllTexSlotsMask : Nat := 0xfffff

def tbdrEffectiveTexDirtyMask (texDirtyMask activeFusedMask : Nat) : Nat :=
  texDirtyMask ||| activeFusedMask

def tbdrNeedSampledMask
    (pendingTexMask pendingSampMask deferredHazardMask : Nat) : Bool :=
  (pendingTexMask != 0) || (pendingSampMask != 0) || (deferredHazardMask != 0)

def tbdrEffectiveSampledMask (rawSampledMask activeFusedMask : Nat) : Nat :=
  rawSampledMask &&& (kTbdrAllTexSlotsMask ^^^ (activeFusedMask &&& kTbdrAllTexSlotsMask))

def tbdrSuppressUnusedAlias
    (isFusedSlot isSampled hasActiveWrites hasRawHazard : Bool) : Bool :=
  isFusedSlot || (!isSampled && hasActiveWrites && hasRawHazard)

def tbdrShouldDeferTexHazard
    (isSampled isWritable hasUnwaitedWrite : Bool) : Bool :=
  !isSampled && (isWritable || hasUnwaitedWrite)

def tbdrRevalidateMaskOnPassTransition
    (curRevalidateMask suppressedAliasMask boundWritableMask : Nat) : Nat :=
  curRevalidateMask ||| suppressedAliasMask ||| boundWritableMask

def tbdrConsumeDeferredHazardSlots (deferredHazardMask sampledMask : Nat) : Nat :=
  deferredHazardMask &&& sampledMask

def tbdrRemainingDeferredHazardMask (deferredHazardMask sampledMask : Nat) : Nat :=
  deferredHazardMask &&& (kTbdrAllTexSlotsMask ^^^ (sampledMask &&& kTbdrAllTexSlotsMask))

theorem tbdr_fused_slot_always_suppressed
    (isSampled hasActiveWrites hasRawHazard : Bool) :
    tbdrSuppressUnusedAlias true isSampled hasActiveWrites hasRawHazard = true := by
  rfl

theorem tbdr_unsampled_active_alias_always_suppressed (isFused : Bool) :
    tbdrSuppressUnusedAlias isFused false true true = true := by
  cases isFused <;> rfl

theorem tbdr_deferred_hazard_consumed_on_sample
    (deferred sampled i : Nat) (hi : i < 20)
    (hd : deferred.testBit i = true) (hs : sampled.testBit i = true) :
    (tbdrConsumeDeferredHazardSlots deferred sampled).testBit i = true ∧
    (tbdrRemainingDeferredHazardMask deferred sampled).testBit i = false := by
  have hall : kTbdrAllTexSlotsMask.testBit i = true := by
    have : ∀ k : Fin 20, kTbdrAllTexSlotsMask.testBit k.val = true := by decide
    exact this ⟨i, hi⟩
  constructor
  · simp [tbdrConsumeDeferredHazardSlots, Nat.testBit_and, hd, hs]
  · simp [tbdrRemainingDeferredHazardMask, Nat.testBit_and, Nat.testBit_xor, hall, hd, hs]

theorem tbdr_pass_transition_revalidates_suppressed_and_writable
    (cur sup w i : Nat) :
    (sup.testBit i = true →
      (tbdrRevalidateMaskOnPassTransition cur sup w).testBit i = true) ∧
    (w.testBit i = true →
      (tbdrRevalidateMaskOnPassTransition cur sup w).testBit i = true) := by
  constructor <;> intro h <;> simp [tbdrRevalidateMaskOnPassTransition, Nat.testBit_or, h]

theorem buggy_omitting_deferred_hazard_check_misses_raw_refuted :
    let deferred := 1 <<< 3
    let sampled := 1 <<< 3
    tbdrNeedSampledMask 0 0 deferred = true ∧
    tbdrShouldDeferTexHazard false true false = true ∧
    tbdrConsumeDeferredHazardSlots deferred sampled = (1 <<< 3) ∧
    tbdrRemainingDeferredHazardMask deferred sampled = 0 ∧
    (((0 != 0 || 0 != 0) : Bool) = false) := by
  decide

-- ============================================================================
-- Stage 1b: `depthAliasGroupId` Aliasing Equivalence Class (`pass.mm`)
-- ============================================================================

def resolveSurfaceOwningTexId
    (handle : Nat) (isNullRtNoTex : Bool)
    (surfDepthAliasGroupId aliasTextureId aliasTexDepthGroupId selfTexDepthGroupId : Nat) :
    Nat :=
  if handle == 0 || isNullRtNoTex then 0
  else if surfDepthAliasGroupId != 0 then surfDepthAliasGroupId
  else if aliasTextureId != 0 then
    if aliasTexDepthGroupId != 0 then aliasTexDepthGroupId else aliasTextureId
  else if selfTexDepthGroupId != 0 then selfTexDepthGroupId
  else handle

def resolveSampledTexOwningId (texHandle selfTexDepthGroupId : Nat) : Nat :=
  if texHandle == 0 then 0
  else if selfTexDepthGroupId != 0 then selfTexDepthGroupId
  else texHandle

theorem depth_alias_group_surface_and_sampled_agree
    (surfH texH groupId : Nat) (hS : surfH ≠ 0) (hT : texH ≠ 0) (hG : groupId ≠ 0) :
    resolveSurfaceOwningTexId surfH false 0 texH groupId 0 =
      resolveSampledTexOwningId texH groupId := by
  have hsB : (surfH == 0) = false := beq_false_of_ne hS
  have htB : (texH == 0) = false := beq_false_of_ne hT
  have hgB : (groupId != 0) = true := bne_iff_ne.mpr hG
  simp [resolveSurfaceOwningTexId, resolveSampledTexOwningId, hsB, htB, hgB, hT]

theorem depth_alias_group_distinct_handles_collapse
    (h1 h2 groupId : Nat) (hn1 : h1 ≠ 0) (hn2 : h2 ≠ 0) (hG : groupId ≠ 0) :
    resolveSurfaceOwningTexId h1 false groupId 0 0 0 =
      resolveSurfaceOwningTexId h2 false groupId 0 0 0 := by
  have b1 : (h1 == 0) = false := beq_false_of_ne hn1
  have b2 : (h2 == 0) = false := beq_false_of_ne hn2
  have hg : (groupId != 0) = true := bne_iff_ne.mpr hG
  simp [resolveSurfaceOwningTexId, b1, b2, hg]

theorem buggy_owning_id_ignoring_depth_alias_group_refuted :
    let grp := (1 <<< 62) + 7
    let surfA := 101
    let surfB := 202
    resolveSurfaceOwningTexId surfA false grp 0 0 0 =
      resolveSurfaceOwningTexId surfB false grp 0 0 0 ∧
    surfA ≠ surfB := by
  decide

-- ============================================================================
-- Stage 1c: `CbHazardTracker` Core Kernels (`dxmt9_tbdr_barrier_tracker.hpp`)
-- ============================================================================

def kTbdrAllSubresourcesMask : Nat := 18446744073709551615

def tbdrSubresourceMask (mipLevel slice : Nat) : Nat :=
  if slice < 6 && mipLevel < 10 then
    1 <<< (slice * 10 + mipLevel)
  else if slice == 0 && mipLevel >= 10 && mipLevel < 14 then
    1 <<< (50 + mipLevel)
  else
    kTbdrAllSubresourcesMask

def tbdrNextWaitedExecEpoch
    (curWaitedExec currentEpoch : Nat)
    (waitNeeded consumerMatches producerMatches : Bool) : Nat :=
  if waitNeeded && consumerMatches && producerMatches && currentEpoch > curWaitedExec then
    currentEpoch
  else
    curWaitedExec

def tbdrNextWaitedDeviceVisEpoch
    (curWaitedDevVis currentEpoch : Nat)
    (waitNeeded consumerMatches producerMatches needsDeviceVis deviceVisProdMatches : Bool) :
    Nat :=
  if waitNeeded && consumerMatches && producerMatches &&
     needsDeviceVis && deviceVisProdMatches && currentEpoch > curWaitedDevVis then
    currentEpoch
  else
    curWaitedDevVis

def tbdrFenceSlotForEpoch (epoch : Nat) : Nat :=
  epoch &&& 127

def tbdrCanUseSingleFenceForWrite
    (fencePoolEnabled writeMultiDisjoint : Bool)
    (slotEpoch eventEpoch slotStages prodMask : Nat) : Bool :=
  fencePoolEnabled && !writeMultiDisjoint && eventEpoch != 0 &&
  slotEpoch == eventEpoch && (slotStages &&& prodMask) == prodMask

theorem tbdr_subresource_mask_fail_closed (mip slice : Nat)
    (h1 : ¬(slice < 6 ∧ mip < 10)) (h2 : ¬(slice = 0 ∧ mip ≥ 10 ∧ mip < 14)) :
    tbdrSubresourceMask mip slice = kTbdrAllSubresourcesMask := by
  unfold tbdrSubresourceMask
  have b1 : (decide (slice < 6) && decide (mip < 10)) = false := by
    by_cases hs : slice < 6
    · have hm : ¬(mip < 10) := fun hm => h1 ⟨hs, hm⟩
      simp [hs, hm]
    · simp [hs]
  have b2 : (slice == 0 && decide (mip ≥ 10) && decide (mip < 14)) = false := by
    by_cases hz : slice = 0
    · by_cases hge : mip ≥ 10
      · have hlt : ¬(mip < 14) := fun hlt => h2 ⟨hz, hge, hlt⟩
        simp [hz, hge, hlt]
      · simp [hz, hge]
    · simp [hz]
  simp [b1, b2]

theorem tbdr_war_barrier_never_advances_device_vis
    (curWaited curEp : Nat) (waitNeeded cMatch pMatch devProdMatch : Bool) :
    tbdrNextWaitedDeviceVisEpoch curWaited curEp waitNeeded cMatch pMatch false devProdMatch =
      curWaited := by
  simp [tbdrNextWaitedDeviceVisEpoch]

theorem tbdr_multi_disjoint_write_blocks_single_fence
    (poolEn : Bool) (slotEp evEp slotSt prodM : Nat) :
    tbdrCanUseSingleFenceForWrite poolEn true slotEp evEp slotSt prodM = false := by
  simp [tbdrCanUseSingleFenceForWrite]

-- ============================================================================
-- Stage 1d: D3D9-Discard-Only Cross-Frame Elision Policy (`R1` / `F1`)
-- ============================================================================

/-- Cross-frame / present-boundary store elision is authorized strictly from
    explicit D3D9 discardability on depth-stencil surfaces in TBDR mode
    (`0x6 = depth | stencil`), never from speculative clear-first history. -/
def d3d9CrossFrameDiscardMask (isTbdr isDepthStencil isDiscardable : Bool) : Nat :=
  if isTbdr && isDepthStencil && isDiscardable then 6 else 0

theorem d3d9_cross_frame_discard_requires_explicit_discardable
    (isTbdr isDepthStencil isDiscardable : Bool)
    (h : !isTbdr || !isDepthStencil || !isDiscardable) :
    d3d9CrossFrameDiscardMask isTbdr isDepthStencil isDiscardable = 0 := by
  cases isTbdr <;> cases isDepthStencil <;> cases isDiscardable <;> simp_all [d3d9CrossFrameDiscardMask]

theorem d3d9_cross_frame_discard_never_includes_color
    (isTbdr isDepthStencil isDiscardable : Bool) :
    (d3d9CrossFrameDiscardMask isTbdr isDepthStencil isDiscardable &&& 1) = 0 := by
  cases isTbdr <;> cases isDepthStencil <;> cases isDiscardable <;> decide

/-- Negative control (`R1` / `F1`): speculative clear-first history (`streak = 3`,
    `everReadBeforeClear = false`) wrongly permits store elision on a
    non-discardable surface that is subsequently read before clear on frame 4. -/
theorem buggy_history_based_cross_frame_elision_refuted :
    let streak := 3
    let everReadBeforeClear := false
    let isDiscardable := false
    let buggyEligible := !everReadBeforeClear && streak >= 3
    let safeMask := d3d9CrossFrameDiscardMask true true isDiscardable
    buggyEligible = true ∧ safeMask = 0 := by
  decide

-- ============================================================================
-- Track 1: Coalesced Compute/Blit Intra-Barrier FSM (`dxmt9_direct_metal_ops.mm`)
-- ============================================================================

def computeEffectiveSubresourceMask (subMask : Nat) : Nat :=
  if subMask != 0 then subMask else kTbdrAllSubresourcesMask

def computeSubresourceOverlaps (entryId queryId entryMask queryMask : Nat) : Bool :=
  entryId != 0 && entryId == queryId && (entryMask &&& queryMask) != 0

/-- `0 = None`, `1 = WAR (VisibilityNone)`, `2 = RAW/WAW (VisibilityDevice)`. -/
def computeIntraBarrierKind (rawOrWaw warOverlap : Bool) : Nat :=
  if rawOrWaw then 2 else if warOverlap then 1 else 0

def computeClearWrittenAfterBarrier (barrierKind : Nat) : Bool :=
  barrierKind == 2

def computeClearReadAfterBarrier (barrierKind : Nat) : Bool :=
  barrierKind != 0

theorem compute_zero_submask_fails_closed_all :
    computeEffectiveSubresourceMask 0 = kTbdrAllSubresourcesMask := by
  rfl

theorem compute_raw_waw_takes_priority_over_war (warOverlap : Bool) :
    computeIntraBarrierKind true warOverlap = 2 ∧
    computeClearWrittenAfterBarrier (computeIntraBarrierKind true warOverlap) = true ∧
    computeClearReadAfterBarrier (computeIntraBarrierKind true warOverlap) = true := by
  cases warOverlap <;> decide

theorem compute_war_preserves_written_set :
    computeIntraBarrierKind false true = 1 ∧
    computeClearWrittenAfterBarrier (computeIntraBarrierKind false true) = false ∧
    computeClearReadAfterBarrier (computeIntraBarrierKind false true) = true := by
  decide

theorem buggy_compute_war_clearing_written_refuted :
    computeClearWrittenAfterBarrier 1 = false ∧
    computeClearReadAfterBarrier 1 = true := by
  decide

-- ============================================================================
-- Track 2: `DirectEncodeState` Dirty-Mask, Cold-Block, ConstRange, UMA Overlay
-- (`src/dxmt9/metal/dxmt9_direct_encode_state.cpp`)
-- ============================================================================

def renderStateDirtyBits (state : Nat) : Nat :=
  let base :=
    if state == kD3DRS_ZENABLE || state == kD3DRS_ZWRITEENABLE || state == kD3DRS_ZFUNC ||
       state == kD3DRS_STENCILENABLE || state == kD3DRS_STENCILFAIL ||
       state == kD3DRS_STENCILZFAIL || state == kD3DRS_STENCILPASS ||
       state == kD3DRS_STENCILFUNC || state == kD3DRS_STENCILMASK ||
       state == kD3DRS_STENCILWRITEMASK || state == kD3DRS_TWOSIDEDSTENCILMODE ||
       state == kD3DRS_CCW_STENCILFAIL || state == kD3DRS_CCW_STENCILZFAIL ||
       state == kD3DRS_CCW_STENCILPASS || state == kD3DRS_CCW_STENCILFUNC then
      kDirtyDepthStencil
    else if state == kD3DRS_STENCILREF then kDirtyStencilRef
    else if state == kD3DRS_BLENDFACTOR then kDirtyBlendFactor
    else if state == kD3DRS_FILLMODE then kDirtyPipeline ||| kDirtyCullRasterizer
    else if state == kD3DRS_SLOPESCALEDEPTHBIAS || state == kD3DRS_DEPTHBIAS then
      kDirtyCullRasterizer
    else if state == kD3DRS_CULLMODE then kDirtyDepthAndCull
    else if state == kD3DRS_CLIPPING then kDirtyGenericRenderState ||| kDirtyCullRasterizer
    else if state == kD3DRS_SCISSORTESTENABLE then kDirtyCullAndScissor
    else if state == kD3DRS_SRCBLEND || state == kD3DRS_DESTBLEND ||
            state == kD3DRS_ALPHABLENDENABLE || state == kD3DRS_COLORWRITEENABLE ||
            state == kD3DRS_BLENDOP || state == kD3DRS_COLORWRITEENABLE1 ||
            state == kD3DRS_COLORWRITEENABLE2 || state == kD3DRS_COLORWRITEENABLE3 ||
            state == kD3DRS_SRGBWRITEENABLE || state == kD3DRS_SEPARATEALPHABLENDENABLE ||
            state == kD3DRS_SRCBLENDALPHA || state == kD3DRS_DESTBLENDALPHA ||
            state == kD3DRS_BLENDOPALPHA then
      kDirtyPipeline
    else if state == kD3DRS_ALPHATESTENABLE || state == kD3DRS_ALPHAREF ||
            state == kD3DRS_ALPHAFUNC || state == kD3DRS_MULTISAMPLEMASK then
      kDirtyAlphaTestAndMask
    else
      kDirtyGenericRenderState
  let pred :=
    if state == kD3DRS_CULLMODE || state == kD3DRS_STENCILENABLE ||
       state == kD3DRS_STENCILFAIL || state == kD3DRS_STENCILZFAIL ||
       state == kD3DRS_STENCILPASS || state == kD3DRS_STENCILWRITEMASK ||
       state == kD3DRS_COLORWRITEENABLE || state == kD3DRS_TWOSIDEDSTENCILMODE ||
       state == kD3DRS_CCW_STENCILFAIL || state == kD3DRS_CCW_STENCILZFAIL ||
       state == kD3DRS_CCW_STENCILPASS || state == kD3DRS_COLORWRITEENABLE1 ||
       state == kD3DRS_COLORWRITEENABLE2 || state == kD3DRS_COLORWRITEENABLE3 then
      kRenderStateDrawPredBit
    else 0
  let ffpVsKey :=
    if state == kD3DRS_LIGHTING || state == kD3DRS_SPECULARENABLE ||
       state == kD3DRS_NORMALIZENORMALS || state == kD3DRS_LOCALVIEWER ||
       state == kD3DRS_COLORVERTEX || state == kD3DRS_EMISSIVEMATERIALSOURCE ||
       state == kD3DRS_AMBIENTMATERIALSOURCE || state == kD3DRS_DIFFUSEMATERIALSOURCE ||
       state == kD3DRS_SPECULARMATERIALSOURCE || state == kD3DRS_FOGTABLEMODE ||
       state == kD3DRS_FOGVERTEXMODE || state == kD3DRS_RANGEFOGENABLE ||
       state == kD3DRS_VERTEXBLEND || state == kD3DRS_INDEXEDVERTEXBLENDENABLE ||
       state == kD3DRS_CLIPPLANEENABLE || state == kD3DRS_POINTSPRITEENABLE ||
       state == kD3DRS_POINTSCALEENABLE then
      kRenderStateFfpVsKeyBit
    else 0
  let ffpPsKey :=
    if state == kD3DRS_FOGTABLEMODE || state == kD3DRS_FOGVERTEXMODE ||
       state == kD3DRS_ALPHATESTENABLE || state == kD3DRS_ALPHAFUNC ||
       state == kD3DRS_POINTSPRITEENABLE || state == kD3DRS_SPECULARENABLE ||
       state == kD3DRS_SHADEMODE then
      kRenderStateFfpPsKeyBit
    else 0
  base ||| pred ||| ffpVsKey ||| ffpPsKey

def coldBlockNeedsCopy (dstVer srcVer : Nat) : Bool :=
  dstVer != srcVer

def coldBlockNeedsUmaConstCopy (srcHasUma : Bool) (dstVer srcVer : Nat) : Bool :=
  srcHasUma || dstVer != srcVer

def constRangeIncludeMin (curMin curMax start count : Nat) : Nat :=
  if count == 0 then curMin
  else if curMax == 0 then start
  else min curMin start

def constRangeIncludeMax (curMax start count : Nat) : Nat :=
  if count == 0 then curMax
  else max curMax (start + count)

def umaFlatOverlayBoundsValid (minReg maxReg slotBytes : Nat) : Bool :=
  minReg <= maxReg && maxReg * 16 <= slotBytes

def pendingClearCanCoalesceTargets (curAspects : Nat) (targetsMatch eligible : Bool) : Bool :=
  eligible && (curAspects == 0 || targetsMatch)

theorem render_state_cull_mode_dirties_depth_stencil_and_draw_pred :
    renderStateDirtyBits 22 = (6 ||| 2147483648) ∧
    (renderStateDirtyBits 22 &&& 2) != 0 ∧
    (renderStateDirtyBits 22 &&& 4) != 0 := by
  decide

theorem render_state_clipping_dirties_cull_and_generic :
    (renderStateDirtyBits kD3DRS_CLIPPING &&& kDirtyCullRasterizer) != 0 ∧
    (renderStateDirtyBits kD3DRS_CLIPPING &&& kDirtyPipeline) != 0 ∧
    (renderStateDirtyBits kD3DRS_CLIPPING &&& kDirtyFfpVs) != 0 ∧
    (renderStateDirtyBits kD3DRS_CLIPPING &&& kDirtyFfpPs) != 0 ∧
    (renderStateDirtyBits kD3DRS_CLIPPING &&& kDirtyDrawVolatile) != 0 := by
  decide

theorem render_state_fillmode_dirties_pipeline_and_cull :
    (renderStateDirtyBits kD3DRS_FILLMODE &&& kDirtyPipeline) != 0 ∧
    (renderStateDirtyBits kD3DRS_FILLMODE &&& kDirtyCullRasterizer) != 0 := by
  decide

theorem render_state_wrap_dirties_generic_pipeline :
    (renderStateDirtyBits kD3DRS_WRAP0 &&& kDirtyPipeline) != 0 ∧
    (renderStateDirtyBits kD3DRS_WRAP15 &&& kDirtyPipeline) != 0 := by
  decide

theorem render_state_color_write_and_stencil_set_draw_pred_bit :
    (renderStateDirtyBits 168 &&& 2147483648) != 0 ∧
    (renderStateDirtyBits 190 &&& 2147483648) != 0 ∧
    (renderStateDirtyBits 52 &&& 2147483648) != 0 ∧
    (renderStateDirtyBits 185 &&& 2147483648) != 0 ∧
    (renderStateDirtyBits 59 &&& 2147483648) != 0 := by
  decide

theorem cold_block_uma_forces_copy (v : Nat) :
    coldBlockNeedsUmaConstCopy true v v = true ∧
    coldBlockNeedsUmaConstCopy false v v = false ∧
    coldBlockNeedsCopy v v = false := by
  simp [coldBlockNeedsUmaConstCopy, coldBlockNeedsCopy]

theorem const_range_include_monotonic_and_covers (curMin curMax start count : Nat)
    (hpos : count > 0) (hne : curMax ≠ 0) :
    constRangeIncludeMin curMin curMax start count ≤ start ∧
    start + count ≤ constRangeIncludeMax curMax start count ∧
    constRangeIncludeMin curMin curMax start count ≤ curMin ∧
    curMax ≤ constRangeIncludeMax curMax start count := by
  unfold constRangeIncludeMin constRangeIncludeMax
  have hc : (count == 0) = false := by simp [Nat.ne_of_gt hpos]
  have hm : (curMax == 0) = false := by simp [hne]
  simp only [hc, hm, Bool.false_eq_true, ↓reduceIte]
  omega

theorem pending_clear_mismatch_targets_cannot_coalesce :
    pendingClearCanCoalesceTargets 1 false true = false ∧
    pendingClearCanCoalesceTargets 0 false true = true := by
  decide

theorem buggy_cull_mode_skipping_depth_stencil_refuted :
    (renderStateDirtyBits 22 &&& 2) = 2 ∧
    (4 &&& 2) = 0 := by
  decide

theorem ffp_vertex_key_rs_all_mark_vs_key_and_pipeline :
    ∀ s ∈ [kD3DRS_LIGHTING, kD3DRS_SPECULARENABLE, kD3DRS_NORMALIZENORMALS,
           kD3DRS_LOCALVIEWER, kD3DRS_COLORVERTEX, kD3DRS_EMISSIVEMATERIALSOURCE,
           kD3DRS_AMBIENTMATERIALSOURCE, kD3DRS_DIFFUSEMATERIALSOURCE,
           kD3DRS_SPECULARMATERIALSOURCE, kD3DRS_FOGTABLEMODE, kD3DRS_FOGVERTEXMODE,
           kD3DRS_RANGEFOGENABLE, kD3DRS_VERTEXBLEND, kD3DRS_INDEXEDVERTEXBLENDENABLE,
           kD3DRS_CLIPPLANEENABLE, kD3DRS_POINTSPRITEENABLE, kD3DRS_POINTSCALEENABLE],
      (renderStateDirtyBits s &&& kRenderStateFfpVsKeyBit) != 0 ∧
      (renderStateDirtyBits s &&& kDirtyPipeline) != 0 := by
  decide

theorem ffp_pixel_key_rs_all_mark_ps_key_and_pipeline :
    ∀ s ∈ [kD3DRS_FOGTABLEMODE, kD3DRS_FOGVERTEXMODE, kD3DRS_ALPHATESTENABLE,
           kD3DRS_ALPHAFUNC, kD3DRS_POINTSPRITEENABLE, kD3DRS_SPECULARENABLE,
           kD3DRS_SHADEMODE],
      (renderStateDirtyBits s &&& kRenderStateFfpPsKeyBit) != 0 ∧
      (renderStateDirtyBits s &&& kDirtyPipeline) != 0 := by
  decide

theorem ffp_key_bits_not_set_on_blend_or_cull_only :
    (renderStateDirtyBits kD3DRS_ALPHABLENDENABLE &&&
      (kRenderStateFfpVsKeyBit ||| kRenderStateFfpPsKeyBit)) = 0 ∧
    (renderStateDirtyBits kD3DRS_CULLMODE &&&
      (kRenderStateFfpVsKeyBit ||| kRenderStateFfpPsKeyBit)) = 0 := by
  decide

-- ============================================================================
-- Track 3: Island Replay & Carried Hints Kernels
-- ============================================================================

/-- `0 = None`, `1 = PreflightQueryIslands`, `2 = PreflightUmaConstIslands`. -/
def subpassReplayBlockerOrd (hasPrefixQuery hasUmaBank hasUmaRing : Bool) : Nat :=
  if hasPrefixQuery then 1
  else if hasUmaBank && !hasUmaRing then 2
  else 0

def carriedHintsCloseMask (passOpen : Bool) (openedPasses : Nat) (hintsValid : Bool)
    (explicitMask hintMask pendingMask : Nat) : Nat :=
  if passOpen && openedPasses == 0 && hintsValid then
    explicitMask ||| (hintMask &&& pendingMask)
  else
    explicitMask

def mergedFusionDsDiscardMask (hasInvertedTail : Bool) (evDsDiscardMask : Nat) : Nat :=
  if hasInvertedTail then 0 else evDsDiscardMask

theorem subpass_replay_blocker_query_priority (hasUmaBank hasUmaRing : Bool) :
    subpassReplayBlockerOrd true hasUmaBank hasUmaRing = 1 := by
  rfl

theorem carried_hints_never_exceeds_pending_after_open
    (openedPasses explicitMask hintMask pendingMask : Nat) (passOpen hintsValid : Bool)
    (h : openedPasses > 0) :
    carriedHintsCloseMask passOpen openedPasses hintsValid explicitMask hintMask pendingMask =
      explicitMask := by
  unfold carriedHintsCloseMask
  have hne : (openedPasses == 0) = false := by simp [Nat.ne_of_gt h]
  simp [hne]

theorem merged_fusion_ds_discard_fails_closed_on_inverted_tail (m : Nat) :
    mergedFusionDsDiscardMask true m = 0 := by
  rfl

-- ============================================================================
-- Track 3b: Deferred Pass Close Lookahead & CountOnce Policy (`QueuedPassContinuation`)
-- ============================================================================

inductive DeferredCloseReason where
  | normalFlush
  | orphanCb
  | certifyBoundary
  | conservative
  deriving DecidableEq, Repr, BEq, Inhabited

def shouldPollDeferredCloseLookahead
    (reason : DeferredCloseReason)
    (tbdr passOpen hasPendingStore resetPending : Bool) : Bool :=
  (reason == .normalFlush) && tbdr && passOpen && hasPendingStore && !resetPending

def canApplyDeferredCloseLookahead
    (reason : DeferredCloseReason)
    (tbdr dagEnabled passOpen hasPendingStore resetPending hasFreshLookahead : Bool) : Bool :=
  shouldPollDeferredCloseLookahead reason tbdr passOpen hasPendingStore resetPending &&
    dagEnabled && hasFreshLookahead

structure CarriedDiscardDelta where
  colorCount : Nat
  depthCount : Nat
  stencilCount : Nat
  deriving DecidableEq, Repr, BEq, Inhabited

def countCarriedDiscardDelta
    (passOpen : Bool)
    (dsDiscardMask pendingDsMask colorDiscardMask pendingColorMask : Nat) :
    CarriedDiscardDelta :=
  if !passOpen then ⟨0, 0, 0⟩
  else
    let ds := dsDiscardMask &&& pendingDsMask
    let col := colorDiscardMask &&& pendingColorMask
    let c0 := if (col &&& 1) != 0 then 1 else 0
    let c1 := if (col &&& 2) != 0 then 1 else 0
    let c2 := if (col &&& 4) != 0 then 1 else 0
    let c3 := if (col &&& 8) != 0 then 1 else 0
    ⟨c0 + c1 + c2 + c3,
     if (ds &&& 2) != 0 then 1 else 0,
     if (ds &&& 4) != 0 then 1 else 0⟩

theorem deferredClose_nonNormal_never_polls
    (reason : DeferredCloseReason)
    (tbdr passOpen hasPendingStore resetPending : Bool)
    (h : reason ≠ .normalFlush) :
    shouldPollDeferredCloseLookahead reason tbdr passOpen hasPendingStore resetPending = false := by
  cases reason
  · exact absurd rfl h
  · rfl
  · rfl
  · rfl

theorem deferredClose_resetPending_blocks_lookahead
    (reason : DeferredCloseReason)
    (tbdr dagEnabled passOpen hasPendingStore hasFreshLookahead : Bool) :
    canApplyDeferredCloseLookahead reason tbdr dagEnabled passOpen hasPendingStore true
      hasFreshLookahead = false := by
  cases reason <;> cases tbdr <;> cases dagEnabled <;> cases passOpen <;>
    cases hasPendingStore <;> cases hasFreshLookahead <;> decide

theorem deferredClose_requires_fresh_lookahead
    (reason : DeferredCloseReason)
    (tbdr dagEnabled passOpen hasPendingStore resetPending : Bool) :
    canApplyDeferredCloseLookahead reason tbdr dagEnabled passOpen hasPendingStore resetPending
      false = false := by
  cases reason <;> cases tbdr <;> cases dagEnabled <;> cases passOpen <;>
    cases hasPendingStore <;> cases resetPending <;> decide

theorem deferredClose_normal_fresh_eligible :
    canApplyDeferredCloseLookahead .normalFlush true true true true false true = true := by
  decide

theorem countCarriedDiscardDelta_zero_when_closed
    (dsDiscardMask pendingDsMask colorDiscardMask pendingColorMask : Nat) :
    countCarriedDiscardDelta false dsDiscardMask pendingDsMask colorDiscardMask pendingColorMask =
      ⟨0, 0, 0⟩ := by
  rfl

theorem countCarriedDiscardDelta_zero_when_no_pending
    (passOpen : Bool) (dsDiscardMask colorDiscardMask : Nat) :
    countCarriedDiscardDelta passOpen dsDiscardMask 0 colorDiscardMask 0 = ⟨0, 0, 0⟩ := by
  cases passOpen <;> simp [countCarriedDiscardDelta]

theorem countCarriedDiscardDelta_color_le_four
    (passOpen : Bool) (dsDiscardMask pendingDsMask colorDiscardMask pendingColorMask : Nat) :
    (countCarriedDiscardDelta passOpen dsDiscardMask pendingDsMask colorDiscardMask
      pendingColorMask).colorCount ≤ 4 := by
  cases passOpen with
  | false => simp [countCarriedDiscardDelta]
  | true =>
    unfold countCarriedDiscardDelta
    simp only [Bool.not_true, Bool.false_eq_true, ↓reduceIte]
    split <;> split <;> split <;> split <;> omega

theorem countCarriedDiscardDelta_ds_le_one
    (passOpen : Bool) (dsDiscardMask pendingDsMask colorDiscardMask pendingColorMask : Nat) :
    (countCarriedDiscardDelta passOpen dsDiscardMask pendingDsMask colorDiscardMask
      pendingColorMask).depthCount ≤ 1 ∧
    (countCarriedDiscardDelta passOpen dsDiscardMask pendingDsMask colorDiscardMask
      pendingColorMask).stencilCount ≤ 1 := by
  cases passOpen with
  | false => simp [countCarriedDiscardDelta]
  | true =>
    unfold countCarriedDiscardDelta
    simp only [Bool.not_true, Bool.false_eq_true, ↓reduceIte]
    constructor <;> (split <;> omega)

-- ============================================================================
-- Track 4: Geometry / Opaque Predicate Kernels (`dxmt9_tbdr_subpass_fusion.hpp`)
-- ============================================================================

def alphaTestIsAlwaysPass (alphaTestEnable alphaFunc : Nat) : Bool :=
  alphaTestEnable == 0 || alphaFunc == 8

def blendIsOpaqueOverwrite
    (blendEnable srcBlend dstBlend blendOp sepAlphaEnable
     srcBlendAlpha dstBlendAlpha blendOpAlpha : Nat) : Bool :=
  if blendEnable == 0 then true
  else if srcBlend != 2 || dstBlend != 1 || blendOp != 1 then false
  else if sepAlphaEnable == 0 then true
  else srcBlendAlpha == 2 && dstBlendAlpha == 1 && blendOpAlpha == 1

/-- Returns `0..7` or `255` when ineligible. -/
def ffpStageTileInputTexcoordOrd
    (colorOp texCoordIndex texTransformFlags : Nat)
    (pointSpriteEnable hasProgrammableVs : Bool) (stage : Nat) : Nat :=
  if stage >= 8 || pointSpriteEnable then 255
  else if colorOp == 1 || colorOp == 22 || colorOp == 23 then 255
  else if hasProgrammableVs then stage
  else if (texTransformFlags &&& 0xff) != 0 then 255
  else if (texCoordIndex &&& 0xffff0000) != 0 then 255
  else texCoordIndex &&& 0x7

def cullModeAllowsSignedArea (cullMode : Nat) (areaPos areaNeg : Bool) : Bool :=
  if cullMode == 3 then areaPos
  else if cullMode == 2 then areaNeg
  else if cullMode == 1 then areaPos || areaNeg
  else false

theorem blend_opaque_requires_one_zero_add (s d op sa sb sop : Nat) :
    blendIsOpaqueOverwrite 1 s d op 1 sa sb sop = true →
    s = 2 ∧ d = 1 ∧ op = 1 ∧ sa = 2 ∧ sb = 1 ∧ sop = 1 := by
  unfold blendIsOpaqueOverwrite
  intro h
  simp only [show ((1 : Nat) == 0) = false by decide, Bool.false_eq_true, ↓reduceIte] at h
  split at h
  · contradiction
  · rename_i hcol
    simp only [Bool.or_eq_true, bne_iff_ne, ne_eq, not_or, Decidable.not_not] at hcol
    simp only [Bool.and_eq_true, beq_iff_eq] at h
    exact ⟨hcol.1.1, hcol.1.2, hcol.2, h.1.1, h.1.2, h.2⟩

theorem ffp_tile_input_rejects_bumpenv_and_pointsprite (tci ttf : Nat) (vs : Bool) (stage : Nat) :
    ffpStageTileInputTexcoordOrd 22 tci ttf false vs stage = 255 ∧
    ffpStageTileInputTexcoordOrd 23 tci ttf false vs stage = 255 ∧
    ffpStageTileInputTexcoordOrd 4 tci ttf true vs stage = 255 := by
  unfold ffpStageTileInputTexcoordOrd
  refine ⟨?_, ?_, ?_⟩ <;> split <;> simp_all

theorem cull_mode_opposite_windings_disjoint :
    cullModeAllowsSignedArea 3 true false = true ∧
    cullModeAllowsSignedArea 3 false true = false ∧
    cullModeAllowsSignedArea 2 true false = false ∧
    cullModeAllowsSignedArea 2 false true = true ∧
    cullModeAllowsSignedArea 0 true true = false := by
  decide

-- ============================================================================
-- Track 5: Sub-CB Completion Waterline Kernels (`dxmt9_tbdr_barrier_tracker.hpp`)
-- ============================================================================

def cbWaterlineCanRetireCommitted (cbSeq completedMetal4Seq : Nat) : Bool :=
  cbSeq <= completedMetal4Seq

def cbWaterlineAdvanceEpoch (curEpoch cbEpoch : Nat) : Nat :=
  max curEpoch cbEpoch

theorem cb_waterline_advance_monotone_and_requires_retirement (cur cb seq done : Nat) :
    cur ≤ cbWaterlineAdvanceEpoch cur cb ∧
    cb ≤ cbWaterlineAdvanceEpoch cur cb ∧
    (cbWaterlineCanRetireCommitted seq done = true ↔ seq ≤ done) := by
  unfold cbWaterlineAdvanceEpoch cbWaterlineCanRetireCommitted
  simp [Nat.le_max_left, Nat.le_max_right]

-- ============================================================================
-- Track 3a: Draw-Access & Fullscreen State Eligibility SSOT Kernels
-- ============================================================================

def tbdrDrawColorWriteMask (boundRtMask cwe0 cwe1 cwe2 cwe3 : Nat) : Nat :=
  let m0 := if (boundRtMask &&& 1) != 0 && (cwe0 &&& 0xf) != 0 then 1 else 0
  let m1 := if (boundRtMask &&& 2) != 0 && (cwe1 &&& 0xf) != 0 then 2 else 0
  let m2 := if (boundRtMask &&& 4) != 0 && (cwe2 &&& 0xf) != 0 then 4 else 0
  let m3 := if (boundRtMask &&& 8) != 0 && (cwe3 &&& 0xf) != 0 then 8 else 0
  m0 ||| m1 ||| m2 ||| m3

def tbdrDrawWritesDepth (hasDepth zEnable zWriteEnable : Bool) : Bool :=
  hasDepth && zEnable && zWriteEnable

def tbdrDrawReadsDepth (hasDepth zEnable : Bool) (zFunc : Nat) : Bool :=
  hasDepth && zEnable && zFunc != 8

def tbdrDrawReadsStencil (hasStencil stencilEnable : Bool) : Bool :=
  hasStencil && stencilEnable

def tbdrDrawFullscreenStateEligible
    (alphaTestEnable alphaFunc stencilEnable stencilFunc twoSided stencilCcwFunc
     cullMode clipPlaneEnable fillMode zEnable zFunc : Nat) : Bool :=
  (alphaTestEnable == 0 || alphaFunc == 8) &&
  (stencilEnable == 0 || (stencilFunc == 8 && (twoSided == 0 || cullMode != 1 || stencilCcwFunc == 8))) &&
  clipPlaneEnable == 0 &&
  fillMode == 3 &&
  (cullMode == 1 || cullMode == 2 || cullMode == 3) &&
  (zEnable == 0 || zFunc == 8)

def tbdrDrawFullscreenColorMask
    (stateEligible blendOpaque : Bool)
    (boundRtMask cwe0 cwe1 cwe2 cwe3 psWrittenColorMask : Nat) : Nat :=
  if !stateEligible || !blendOpaque then 0
  else
    let m0 := if (boundRtMask &&& 1) != 0 && (cwe0 &&& 0xf) == 0xf && (psWrittenColorMask &&& 1) != 0 then 1 else 0
    let m1 := if (boundRtMask &&& 2) != 0 && (cwe1 &&& 0xf) == 0xf && (psWrittenColorMask &&& 2) != 0 then 2 else 0
    let m2 := if (boundRtMask &&& 4) != 0 && (cwe2 &&& 0xf) == 0xf && (psWrittenColorMask &&& 4) != 0 then 4 else 0
    let m3 := if (boundRtMask &&& 8) != 0 && (cwe3 &&& 0xf) == 0xf && (psWrittenColorMask &&& 8) != 0 then 8 else 0
    m0 ||| m1 ||| m2 ||| m3

def tbdrDrawFullscreenDepthEligible
    (stateEligible hasDepth : Bool) (zEnable zWriteEnable zFunc : Nat) : Bool :=
  stateEligible && hasDepth && zEnable != 0 && zWriteEnable != 0 && zFunc == 8

theorem tbdrDrawColorWriteMask_zero_when_unbound (cwe0 cwe1 cwe2 cwe3 : Nat) :
    tbdrDrawColorWriteMask 0 cwe0 cwe1 cwe2 cwe3 = 0 := by
  simp [tbdrDrawColorWriteMask]

theorem tbdrDrawWritesDepth_requires_all_true (hasDepth zEnable zWriteEnable : Bool) :
    tbdrDrawWritesDepth hasDepth zEnable zWriteEnable = true ↔
    hasDepth = true ∧ zEnable = true ∧ zWriteEnable = true := by
  simp [tbdrDrawWritesDepth, Bool.and_eq_true, and_assoc]

theorem tbdrDrawReadsDepth_always_false (hasDepth zEnable : Bool) :
    tbdrDrawReadsDepth hasDepth zEnable 8 = false := by
  simp [tbdrDrawReadsDepth]

theorem tbdrDrawReadsStencil_iff (hasStencil stencilEnable : Bool) :
    tbdrDrawReadsStencil hasStencil stencilEnable = true ↔
    hasStencil = true ∧ stencilEnable = true := by
  simp [tbdrDrawReadsStencil, Bool.and_eq_true]

theorem tbdrDrawFullscreenStateEligible_rejects_clip_or_wireframe
    (aEn aFn sEn sFn twoS sCcw cull zEn zFn : Nat) :
    tbdrDrawFullscreenStateEligible aEn aFn sEn sFn twoS sCcw cull 1 3 zEn zFn = false ∧
    tbdrDrawFullscreenStateEligible aEn aFn sEn sFn twoS sCcw cull 0 2 zEn zFn = false := by
  simp [tbdrDrawFullscreenStateEligible]

theorem tbdrDrawFullscreenColorMask_zero_when_blended
    (stateEligible : Bool) (boundRtMask cwe0 cwe1 cwe2 cwe3 psMask : Nat) :
    tbdrDrawFullscreenColorMask stateEligible false boundRtMask cwe0 cwe1 cwe2 cwe3 psMask = 0 := by
  simp [tbdrDrawFullscreenColorMask]

theorem tbdrDrawFullscreenDepthEligible_requires_zalways
    (stateEligible hasDepth : Bool) (zEnable zWriteEnable zFunc : Nat) :
    tbdrDrawFullscreenDepthEligible stateEligible hasDepth zEnable zWriteEnable zFunc = true →
    stateEligible = true ∧ hasDepth = true ∧ zEnable ≠ 0 ∧ zWriteEnable ≠ 0 ∧ zFunc = 8 := by
  unfold tbdrDrawFullscreenDepthEligible
  intro h
  simp only [Bool.and_eq_true, bne_iff_ne, ne_eq, beq_iff_eq] at h
  exact ⟨h.1.1.1.1, h.1.1.1.2, h.1.1.2, h.1.2, h.2⟩

-- ============================================================================
-- Track 1: Fragmentless Depth-Only Elision & Lazy Texture/Sampler Binding
-- ============================================================================

def kTbdrFragSlotsMask : Nat := 0x0000ffff
def kTbdrVertSlotsMask : Nat := 0x000f0000

def tbdrShouldBindFragmentStage (fragmentlessDepthOnly : Bool) : Bool :=
  !fragmentlessDepthOnly

def tbdrActiveDrawSampledMask
    (rawSampledMask activeFusedMask : Nat) (fragmentlessDepthOnly : Bool) : Nat :=
  let stageMask := if fragmentlessDepthOnly then kTbdrVertSlotsMask else kTbdrAllTexSlotsMask
  tbdrEffectiveSampledMask (rawSampledMask &&& stageMask) activeFusedMask

def tbdrActiveSampBindMask (pendingSampMask activeDrawSampledMask : Nat) : Nat :=
  (pendingSampMask &&& kTbdrAllTexSlotsMask) &&& (activeDrawSampledMask &&& kTbdrAllTexSlotsMask)

def tbdrDeferredSampBindMask (pendingSampMask activeDrawSampledMask : Nat) : Nat :=
  (pendingSampMask &&& kTbdrAllTexSlotsMask) &&&
    (kTbdrAllTexSlotsMask ^^^ (activeDrawSampledMask &&& kTbdrAllTexSlotsMask))

def tbdrActiveTexBindMask
    (effectiveTexDirtyMask deferredTexBindMask activeDrawSampledMask boundWritableMask : Nat)
    (activeWriteCount : Nat) : Nat :=
  let pending := (effectiveTexDirtyMask ||| deferredTexBindMask) &&& kTbdrAllTexSlotsMask
  let aliasCheck :=
    if activeWriteCount != 0 then
      (effectiveTexDirtyMask &&& boundWritableMask) &&& kTbdrAllTexSlotsMask
    else 0
  (pending &&& (activeDrawSampledMask &&& kTbdrAllTexSlotsMask)) ||| aliasCheck

def tbdrDeferredTexBindMask
    (effectiveTexDirtyMask deferredTexBindMask activeDrawSampledMask boundWritableMask : Nat)
    (activeWriteCount : Nat) : Nat :=
  let pending := (effectiveTexDirtyMask ||| deferredTexBindMask) &&& kTbdrAllTexSlotsMask
  let active := tbdrActiveTexBindMask effectiveTexDirtyMask deferredTexBindMask
    activeDrawSampledMask boundWritableMask activeWriteCount
  pending &&& (kTbdrAllTexSlotsMask ^^^ active)

private theorem kTbdrAllTexSlotsMask_testBit (i : Nat) (hi : i < 20) :
    kTbdrAllTexSlotsMask.testBit i = true := by
  have : ∀ k : Fin 20, kTbdrAllTexSlotsMask.testBit k.val = true := by decide
  exact this ⟨i, hi⟩

private theorem kTbdrAllTexSlotsMask_testBit_ge (i : Nat) (hi : 20 ≤ i) :
    kTbdrAllTexSlotsMask.testBit i = false := by
  have hlt : kTbdrAllTexSlotsMask < 2 ^ i := by
    have h20 : kTbdrAllTexSlotsMask < 2 ^ 20 := by decide
    exact Nat.lt_of_lt_of_le h20 (Nat.pow_le_pow_right (by decide) hi)
  exact Nat.testBit_lt_two_pow hlt

private theorem kTbdrFragSlotsMask_testBit_lt (i : Nat) (hi : i < 16) :
    kTbdrFragSlotsMask.testBit i = true := by
  have : ∀ k : Fin 16, kTbdrFragSlotsMask.testBit k.val = true := by decide
  exact this ⟨i, hi⟩

private theorem kTbdrFragSlotsMask_testBit_ge (i : Nat) (hi : 16 ≤ i) :
    kTbdrFragSlotsMask.testBit i = false := by
  have hlt : kTbdrFragSlotsMask < 2 ^ i := by
    have h16 : kTbdrFragSlotsMask < 2 ^ 16 := by decide
    exact Nat.lt_of_lt_of_le h16 (Nat.pow_le_pow_right (by decide) hi)
  exact Nat.testBit_lt_two_pow hlt

private theorem kTbdrVertSlotsMask_testBit_lt (i : Nat) (hi : i < 16) :
    kTbdrVertSlotsMask.testBit i = false := by
  have : ∀ k : Fin 16, kTbdrVertSlotsMask.testBit k.val = false := by decide
  exact this ⟨i, hi⟩

private theorem kTbdrVertSlotsMask_testBit_mid (i : Nat) (hlo : 16 ≤ i) (hhi : i < 20) :
    kTbdrVertSlotsMask.testBit i = true := by
  have : ∀ k : Fin 4, kTbdrVertSlotsMask.testBit (16 + k.val) = true := by decide
  have := this ⟨i - 16, by omega⟩
  simpa [show 16 + (i - 16) = i by omega] using this

private theorem kTbdrVertSlotsMask_testBit_ge (i : Nat) (hi : 20 ≤ i) :
    kTbdrVertSlotsMask.testBit i = false := by
  have hlt : kTbdrVertSlotsMask < 2 ^ i := by
    have h20 : kTbdrVertSlotsMask < 2 ^ 20 := by decide
    exact Nat.lt_of_lt_of_le h20 (Nat.pow_le_pow_right (by decide) hi)
  exact Nat.testBit_lt_two_pow hlt

private theorem nat_eq_of_testBit_all {a b : Nat}
    (h : ∀ i, a.testBit i = b.testBit i) : a = b :=
  Nat.eq_of_testBit_eq h

theorem tbdrActiveDrawSampledMask_fragmentless_preserves_vert_clears_frag
    (raw fused : Nat) :
    (tbdrActiveDrawSampledMask raw fused true &&& kTbdrFragSlotsMask) = 0 ∧
    (tbdrActiveDrawSampledMask raw fused true &&& kTbdrVertSlotsMask) =
      (raw &&& kTbdrVertSlotsMask) &&& (kTbdrAllTexSlotsMask ^^^ (fused &&& kTbdrAllTexSlotsMask)) := by
  constructor
  · apply nat_eq_of_testBit_all
    intro i
    simp only [tbdrActiveDrawSampledMask, tbdrEffectiveSampledMask, ↓reduceIte, Nat.testBit_and, Nat.zero_testBit]
    by_cases h16 : i < 16
    · simp [kTbdrVertSlotsMask_testBit_lt i h16]
    · simp [kTbdrFragSlotsMask_testBit_ge i (by omega)]
  · apply nat_eq_of_testBit_all
    intro i
    simp only [tbdrActiveDrawSampledMask, tbdrEffectiveSampledMask, ↓reduceIte, Nat.testBit_and]
    cases kTbdrVertSlotsMask.testBit i <;> simp

theorem tbdrActiveDrawSampledMask_color_eq_effective (raw fused : Nat) :
    tbdrActiveDrawSampledMask raw fused false = tbdrEffectiveSampledMask raw fused := by
  apply nat_eq_of_testBit_all
  intro i
  simp only [tbdrActiveDrawSampledMask, tbdrEffectiveSampledMask, Bool.false_eq_true, ↓reduceIte,
    Nat.testBit_and, Nat.testBit_xor]
  by_cases hi : i < 20
  · simp [kTbdrAllTexSlotsMask_testBit i hi]
  · simp [kTbdrAllTexSlotsMask_testBit_ge i (by omega)]

theorem tbdrSampBind_partition (pending sampled : Nat) :
    (tbdrActiveSampBindMask pending sampled &&& tbdrDeferredSampBindMask pending sampled) = 0 ∧
    (tbdrActiveSampBindMask pending sampled ||| tbdrDeferredSampBindMask pending sampled) =
      (pending &&& kTbdrAllTexSlotsMask) := by
  constructor
  · apply nat_eq_of_testBit_all
    intro i
    simp only [tbdrActiveSampBindMask, tbdrDeferredSampBindMask,
      Nat.testBit_and, Nat.testBit_xor, Nat.zero_testBit]
    by_cases hi : i < 20
    · simp only [kTbdrAllTexSlotsMask_testBit i hi]
      cases pending.testBit i <;> cases sampled.testBit i <;> rfl
    · simp [kTbdrAllTexSlotsMask_testBit_ge i (by omega)]
  · apply nat_eq_of_testBit_all
    intro i
    simp only [tbdrActiveSampBindMask, tbdrDeferredSampBindMask,
      Nat.testBit_or, Nat.testBit_and, Nat.testBit_xor]
    by_cases hi : i < 20
    · simp only [kTbdrAllTexSlotsMask_testBit i hi]
      cases pending.testBit i <;> cases sampled.testBit i <;> rfl
    · simp [kTbdrAllTexSlotsMask_testBit_ge i (by omega)]

theorem tbdrTexBind_partition_and_alias_safety
    (eff defM sampled writable writeCount : Nat) :
    (tbdrActiveTexBindMask eff defM sampled writable writeCount &&&
      tbdrDeferredTexBindMask eff defM sampled writable writeCount) = 0 ∧
    (tbdrActiveTexBindMask eff defM sampled writable writeCount |||
      tbdrDeferredTexBindMask eff defM sampled writable writeCount) =
      ((eff ||| defM) &&& kTbdrAllTexSlotsMask) ∧
    (writeCount ≠ 0 →
      (((eff &&& writable) &&& kTbdrAllTexSlotsMask) &&&
        tbdrActiveTexBindMask eff defM sampled writable writeCount) =
      ((eff &&& writable) &&& kTbdrAllTexSlotsMask)) := by
  refine ⟨?_, ?_, ?_⟩
  · apply nat_eq_of_testBit_all
    intro i
    simp only [tbdrDeferredTexBindMask, Nat.testBit_and, Nat.testBit_xor, Nat.zero_testBit]
    by_cases hi : i < 20
    · simp only [kTbdrAllTexSlotsMask_testBit i hi]
      cases (tbdrActiveTexBindMask eff defM sampled writable writeCount).testBit i <;>
        cases ((eff ||| defM) &&& kTbdrAllTexSlotsMask).testBit i <;> simp
    · simp [kTbdrAllTexSlotsMask_testBit_ge i (by omega)]
  · apply nat_eq_of_testBit_all
    intro i
    simp only [tbdrDeferredTexBindMask, Nat.testBit_or, Nat.testBit_and, Nat.testBit_xor]
    by_cases hi : i < 20
    · have hSub : (tbdrActiveTexBindMask eff defM sampled writable writeCount).testBit i = true →
          ((eff ||| defM).testBit i) = true := by
        unfold tbdrActiveTexBindMask
        by_cases hwc : writeCount ≠ 0
        · have hb : (writeCount != 0) = true := bne_iff_ne.mpr hwc
          simp only [hb, ↓reduceIte, Nat.testBit_or, Nat.testBit_and, kTbdrAllTexSlotsMask_testBit i hi]
          intro h
          simp only [Bool.or_eq_true, Bool.and_eq_true, Bool.and_true] at h ⊢
          rcases h with ⟨h1, _⟩ | ⟨he, _⟩
          · exact h1
          · exact Or.inl he
        · have h0 : writeCount = 0 := by omega
          have hb : (writeCount != 0) = false := by simp [h0]
          simp only [hb, Bool.false_eq_true, ↓reduceIte, Nat.testBit_or, Nat.testBit_and,
            Nat.zero_testBit, Bool.or_false, kTbdrAllTexSlotsMask_testBit i hi]
          intro h
          simp only [Bool.and_eq_true, Bool.and_true] at h ⊢
          exact h.1
      simp only [kTbdrAllTexSlotsMask_testBit i hi, Bool.and_true]
      cases hp : (eff ||| defM).testBit i
      · cases ha : (tbdrActiveTexBindMask eff defM sampled writable writeCount).testBit i
        · simp [Nat.testBit_or] at hp; simp [hp]
        · have := hSub ha
          simp [hp] at this
      · simp [Nat.testBit_or] at hp
        cases ha : (tbdrActiveTexBindMask eff defM sampled writable writeCount).testBit i <;>
          simp [hp]
    · unfold tbdrActiveTexBindMask
      simp [Nat.testBit_or, Nat.testBit_and, kTbdrAllTexSlotsMask_testBit_ge i (by omega)]
      split <;> simp [kTbdrAllTexSlotsMask_testBit_ge i (by omega)]
  · intro hwc
    apply nat_eq_of_testBit_all
    intro i
    have hb : (writeCount != 0) = true := bne_iff_ne.mpr hwc
    simp only [tbdrActiveTexBindMask, hb, ↓reduceIte, Nat.testBit_and, Nat.testBit_or]
    by_cases hi : i < 20
    · simp only [kTbdrAllTexSlotsMask_testBit i hi]
      cases eff.testBit i <;> cases writable.testBit i <;> simp
    · simp [kTbdrAllTexSlotsMask_testBit_ge i (by omega)]

theorem buggy_fragmentless_clears_vert_samplers_refuted :
    tbdrActiveDrawSampledMask 0x10003 0 true = 0x10000 ∧
    tbdrActiveDrawSampledMask 0x10003 0 true ≠ 0 := by
  decide

theorem buggy_defer_writable_alias_slot_refuted :
    let eff := 1 <<< 2
    let writable := 1 <<< 2
    tbdrActiveTexBindMask eff 0 0 writable 1 = (1 <<< 2) ∧
    tbdrDeferredTexBindMask eff 0 0 writable 1 = 0 := by
  decide

-- ============================================================================
-- Wave 3 (W3.2): Unified Regular/Fused Pass Engine & State-Transition Kernels
-- ============================================================================

def tbdrPassColorStripMask
    (tbdr hintsValid : Bool)
    (presentColorMask writtenColorMask clearedColorMask : Nat)
    (hasDepthOrStencil : Bool) : Nat :=
  if !tbdr || !hintsValid then 0
  else
    let present := presentColorMask &&& 0xf
    let active := present &&& (writtenColorMask ||| clearedColorMask) &&& 0xf
    let strip := present &&& (0xf ^^^ active)
    if !hasDepthOrStencil && active == 0 && strip != 0 then
      let keepBit :=
        if (strip &&& 1) != 0 then 1
        else if (strip &&& 2) != 0 then 2
        else if (strip &&& 4) != 0 then 4
        else 8
      strip &&& (0xf ^^^ keepBit)
    else
      strip

def tbdrCanElideUnwrittenStencil
    (tbdr stencilUndefinedBefore clearsStencil hintsValid
     passWritesStencil openAtChunkEnd : Bool) : Bool :=
  tbdr && stencilUndefinedBefore && !clearsStencil && hintsValid &&
  !passWritesStencil && !openAtChunkEnd

def tbdrCanElideDeferredUnwrittenStencil
    (tbdr stencilUndefinedAtOpen passEverWroteStencil : Bool) : Bool :=
  tbdr && stencilUndefinedAtOpen && !passEverWroteStencil

/-- Load action ordinals: `0=DontCare`, `1=Load`, `2=Clear`. -/
def tbdrResolveColorLoadActionOrd
    (clearing tbdr undefinedBefore fullscreenOverwrite undefinedLegacy : Bool) : Nat :=
  if clearing then 2
  else if tbdr then
    if undefinedBefore || fullscreenOverwrite then 0 else 1
  else
    if undefinedLegacy then 0 else 1

/-- Store action ordinals: `0=DontCare`, `1=Store`, `2=Unknown`, `3=MsaaResolve`, `4=StoreAndResolve`. -/
def tbdrResolveColorStoreActionOrd (deferColor hasResolve discardColor : Bool) : Nat :=
  if deferColor then 2
  else if hasResolve then (if discardColor then 3 else 4)
  else if discardColor then 0 else 1

def tbdrResolveDsLoadActionOrd (clearing tbdr allowDontCare : Bool) : Nat :=
  if clearing then 2
  else if tbdr && allowDontCare then 0 else 1

def tbdrResolveDsStoreActionOrd (deferStore eagerDiscard : Bool) : Nat :=
  if deferStore then 2
  else if eagerDiscard then 0 else 1

/-- Color MSAA resolve-only (`storeActOrd = 3`) and `DontCare` (`0`) may remain memoryless
    when load is not `Load` (`1`) and no sRGB private view is required. -/
def tbdrAttachmentNeedsPrivateBacking
    (loadActOrd storeActOrd : Nat) (needPrivateForSrgb : Bool) : Bool :=
  loadActOrd == 1 || (storeActOrd != 0 && storeActOrd != 3) || needPrivateForSrgb

def tbdrDsWrittenInPass
    (hasDs hasDepth hasStencil tbdr clearDepth clearStencil hintsValid
     passWritesDepth passWritesStencil : Bool)
    (depthStoreOrd stencilStoreOrd : Nat) : Bool :=
  hasDs && (hasDepth || hasStencil) &&
    (!tbdr || clearDepth || clearStencil || !hintsValid ||
     passWritesDepth || passWritesStencil ||
     (hasDepth && depthStoreOrd != 0) ||
     (hasStencil && stencilStoreOrd != 0))

/-- State-transition dirty bits: bit0=`Streams` (1), bit1=`FfpVs` (2), bit2=`FfpPs` (4). -/
def tbdrStateChangeDirtyBits
    (declOrFvfChanged vsChanged hasVs psChanged hasPs fogTableActive : Bool) : Nat :=
  (if declOrFvfChanged then 1 else 0) |||
  (if vsChanged && !hasVs then 2 else 0) |||
  (if (vsChanged && !hasPs) ||
      ((declOrFvfChanged || vsChanged) && fogTableActive) ||
      (psChanged && !hasPs) then 4 else 0)

theorem tbdr_color_strip_keeps_attachment_when_no_ds
    (tbdr hintsValid : Bool) (present written cleared : Nat)
    (hPresent : (present &&& 0xf) ≠ 0) :
    tbdrPassColorStripMask tbdr hintsValid present written cleared false ≠ (present &&& 0xf) := by
  unfold tbdrPassColorStripMask
  cases tbdr <;> cases hintsValid
  · simp [hPresent.symm]
  · simp [hPresent.symm]
  · simp [hPresent.symm]
  · simp only [Bool.not_true, Bool.or_self, Bool.false_eq_true, ↓reduceIte]
    have hp : ∀ p w c : Fin 16,
        (p.val ≠ 0) →
        (let active := p.val &&& (w.val ||| c.val) &&& 0xf
         let strip := p.val &&& (0xf ^^^ active)
         (if active == 0 && strip != 0 then
            let keepBit :=
              if (strip &&& 1) != 0 then 1
              else if (strip &&& 2) != 0 then 2
              else if (strip &&& 4) != 0 then 4
              else 8
            strip &&& (0xf ^^^ keepBit)
          else strip) ≠ p.val) := by
      decide
    have hmodP : present &&& 0xf < 16 := Nat.lt_of_le_of_lt Nat.and_le_right (by decide)
    have hmodW : written &&& 0xf < 16 := Nat.lt_of_le_of_lt Nat.and_le_right (by decide)
    have hmodC : cleared &&& 0xf < 16 := Nat.lt_of_le_of_lt Nat.and_le_right (by decide)
    have hActEq : (present &&& 0xf) &&& (written ||| cleared) &&& 0xf =
        (present &&& 0xf) &&& ((written &&& 0xf) ||| (cleared &&& 0xf)) &&& 0xf := by
      apply Nat.eq_of_testBit_eq
      intro i
      simp only [Nat.testBit_and, Nat.testBit_or]
      cases (0xf : Nat).testBit i <;> cases present.testBit i <;>
        cases written.testBit i <;> cases cleared.testBit i <;> rfl
    rw [hActEq]
    exact hp ⟨present &&& 0xf, hmodP⟩ ⟨written &&& 0xf, hmodW⟩ ⟨cleared &&& 0xf, hmodC⟩ hPresent

theorem tbdr_clear_forces_clear_load_action
    (tbdr undefBefore fullscreenOverwrite undefLegacy allowDontCare : Bool) :
    tbdrResolveColorLoadActionOrd true tbdr undefBefore fullscreenOverwrite undefLegacy = 2 ∧
    tbdrResolveDsLoadActionOrd true tbdr allowDontCare = 2 := by
  simp [tbdrResolveColorLoadActionOrd, tbdrResolveDsLoadActionOrd]

theorem tbdr_store_or_load_requires_private_backing
    (loadActOrd storeActOrd : Nat) (needSrgb : Bool)
    (h : loadActOrd = 1 ∨ storeActOrd = 1 ∨ storeActOrd = 2 ∨ storeActOrd = 4) :
    tbdrAttachmentNeedsPrivateBacking loadActOrd storeActOrd needSrgb = true := by
  unfold tbdrAttachmentNeedsPrivateBacking
  rcases h with rfl | rfl | rfl | rfl <;> simp

theorem tbdr_ds_written_when_stored_or_cleared
    (hasDepth hasStencil tbdr clearDepth clearStencil hintsValid
     passWritesDepth passWritesStencil : Bool)
    (dStore sStore : Nat)
    (hHas : hasDepth = true ∨ hasStencil = true)
    (hWrite : clearDepth = true ∨ clearStencil = true ∨
              (hasDepth = true ∧ dStore ≠ 0) ∨ (hasStencil = true ∧ sStore ≠ 0)) :
    tbdrDsWrittenInPass true hasDepth hasStencil tbdr clearDepth clearStencil
      hintsValid passWritesDepth passWritesStencil dStore sStore = true := by
  unfold tbdrDsWrittenInPass
  have hAny : (hasDepth || hasStencil) = true := by rcases hHas with h | h <;> simp [h]
  simp only [hAny, Bool.true_and]
  rcases hWrite with h | h | ⟨hd, hds⟩ | ⟨hs, hss⟩
  · simp [h]
  · simp [h]
  · have hne : (dStore != 0) = true := bne_iff_ne.mpr hds
    simp [hd, hne]
  · have hne : (sStore != 0) = true := bne_iff_ne.mpr hss
    simp [hs, hne]

theorem tbdr_vs_change_marks_ffp_ps_dirty
    (declOrFvf hasVs psChanged fogTable : Bool) :
    (tbdrStateChangeDirtyBits declOrFvf true hasVs psChanged false fogTable &&& 4) ≠ 0 := by
  unfold tbdrStateChangeDirtyBits
  simp only [Bool.not_false, Bool.and_true, Bool.true_or, ↓reduceIte]
  cases declOrFvf <;> cases hasVs <;> decide

-- ============================================================================
-- F-BACK-46.10 / F-BACK-46.11: Unified Clear Lowering & Lookahead Tail Flush
-- ============================================================================

def clearCoversFullAttachment (rectCount : Nat)
    (anyRectCoversFull viewportCovers scissorEnabled scissorCovers : Bool) : Bool :=
  (rectCount == 0 || anyRectCoversFull) && viewportCovers && (!scissorEnabled || scissorCovers)

def canEmitInPassClearGuard
    (tbdr passOpen fusedSubpassActive hasActiveOcclusion validAspectMask
     colorOk depthOk stencilOk noReadOnlyDsConflict noMixedSrgbConflict : Bool) : Bool :=
  tbdr && passOpen && !fusedSubpassActive && !hasActiveOcclusion && validAspectMask &&
  colorOk && depthOk && stencilOk && noReadOnlyDsConflict && noMixedSrgbConflict

/-- Clear lowering action ordinals:
    `0 = CoalesceLoadAction`, `1 = CloseAndCoalesce`,
    `2 = InPassClearDraw`, `3 = CloseAndImmediateClear`. -/
def decideClearLoweringActionOrd
    (tbdr passOpen fullCover preservesUncleared : Bool)
    (requestedAspects backingPresentAspects openLiveAspects : Nat)
    (canInPassDraw : Bool) : Nat :=
  let validReq := requestedAspects != 0 && requestedAspects <= 7
  let validCoalesce :=
    fullCover && preservesUncleared && validReq &&
    ((requestedAspects &&& backingPresentAspects) == requestedAspects)
  let overwritesAllOpen :=
    validCoalesce && ((openLiveAspects &&& requestedAspects) == openLiveAspects)
  if !passOpen then
    if validCoalesce then 0 else 3
  else if tbdr && overwritesAllOpen then 1
  else if tbdr && canInPassDraw && validReq then 2
  else if validCoalesce then 1
  else 3

def lookaheadTailShouldFlushPendingClear
    (pendingAspects : Nat) (lookaheadScanSucceeded : Bool) : Bool :=
  lookaheadScanSucceeded && pendingAspects != 0

theorem decide_clear_conservative_never_in_pass
    (passOpen fullCover preservesUncleared : Bool)
    (req back openLive : Nat) (canInPass : Bool) :
    decideClearLoweringActionOrd false passOpen fullCover preservesUncleared req back openLive canInPass ≠ 2 := by
  unfold decideClearLoweringActionOrd
  cases passOpen <;> simp only [Bool.not_false, Bool.not_true, Bool.false_and, Bool.false_eq_true, ↓reduceIte] <;>
    repeat' (first | split | omega)

theorem decide_clear_closed_pass_never_in_pass
    (tbdr fullCover preservesUncleared : Bool)
    (req back openLive : Nat) (canInPass : Bool) :
    decideClearLoweringActionOrd tbdr false fullCover preservesUncleared req back openLive canInPass ≠ 2 := by
  unfold decideClearLoweringActionOrd
  simp only [Bool.not_false, ↓reduceIte]
  split <;> omega

theorem decide_clear_in_pass_requires_guard_and_valid_aspects
    (tbdr passOpen fullCover preservesUncleared : Bool)
    (req back openLive : Nat) (canInPass : Bool)
    (h : decideClearLoweringActionOrd tbdr passOpen fullCover preservesUncleared req back openLive canInPass = 2) :
    tbdr = true ∧ passOpen = true ∧ canInPass = true ∧ req ≠ 0 ∧ req ≤ 7 := by
  unfold decideClearLoweringActionOrd at h
  cases tbdr <;> cases passOpen <;> cases canInPass <;>
    simp only [Bool.not_false, Bool.not_true, Bool.false_and, Bool.true_and,
      Bool.false_eq_true, ↓reduceIte] at h
  · split at h <;> cases h
  · split at h <;> cases h
  · split at h <;> cases h
  · split at h <;> cases h
  · split at h <;> cases h
  · split at h <;> cases h
  · split at h
    · cases h
    · split at h <;> cases h
  · split at h
    · cases h
    · split at h
      · rename_i hValid
        simp only [Bool.and_eq_true, bne_iff_ne, decide_eq_true_eq] at hValid
        exact ⟨rfl, rfl, rfl, hValid.1, hValid.2⟩
      · split at h <;> cases h

theorem decide_clear_full_overwrite_prefers_close_and_coalesce
    (fullCover preservesUncleared : Bool)
    (req back openLive : Nat) (canInPass : Bool)
    (hFull : fullCover = true) (hPres : preservesUncleared = true)
    (hNe : req ≠ 0) (hLe : req ≤ 7)
    (hBack : (req &&& back) = req)
    (hOver : (openLive &&& req) = openLive) :
    decideClearLoweringActionOrd true true fullCover preservesUncleared req back openLive canInPass = 1 := by
  unfold decideClearLoweringActionOrd
  have hNeB : (req != 0) = true := bne_iff_ne.mpr hNe
  have hLeB : decide (req ≤ 7) = true := decide_eq_true hLe
  have hBackB : ((req &&& back) == req) = true := beq_iff_eq.mpr hBack
  have hOverB : ((openLive &&& req) == openLive) = true := beq_iff_eq.mpr hOver
  simp [hFull, hPres, hNeB, hLeB, hBackB, hOverB]

theorem clear_covers_full_zero_rects_agrees_with_legacy
    (anyRect vp scEn scCov : Bool) :
    clearCoversFullAttachment 0 anyRect vp scEn scCov = (vp && (!scEn || scCov)) := by
  simp [clearCoversFullAttachment]

theorem clear_covers_full_partial_rect_false
    (rectCount : Nat) (vp scEn scCov : Bool) (h : rectCount ≠ 0) :
    clearCoversFullAttachment rectCount false vp scEn scCov = false := by
  have hb : (rectCount == 0) = false := beq_false_of_ne h
  simp [clearCoversFullAttachment, hb]

theorem in_pass_clear_guard_blocks_occlusion_and_fused
    (tbdr passOpen fused occ validMask colorOk depthOk stencilOk noRo noMixed : Bool)
    (hBad : fused = true ∨ occ = true ∨ colorOk = false ∨ stencilOk = false) :
    canEmitInPassClearGuard tbdr passOpen fused occ validMask colorOk depthOk stencilOk noRo noMixed = false := by
  unfold canEmitInPassClearGuard
  rcases hBad with h | h | h | h <;> simp [h]

/-! ### Pilot 2: Typed Input Structs & Closed Return Enum (`R-VERIF-22.5`) -/

inductive ClearLoweringAction where
  | coalesceLoadAction
  | closeAndCoalesce
  | inPassClearDraw
  | closeAndImmediateClear
  deriving DecidableEq, Repr, BEq

def ClearLoweringAction.toNat : ClearLoweringAction → Nat
  | .coalesceLoadAction => 0
  | .closeAndCoalesce => 1
  | .inPassClearDraw => 2
  | .closeAndImmediateClear => 3

structure InPassClearGuardInput where
  tbdr : Bool := false
  passOpen : Bool := false
  fusedSubpassActive : Bool := false
  hasActiveOcclusion : Bool := false
  validAspectMask : Bool := false
  colorOk : Bool := false
  depthOk : Bool := false
  stencilOk : Bool := false
  noReadOnlyDsConflict : Bool := false
  noMixedSrgbConflict : Bool := false
  deriving DecidableEq, Repr, BEq

structure ClearLoweringInput where
  tbdr : Bool := false
  passOpen : Bool := false
  fullCover : Bool := false
  preservesUncleared : Bool := false
  requestedAspects : Nat := 0
  backingPresentAspects : Nat := 0
  openLiveAspects : Nat := 0
  canInPassDraw : Bool := false
  deriving DecidableEq, Repr, BEq

def canEmitInPassClearGuardTyped (input : InPassClearGuardInput) : Bool :=
  canEmitInPassClearGuard input.tbdr input.passOpen input.fusedSubpassActive
    input.hasActiveOcclusion input.validAspectMask input.colorOk input.depthOk
    input.stencilOk input.noReadOnlyDsConflict input.noMixedSrgbConflict

def decideClearLoweringActionTyped (input : ClearLoweringInput) : ClearLoweringAction :=
  let validReq := input.requestedAspects != 0 && input.requestedAspects <= 7
  let validCoalesce :=
    input.fullCover && input.preservesUncleared && validReq &&
    ((input.requestedAspects &&& input.backingPresentAspects) == input.requestedAspects)
  let overwritesAllOpen :=
    validCoalesce && ((input.openLiveAspects &&& input.requestedAspects) == input.openLiveAspects)
  if !input.passOpen then
    if validCoalesce then .coalesceLoadAction else .closeAndImmediateClear
  else if input.tbdr && overwritesAllOpen then .closeAndCoalesce
  else if input.tbdr && input.canInPassDraw && validReq then .inPassClearDraw
  else if validCoalesce then .closeAndCoalesce
  else .closeAndImmediateClear

theorem canEmitInPassClearGuardTyped_eq (input : InPassClearGuardInput) :
    canEmitInPassClearGuardTyped input =
    canEmitInPassClearGuard input.tbdr input.passOpen input.fusedSubpassActive
      input.hasActiveOcclusion input.validAspectMask input.colorOk input.depthOk
      input.stencilOk input.noReadOnlyDsConflict input.noMixedSrgbConflict := rfl

theorem decideClearLoweringActionTyped_toNat_eq (input : ClearLoweringInput) :
    (decideClearLoweringActionTyped input).toNat =
    decideClearLoweringActionOrd input.tbdr input.passOpen input.fullCover
      input.preservesUncleared input.requestedAspects input.backingPresentAspects
      input.openLiveAspects input.canInPassDraw := by
  unfold decideClearLoweringActionTyped decideClearLoweringActionOrd
  dsimp only
  split
  · split <;> rfl
  · split
    · rfl
    · split
      · rfl
      · split <;> rfl

end Dxmt9Semantics.TbdrPassKernel
