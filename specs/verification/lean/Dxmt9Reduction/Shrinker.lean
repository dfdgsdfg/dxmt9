namespace Dxmt9Reduction.Shrinker

/-!
# Part B: Safe Counterexample Shrinker Soundness, Termination & 1-Minimality (R-VERIF-8.5, R-VERIF-17.1)

Pure Lean 4 formalization of stateful trace shrinking (delta-debugging / 1-minimal
counterexample minimization) for Ephyra & native property-based tests:
- Proves `deleteChunk` strictly reduces trace length whenever `pos < t.length ∧ len > 0`.
- Proves `shrinkStep` preserves BOTH stateful trace legality (`isValidTrace`) AND
  the failure witness (`fails`), while strictly reducing length.
- Defines `shrinkToFixpoint` via well-founded recursion on `t.length` (NO fuel parameter:
  termination is mathematically proven by Lean's kernel!).
- Proves `shrinkToFixpoint` ALWAYS returns a valid failing trace `t*` of length `≤ t.length`
  that is **1-minimal** (no single-element deletion yields another valid failing trace).
-/

/-- Stateful legality checker: returns `true` iff every operation in `ops` satisfies
`stepOk` from the running state starting at `s`. -/
def isValidTrace {S Op : Type} (stepOk : S → Op → Option S) : S → List Op → Bool
  | _, [] => true
  | s, op :: rest =>
    match stepOk s op with
    | some s' => isValidTrace stepOk s' rest
    | none => false

/-- Delete a contiguous slice `[pos, pos + len)` from `xs`. -/
def deleteChunk {α : Type} (xs : List α) (pos len : Nat) : List α :=
  xs.take pos ++ xs.drop (pos + len)

/-- Delete a single element at index `i`. -/
def deleteAt {α : Type} (xs : List α) (i : Nat) : List α :=
  deleteChunk xs i 1

theorem deleteChunk_length_lt {α : Type} (xs : List α) (pos len : Nat)
    (hPos : pos < xs.length) (hLen : 0 < len) :
    (deleteChunk xs pos len).length < xs.length := by
  unfold deleteChunk
  rw [List.length_append, List.length_take, List.length_drop]
  omega

theorem deleteAt_length_lt {α : Type} (xs : List α) (i : Nat) (h : i < xs.length) :
    (deleteAt xs i).length < xs.length :=
  deleteChunk_length_lt xs i 1 h (by omega)

/-- Generate all single-element deletion candidates `[deleteAt xs 0, ..., deleteAt xs (n-1)]`
along with proofs that every candidate is strictly shorter than `xs`. -/
def singleDeleteCandidates {α : Type} (xs : List α) : List (List α) :=
  (List.range xs.length).map (deleteAt xs)

private theorem mem_range_lt {i n : Nat} (h : i ∈ List.range n) : i < n :=
  List.mem_range.mp h

theorem singleDeleteCandidates_all_shorter {α : Type} {xs cand : List α}
    (hMem : cand ∈ singleDeleteCandidates xs) :
    cand.length < xs.length := by
  unfold singleDeleteCandidates at hMem
  rw [List.mem_map] at hMem
  rcases hMem with ⟨i, hi, heq⟩
  subst heq
  exact deleteAt_length_lt xs i (mem_range_lt hi)

/-- Generate all contiguous 2-element deletion candidates `[deleteChunk xs i 2 | i + 1 < n]`,
collapsing matched stateful pairs (e.g. balanced push/pop or begin/end noise). -/
def pairDeleteCandidates {α : Type} (xs : List α) : List (List α) :=
  (List.range (xs.length - 1)).map (fun i => deleteChunk xs i 2)

theorem pairDeleteCandidates_all_shorter {α : Type} {xs cand : List α}
    (hMem : cand ∈ pairDeleteCandidates xs) :
    cand.length < xs.length := by
  unfold pairDeleteCandidates at hMem
  rw [List.mem_map] at hMem
  rcases hMem with ⟨i, hi, heq⟩
  subst heq
  have hlt := mem_range_lt hi
  exact deleteChunk_length_lt xs i 2 (by omega) (by omega)

/-- Generate ddmin-style half-chunk + pair-deletion + single-element deletion candidates,
all strictly shorter than `xs` whenever `xs.length > 0`. -/
def ddminCandidates {α : Type} (xs : List α) : List (List α) :=
  let n := xs.length
  let half := n / 2
  let chunkCands :=
    if half > 1 then
      [deleteChunk xs 0 half, deleteChunk xs half (n - half)]
    else
      []
  chunkCands ++ pairDeleteCandidates xs ++ singleDeleteCandidates xs

theorem ddminCandidates_all_shorter {α : Type} {xs cand : List α}
    (hMem : cand ∈ ddminCandidates xs) :
    cand.length < xs.length := by
  unfold ddminCandidates at hMem
  dsimp only at hMem
  rw [List.mem_append] at hMem
  cases hMem with
  | inl hleft =>
    rw [List.mem_append] at hleft
    cases hleft with
    | inl hchunk =>
      split at hchunk
      · rename_i hgt
        simp only [List.mem_cons, List.not_mem_nil, or_false] at hchunk
        cases hchunk with
        | inl h1 =>
          subst h1
          exact deleteChunk_length_lt xs 0 (xs.length / 2) (by omega) (by omega)
        | inr h2 =>
          subst h2
          exact deleteChunk_length_lt xs (xs.length / 2) (xs.length - xs.length / 2)
            (by omega) (by omega)
      · simp at hchunk
    | inr hpair =>
      exact pairDeleteCandidates_all_shorter hpair
  | inr hsingle =>
    exact singleDeleteCandidates_all_shorter hsingle

/-- Combined witness predicate: a trace is an admissible counterexample iff it is BOTH
statefully legal (`isValidTrace`) AND reproduces the failure (`fails`). -/
def isWitness {S Op : Type} (stepOk : S → Op → Option S) (init : S)
    (fails : List Op → Bool) (t : List Op) : Bool :=
  isValidTrace stepOk init t && fails t

/-- Search a candidate list for the first trace satisfying `pred`. -/
def findFirst {α : Type} (pred : α → Bool) : List α → Option α
  | [] => none
  | x :: xs => if pred x then some x else findFirst pred xs

theorem findFirst_some_mem {α : Type} {pred : α → Bool} {xs : List α} {y : α}
    (h : findFirst pred xs = some y) : y ∈ xs ∧ pred y = true := by
  induction xs with
  | nil => cases h
  | cons x rest ih =>
    unfold findFirst at h
    cases hp : pred x
    · simp only [hp, Bool.false_eq_true, ↓reduceIte] at h
      have hr := ih h
      exact ⟨List.mem_cons_of_mem x hr.1, hr.2⟩
    · simp only [hp, ↓reduceIte] at h
      injection h with heq
      subst heq
      exact ⟨List.mem_cons_self, hp⟩

theorem findFirst_none_forall {α : Type} {pred : α → Bool} {xs : List α}
    (h : findFirst pred xs = none) : ∀ x, x ∈ xs → pred x = false := by
  induction xs with
  | nil => intro _ hm; cases hm
  | cons x rest ih =>
    unfold findFirst at h
    cases hp : pred x
    · simp only [hp, Bool.false_eq_true, ↓reduceIte] at h
      intro y hy
      cases hy with
      | head => exact hp
      | tail _ htail => exact ih h y htail
    · simp [hp] at h

/-- Single greedy shrink step: picks the first strictly shorter valid failing candidate. -/
def shrinkStep {S Op : Type} (stepOk : S → Op → Option S) (init : S)
    (fails : List Op → Bool) (t : List Op) : Option (List Op) :=
  findFirst (isWitness stepOk init fails) (ddminCandidates t)

/-- **Shrink-Step Soundness & Progress Theorem**: Any trace returned by `shrinkStep` is
strictly shorter, statefully legal, AND still reproduces the failure! -/
theorem shrinkStep_sound {S Op : Type} {stepOk : S → Op → Option S} {init : S}
    {fails : List Op → Bool} {t t' : List Op}
    (h : shrinkStep stepOk init fails t = some t') :
    t'.length < t.length ∧ isValidTrace stepOk init t' = true ∧ fails t' = true := by
  unfold shrinkStep at h
  have hf := findFirst_some_mem h
  have hlen := ddminCandidates_all_shorter hf.1
  have hw := hf.2
  unfold isWitness at hw
  simp only [Bool.and_eq_true] at hw
  exact ⟨hlen, hw.1, hw.2⟩

/-- **Well-Founded Terminating Fixpoint Shrinker (Zero Fuel!)**:
Repeatedly invokes `shrinkStep` until no candidate succeeds. Termination is proven
structurally by `termination_by t.length` using `shrinkStep_sound`. -/
def shrinkToFixpoint {S Op : Type} (stepOk : S → Op → Option S) (init : S)
    (fails : List Op → Bool) (t : List Op) : List Op :=
  match h : shrinkStep stepOk init fails t with
  | some t' =>
    have _ : t'.length < t.length := (shrinkStep_sound h).1
    shrinkToFixpoint stepOk init fails t'
  | none => t
termination_by t.length

/-- **Fixpoint Witness Preservation Theorem**: Starting from ANY valid failing trace `t`,
`shrinkToFixpoint` terminates and returns a trace `t*` that is shorter-or-equal, still
statefully legal, AND still reproduces the failure! -/
theorem shrinkToFixpoint_preserves_witness {S Op : Type}
    (stepOk : S → Op → Option S) (init : S) (fails : List Op → Bool) (t : List Op)
    (hValid : isValidTrace stepOk init t = true) (hFails : fails t = true) :
    let tStar := shrinkToFixpoint stepOk init fails t
    tStar.length ≤ t.length ∧ isValidTrace stepOk init tStar = true ∧ fails tStar = true := by
  induction t using shrinkToFixpoint.induct stepOk init fails with
  | case1 t t' hstep _ ih =>
    have heq : shrinkToFixpoint stepOk init fails t = shrinkToFixpoint stepOk init fails t' := by
      rw [shrinkToFixpoint]; split <;> simp_all
    dsimp only
    rw [heq]
    have hs := shrinkStep_sound hstep
    have hrec := ih hs.2.1 hs.2.2
    exact ⟨Nat.le_trans hrec.1 (Nat.le_of_lt hs.1), hrec.2.1, hrec.2.2⟩
  | case2 t hnone =>
    have heq : shrinkToFixpoint stepOk init fails t = t := by
      rw [shrinkToFixpoint]; split <;> simp_all
    dsimp only
    rw [heq]
    exact ⟨Nat.le_refl _, hValid, hFails⟩

/-- **1-Minimality Theorem**: At the trace `t* = shrinkToFixpoint ... t`, NO single-element
deletion `deleteAt t* i` (`i < t*.length`) is a valid failing trace! -/
theorem shrinkToFixpoint_one_minimal {S Op : Type}
    (stepOk : S → Op → Option S) (init : S) (fails : List Op → Bool) (t : List Op) :
    let tStar := shrinkToFixpoint stepOk init fails t
    ∀ i, i < tStar.length →
      isWitness stepOk init fails (deleteAt tStar i) = false := by
  induction t using shrinkToFixpoint.induct stepOk init fails with
  | case1 t t' hstep _ ih =>
    have heq : shrinkToFixpoint stepOk init fails t = shrinkToFixpoint stepOk init fails t' := by
      rw [shrinkToFixpoint]; split <;> simp_all
    dsimp only
    rw [heq]
    exact ih
  | case2 t hnone =>
    have heq : shrinkToFixpoint stepOk init fails t = t := by
      rw [shrinkToFixpoint]; split <;> simp_all
    dsimp only
    rw [heq]
    intro i hi
    unfold shrinkStep at hnone
    have hall := findFirst_none_forall hnone
    apply hall (deleteAt t i)
    unfold ddminCandidates
    dsimp only
    rw [List.mem_append]
    right
    unfold singleDeleteCandidates
    rw [List.mem_map]
    exact ⟨i, List.mem_range.mpr hi, rfl⟩

/-- **Adjacent Pair-Minimality Theorem**: At `t* = shrinkToFixpoint ... t`, NO contiguous
2-element deletion `deleteChunk t* i 2` (`i + 1 < t*.length`) is a valid failing trace! -/
theorem shrinkToFixpoint_pair_minimal {S Op : Type}
    (stepOk : S → Op → Option S) (init : S) (fails : List Op → Bool) (t : List Op) :
    let tStar := shrinkToFixpoint stepOk init fails t
    ∀ i, i + 1 < tStar.length →
      isWitness stepOk init fails (deleteChunk tStar i 2) = false := by
  induction t using shrinkToFixpoint.induct stepOk init fails with
  | case1 t t' hstep _ ih =>
    have heq : shrinkToFixpoint stepOk init fails t = shrinkToFixpoint stepOk init fails t' := by
      rw [shrinkToFixpoint]; split <;> simp_all
    dsimp only
    rw [heq]
    exact ih
  | case2 t hnone =>
    have heq : shrinkToFixpoint stepOk init fails t = t := by
      rw [shrinkToFixpoint]; split <;> simp_all
    dsimp only
    rw [heq]
    intro i hi
    unfold shrinkStep at hnone
    have hall := findFirst_none_forall hnone
    apply hall (deleteChunk t i 2)
    unfold ddminCandidates
    dsimp only
    rw [List.mem_append]
    left
    rw [List.mem_append]
    right
    unfold pairDeleteCandidates
    rw [List.mem_map]
    exact ⟨i, List.mem_range.mpr (by omega), rfl⟩

end Dxmt9Reduction.Shrinker
