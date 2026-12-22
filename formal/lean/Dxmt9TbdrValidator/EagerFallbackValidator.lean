import Dxmt9TbdrValidator.TbdrLang

/-!
# Certified Validator for Eager DS Fallback Elision (`Dxmt9TbdrValidator.EagerFallbackValidator`)

Independently checks `EAGER_FALLBACK_TRACE_V1`, modeling
`predictEagerDsDiscardWithStatus`:
- Step codes: `0=Continue`, `1=DrawOk`, `2=DrawFail`, `3=Clear`, `4=Query`, `5=Opaque`, `6=PerNStop`
- Returns exact `(discardMask, undecided)` and guarantees:
  1. Discard mask contains only depth/stencil bits (`<= 6` and `&&& 1 = 0`).
  2. Never emits a nonzero discard mask when `undecided = true`.
  3. Null DS always produces `(0, false)`.
-/

namespace Dxmt9TbdrValidator

structure EagerFallbackTrace where
  openDs : Nat := 0
  perNBlocked : Bool := false
  chunkEndCanDefer : Bool := false
  reachedLookaheadEnd : Bool := false
  clearSameNonNullDs : Bool := false
  clearRectCount : Nat := 0
  clearVpCovers : Bool := false
  clearScEnabled : Bool := false
  clearScCovers : Bool := false
  clearPreservesUncleared : Bool := false
  clearReqAspects : Nat := 0
  clearBackingAspects : Nat := 0
  steps : List Nat := []
  claimedDiscardMask : Nat := 0
  claimedUndecided : Bool := false
  deriving Repr, DecidableEq, Inhabited

def expectedClearDsDiscardMask (tr : EagerFallbackTrace) : Nat :=
  if !tr.clearSameNonNullDs || tr.clearRectCount != 0 || !tr.clearVpCovers ||
     (tr.clearScEnabled && !tr.clearScCovers) || !tr.clearPreservesUncleared then
    0
  else
    (tr.clearReqAspects &&& tr.clearBackingAspects) &&& 6

def evalEagerSteps (tr : EagerFallbackTrace) : List Nat → Nat × Bool
  | [] => (0, tr.reachedLookaheadEnd || tr.chunkEndCanDefer)
  | s :: rest =>
    match s with
    | 0 => evalEagerSteps tr rest
    | 1 => evalEagerSteps tr rest
    | 2 => (0, false)
    | 3 => (expectedClearDsDiscardMask tr, false)
    | 4 => (0, true)
    | 5 => (0, false)
    | 6 => (0, false)
    | _ => (0, false)

def expectedEagerFallback (tr : EagerFallbackTrace) : Nat × Bool :=
  if tr.openDs == 0 || tr.perNBlocked then (0, false)
  else evalEagerSteps tr tr.steps

def validateEagerFallbackWithReason (tr : EagerFallbackTrace) : Except String Unit := do
  let (expMask, expUndec) := expectedEagerFallback tr
  if (expMask &&& 1) != 0 || expMask > 6 then
    throw s!"eager_fallback: invalid computed discard mask {expMask}"
  if tr.claimedDiscardMask != expMask then
    throw s!"eager_fallback: discardMask mismatch (expected {expMask}, got {tr.claimedDiscardMask})"
  if tr.claimedUndecided != expUndec then
    throw s!"eager_fallback: undecided mismatch (expected {expUndec}, got {tr.claimedUndecided})"
  if tr.claimedUndecided && tr.claimedDiscardMask != 0 then
    throw "eager_fallback: nonzero discard mask while undecided"
  pure ()

theorem expectedClearDsDiscardMask_le_six (tr : EagerFallbackTrace) :
    expectedClearDsDiscardMask tr ≤ 6 := by
  unfold expectedClearDsDiscardMask
  split
  · decide
  · exact Nat.and_le_right

theorem evalEagerSteps_sound_bounds (tr : EagerFallbackTrace) (steps : List Nat) :
    (evalEagerSteps tr steps).1 ≤ 6 ∧
    ((evalEagerSteps tr steps).2 = true → (evalEagerSteps tr steps).1 = 0) := by
  induction steps with
  | nil => simp [evalEagerSteps]
  | cons s rest ih =>
    unfold evalEagerSteps
    match s with
    | 0 => exact ih
    | 1 => exact ih
    | 2 => simp
    | 3 => exact ⟨expectedClearDsDiscardMask_le_six tr, by simp⟩
    | 4 => simp
    | 5 => simp
    | 6 => simp
    | n + 7 => simp

theorem validateEagerFallback_discard_le_six (tr : EagerFallbackTrace)
    (h : validateEagerFallbackWithReason tr = .ok ()) :
    tr.claimedDiscardMask ≤ 6 := by
  unfold validateEagerFallbackWithReason at h
  simp only [Bind.bind, Except.bind] at h
  split at h; · simp at h
  split at h; · simp at h
  · rename_i hMask
    simp only [bne_iff_ne, ne_eq, Decidable.not_not] at hMask
    rw [hMask]
    unfold expectedEagerFallback
    split
    · decide
    · exact (evalEagerSteps_sound_bounds tr tr.steps).1

theorem validateEagerFallback_no_discard_when_undecided (tr : EagerFallbackTrace)
    (h : validateEagerFallbackWithReason tr = .ok ())
    (hU : tr.claimedUndecided = true) :
    tr.claimedDiscardMask = 0 := by
  unfold validateEagerFallbackWithReason at h
  simp only [Bind.bind, Except.bind] at h
  split at h; · simp at h
  split at h; · simp at h
  split at h; · simp at h
  split at h
  · simp at h
  · rename_i _ _ _ hNoDisc
    simp only [Bool.and_eq_true, bne_iff_ne, ne_eq, not_and, Decidable.not_not] at hNoDisc
    exact hNoDisc hU

theorem validateEagerFallback_null_ds_always_zero (tr : EagerFallbackTrace)
    (h : validateEagerFallbackWithReason tr = .ok ())
    (hNull : tr.openDs = 0) :
    tr.claimedDiscardMask = 0 ∧ tr.claimedUndecided = false := by
  unfold validateEagerFallbackWithReason at h
  simp only [Bind.bind, Except.bind] at h
  split at h; · simp at h
  split at h; · simp at h
  split at h; · simp at h
  · rename_i hMask hUndec
    simp only [bne_iff_ne, ne_eq, Decidable.not_not] at hMask hUndec
    simp [expectedEagerFallback, hNull] at hMask hUndec
    exact ⟨hMask, hUndec⟩

theorem validateEagerFallback_eq_expected (tr : EagerFallbackTrace)
    (h : validateEagerFallbackWithReason tr = .ok ()) :
    (tr.claimedDiscardMask, tr.claimedUndecided) = expectedEagerFallback tr := by
  unfold validateEagerFallbackWithReason at h
  simp only [Bind.bind, Except.bind] at h
  split at h; · simp at h
  split at h; · simp at h
  split at h; · simp at h
  · rename_i hMask hUndec
    simp only [bne_iff_ne, ne_eq, Decidable.not_not] at hMask hUndec
    exact Prod.ext hMask hUndec

end Dxmt9TbdrValidator
