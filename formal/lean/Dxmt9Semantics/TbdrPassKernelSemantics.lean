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

end Dxmt9Semantics.TbdrPassKernel
