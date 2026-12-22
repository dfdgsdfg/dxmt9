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
    (effectiveTexDirtyMask activeWriteCount deferredHazardMask : Nat) : Bool :=
  (effectiveTexDirtyMask != 0 && activeWriteCount != 0) || (deferredHazardMask != 0)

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
    tbdrNeedSampledMask 0 1 deferred = true ∧
    tbdrShouldDeferTexHazard false true false = true ∧
    tbdrConsumeDeferredHazardSlots deferred sampled = (1 <<< 3) ∧
    tbdrRemainingDeferredHazardMask deferred sampled = 0 ∧
    (((0 != 0 && 1 != 0) : Bool) = false) := by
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
-- Stage 1d: `CrossFrameTransientLedger` Core Kernels (`dxmt9_cross_frame_elision.hpp`)
-- ============================================================================

def kCrossFrameMinConsecutiveFrames : Nat := 3

structure CrossFrameAspectState where
  streak : Nat
  touchedThisFrame : Bool
  everReadBeforeClear : Bool
  deriving DecidableEq, Repr

def crossFrameNoteFullClearFlat
    (streak : Nat) (everRead : Bool) : CrossFrameAspectState :=
  { streak := streak, touchedThisFrame := true, everReadBeforeClear := everRead }

def crossFrameNoteReadOrLoadFlat
    (streak : Nat) (touched everRead : Bool) : CrossFrameAspectState :=
  if !touched then
    { streak := 0, touchedThisFrame := true, everReadBeforeClear := true }
  else
    { streak := streak, touchedThisFrame := true, everReadBeforeClear := everRead }

def crossFrameNoteFeedbackOrHazardFlat : CrossFrameAspectState :=
  { streak := 0, touchedThisFrame := true, everReadBeforeClear := true }

def crossFrameAdvanceFrameFlat
    (streak : Nat) (touched everRead : Bool) : CrossFrameAspectState :=
  if touched then
    let nextStreak := if !everRead && streak < 255 then streak + 1 else streak
    { streak := nextStreak, touchedThisFrame := false, everReadBeforeClear := everRead }
  else
    { streak := 0, touchedThisFrame := false, everReadBeforeClear := everRead }

def crossFrameAspectEligibleDiscard (streak : Nat) (everRead : Bool) : Bool :=
  !everRead && streak >= kCrossFrameMinConsecutiveFrames

def crossFrameEligibleDiscardMask
    (allowColor allowDs cElig dElig sElig : Bool) : Nat :=
  (if allowColor && cElig then 1 else 0) |||
  (if allowDs && dElig then 2 else 0) |||
  (if allowDs && sElig then 4 else 0)

theorem cross_frame_read_before_clear_is_sticky (streak : Nat) (touched : Bool) :
    (crossFrameNoteFullClearFlat streak true).everReadBeforeClear = true ∧
    (crossFrameNoteReadOrLoadFlat streak touched true).everReadBeforeClear = true ∧
    crossFrameNoteFeedbackOrHazardFlat.everReadBeforeClear = true ∧
    (crossFrameAdvanceFrameFlat streak touched true).everReadBeforeClear = true ∧
    crossFrameAspectEligibleDiscard streak true = false := by
  cases touched <;> simp [crossFrameNoteFullClearFlat, crossFrameNoteReadOrLoadFlat,
    crossFrameNoteFeedbackOrHazardFlat, crossFrameAdvanceFrameFlat,
    crossFrameAspectEligibleDiscard]

theorem cross_frame_untouched_resets_streak (streak : Nat) (everRead : Bool) :
    (crossFrameAdvanceFrameFlat streak false everRead).streak = 0 := by
  simp [crossFrameAdvanceFrameFlat]

theorem cross_frame_requires_three_consecutive_frames (streak : Nat) (everRead : Bool)
    (h : streak < 3) :
    crossFrameAspectEligibleDiscard streak everRead = false := by
  unfold crossFrameAspectEligibleDiscard kCrossFrameMinConsecutiveFrames
  have hge : decide (streak ≥ 3) = false := by simp [show ¬(streak ≥ 3) by omega]
  simp [hge]

theorem cross_frame_feedback_pins_even_after_clear (streak : Nat) :
    let _s1 := crossFrameNoteFullClearFlat streak false
    let s2 := crossFrameNoteFeedbackOrHazardFlat
    s2.everReadBeforeClear = true ∧ s2.streak = 0 ∧
    crossFrameAspectEligibleDiscard s2.streak s2.everReadBeforeClear = false := by
  simp [crossFrameNoteFeedbackOrHazardFlat, crossFrameAspectEligibleDiscard]

end Dxmt9Semantics.TbdrPassKernel
