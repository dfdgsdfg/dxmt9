namespace Dxmt9Query

/-!
# Tier 2b: Query Lifecycle, Replay Receipt & Occlusion Accumulation (R-VERIF-14.1)

Pure Lean 4 formalization of `src/dxmt9/metal/dxmt9_query_replay_receipt.hpp`
(`classifyReplayReceipt`) and pass-split occlusion sample conservation.
-/

inductive ReplayReceiptState where
  | pending
  | ready
  | superseded
  | failed
  deriving Repr, DecidableEq, BEq

def ReplayReceiptState.toNat : ReplayReceiptState → Nat
  | .pending => 0
  | .ready => 1
  | .superseded => 2
  | .failed => 3

/-- Exact mirror of `dxmt9::query::classifyReplayReceipt`. -/
def classifyReplayReceipt (captured admitted replayed : Nat) (terminal : Bool) :
    ReplayReceiptState :=
  if terminal || captured > admitted || replayed > admitted then
    .failed
  else if captured != admitted then
    .superseded
  else if replayed ≥ captured then
    .ready
  else
    .pending

theorem classifyReplayReceipt_ready_iff (captured admitted replayed : Nat) (terminal : Bool) :
    classifyReplayReceipt captured admitted replayed terminal = .ready ↔
      terminal = false ∧ captured = admitted ∧ replayed = captured := by
  unfold classifyReplayReceipt
  by_cases hfail : (terminal || decide (captured > admitted) || decide (replayed > admitted)) = true
  · simp only [hfail, ↓reduceIte, reduceCtorEq, false_iff, not_and]
    intro ht hca hrc
    simp only [Bool.or_eq_true, decide_eq_true_eq, ht, Bool.false_or] at hfail
    omega
  · have hfailF : (terminal || decide (captured > admitted) || decide (replayed > admitted)) = false := by
      cases hv : (terminal || decide (captured > admitted) || decide (replayed > admitted)) <;> simp_all
    simp only [hfailF, Bool.false_eq_true, ↓reduceIte]
    simp only [Bool.or_eq_false_iff, decide_eq_false_iff_not] at hfailF
    by_cases hne : captured ≠ admitted
    · have hneT : (captured != admitted) = true := bne_iff_ne.mpr hne
      simp only [hneT, ↓reduceIte, reduceCtorEq, false_iff, not_and]
      intro _ hca; exact absurd hca hne
    · have hca : captured = admitted := Classical.byContradiction hne
      have hneF : (captured != admitted) = false := by simp [hca]
      simp only [hneF, Bool.false_eq_true, ↓reduceIte]
      by_cases hrc : replayed ≥ captured
      · have hreq : replayed = captured := by omega
        simp [hfailF.1.1, hca, hreq]
      · simp only [hrc, ↓reduceIte, reduceCtorEq, false_iff, not_and]
        intro _ _ heq; omega

theorem classifyReplayReceipt_terminal_failed (captured admitted replayed : Nat) :
    classifyReplayReceipt captured admitted replayed true = .failed := by
  simp [classifyReplayReceipt]

theorem classifyReplayReceipt_superseded_of_newer_issue {captured admitted replayed : Nat}
    (hLt : captured < admitted) (hRep : replayed ≤ admitted) :
    classifyReplayReceipt captured admitted replayed false = .superseded := by
  unfold classifyReplayReceipt
  have h1 : (false || decide (captured > admitted) || decide (replayed > admitted)) = false := by
    simp only [Bool.false_or, Bool.or_eq_false_iff, decide_eq_false_iff_not]; omega
  have h2 : (captured != admitted) = true := bne_iff_ne.mpr (by omega)
  simp only [h1, Bool.false_eq_true, ↓reduceIte, h2]

/-- Occlusion sample conservation across arbitrary pass-split list partitions. -/
def sumSamples (xs : List Nat) : Nat :=
  xs.foldl (· + ·) 0

private theorem foldl_add_shift (xs : List Nat) (acc : Nat) :
    xs.foldl (· + ·) acc = acc + xs.foldl (· + ·) 0 := by
  induction xs generalizing acc with
  | nil => simp
  | cons x rest ih =>
    simp only [List.foldl_cons, Nat.zero_add]
    rw [ih (acc + x), ih x]
    omega

theorem sumSamples_append (xs ys : List Nat) :
    sumSamples (xs ++ ys) = sumSamples xs + sumSamples ys := by
  unfold sumSamples
  rw [List.foldl_append, foldl_add_shift]

end Dxmt9Query
