namespace Dxmt9State.ConstDirty

/-!
# PE Constant Dirty-Mask & Chunk-Cut Settlement Soundness (R-VERIF-11.3)

Pure Lean 4 formalization of `src/d3d9/pe/d3d9_pe_const_shadow.hpp` (`ConstShadow`:
`markDirtyRange`, `clearDirtyRange`, `recomputeDirtyBounds`, `dirtyRangeBelow`).
Proves that across arbitrary partial constant writes, bank/flat partial uploads,
and chunk cuts:
1. Every register whose logical PE value differs from the last uploaded value
   remains marked dirty (`dirtyCoversDiff`);
2. `[dirtyStart, dirtyEnd)` tightly bounds every dirty register (`boundsSound`);
3. `dirtyRangeBelow limit` returns the exact tight bounding range of all dirty
   registers strictly below `limit`.
-/

def kMaxRegisters : Nat := 256

structure DirtyShadow where
  bits : Nat → Bool := fun _ => false
  dirtyStart : Nat := 0
  dirtyEnd : Nat := 0

def scanBoundsAux (bits : Nat → Bool) (limit : Nat) : Nat → Option (Nat × Nat)
  | 0 => none
  | n + 1 =>
    let tail := scanBoundsAux bits limit n
    if n < limit && bits n then
      match tail with
      | none => some (n, n + 1)
      | some (lo, _) => some (lo, n + 1)
    else
      tail

def computeBounds (bits : Nat → Bool) (limit : Nat) : Nat × Nat :=
  match scanBoundsAux bits limit limit with
  | none => (0, 0)
  | some (lo, hi) => (lo, hi)

def recomputeDirtyBounds (sh : DirtyShadow) : DirtyShadow :=
  let (lo, hi) := computeBounds sh.bits kMaxRegisters
  { sh with dirtyStart := lo, dirtyEnd := hi }

def markDirtyRange (sh : DirtyShadow) (start end_ : Nat) : DirtyShadow :=
  let clampedEnd := min end_ kMaxRegisters
  if start ≥ clampedEnd then
    sh
  else
    let bits' := fun r => if start ≤ r && r < clampedEnd then true else sh.bits r
    let ds' := if sh.dirtyEnd > sh.dirtyStart then min sh.dirtyStart start else start
    let de' := if sh.dirtyEnd > sh.dirtyStart then max sh.dirtyEnd clampedEnd else clampedEnd
    { bits := bits', dirtyStart := ds', dirtyEnd := de' }

def clearDirtyRange (sh : DirtyShadow) (start end_ : Nat) : DirtyShadow :=
  if sh.dirtyEnd ≤ sh.dirtyStart then
    sh
  else
    let clampedEnd := min end_ kMaxRegisters
    if start ≥ clampedEnd then
      sh
    else if start ≤ sh.dirtyStart && clampedEnd ≥ sh.dirtyEnd then
      { bits := fun _ => false, dirtyStart := 0, dirtyEnd := 0 }
    else
      let bits' := fun r => if start ≤ r && r < clampedEnd then false else sh.bits r
      recomputeDirtyBounds { sh with bits := bits' }

def dirtyRangeBelow (sh : DirtyShadow) (limit : Nat) : Option (Nat × Nat) :=
  if sh.dirtyEnd ≤ sh.dirtyStart || limit == 0 then
    none
  else
    let capped := min limit kMaxRegisters
    if sh.dirtyStart ≥ capped then
      none
    else if sh.dirtyEnd ≤ capped then
      some (sh.dirtyStart, sh.dirtyEnd)
    else
      scanBoundsAux sh.bits capped capped

/-! ### Helper Lemmas on `scanBoundsAux` -/

theorem scanBoundsAux_none_iff (bits : Nat → Bool) (limit n : Nat) (hn : n ≤ limit) :
    scanBoundsAux bits limit n = none ↔ ∀ r, r < n → bits r = false := by
  induction n with
  | zero => simp [scanBoundsAux]
  | succ n ih =>
    unfold scanBoundsAux
    have hlt : n < limit := by omega
    cases hb : bits n
    · simp only [hlt, Bool.and_false, Bool.false_eq_true, ↓reduceIte]
      rw [ih (by omega)]
      constructor
      · intro hall r hr
        by_cases hrn : r = n
        · subst hrn; exact hb
        · exact hall r (by omega)
      · intro hall r hr
        exact hall r (by omega)
    · simp only [hlt, decide_true, Bool.and_self, ↓reduceIte]
      constructor
      · intro h
        cases htail : scanBoundsAux bits limit n <;> rw [htail] at h <;> cases h
      · intro hall
        have := hall n (Nat.lt_succ_self n)
        rw [hb] at this
        cases this

theorem scanBoundsAux_some_spec (bits : Nat → Bool) (limit n lo hi : Nat)
    (hn : n ≤ limit) (h : scanBoundsAux bits limit n = some (lo, hi)) :
    lo < hi ∧ hi ≤ n ∧
    bits lo = true ∧ bits (hi - 1) = true ∧
    ∀ r, r < n → bits r = true → lo ≤ r ∧ r < hi := by
  induction n generalizing lo hi with
  | zero => simp [scanBoundsAux] at h
  | succ n ih =>
    unfold scanBoundsAux at h
    have hlt : n < limit := by omega
    cases hb : bits n
    · simp only [hlt, hb, Bool.and_false, Bool.false_eq_true, ↓reduceIte] at h
      rcases ih lo hi (by omega) h with ⟨hlh, hhi, hblo, hbhi, hall⟩
      refine ⟨hlh, by omega, hblo, hbhi, fun r hr hbr => ?_⟩
      by_cases hrn : r = n
      · subst hrn; rw [hb] at hbr; cases hbr
      · exact hall r (by omega) hbr
    · simp only [hlt, hb, decide_true, Bool.and_self, ↓reduceIte] at h
      cases htail : scanBoundsAux bits limit n with
      | none =>
        rw [htail] at h
        injection h with hpair
        injection hpair with hlo hhi
        subst hlo; subst hhi
        have hnone := (scanBoundsAux_none_iff bits limit n (by omega)).mp htail
        refine ⟨by omega, Nat.le_refl _, hb, by simpa using hb, fun r hr hbr => ?_⟩
        by_cases hrn : r = n
        · subst hrn; omega
        · have := hnone r (by omega)
          rw [this] at hbr; cases hbr
      | some p =>
        rcases p with ⟨lo0, hi0⟩
        rw [htail] at h
        injection h with hpair
        injection hpair with hlo hhi
        subst hlo; subst hhi
        rcases ih lo0 hi0 (by omega) htail with ⟨hlh, hhi, hblo, _, hall⟩
        refine ⟨by omega, Nat.le_refl _, hblo, by simpa using hb, fun r hr hbr => ?_⟩
        by_cases hrn : r = n
        · subst hrn; omega
        · have := hall r (by omega) hbr
          omega

/-! ### Invariant: Tight Bounds & Dirty Covers Every Serial/Uploaded Difference -/

structure ConstInv (Val : Type) (serial uploaded : Nat → Val) (sh : DirtyShadow) : Prop where
  dirtyCoversDiff : ∀ r, r < kMaxRegisters → serial r ≠ uploaded r → sh.bits r = true
  boundsValid :
    (sh.dirtyStart = 0 ∧ sh.dirtyEnd = 0 ∧ ∀ r, r < kMaxRegisters → sh.bits r = false) ∨
    (sh.dirtyStart < sh.dirtyEnd ∧ sh.dirtyEnd ≤ kMaxRegisters ∧
     sh.bits sh.dirtyStart = true ∧ sh.bits (sh.dirtyEnd - 1) = true ∧
     ∀ r, r < kMaxRegisters → sh.bits r = true → sh.dirtyStart ≤ r ∧ r < sh.dirtyEnd)

theorem constInv_init {Val : Type} (initVal : Nat → Val) :
    ConstInv Val initVal initVal {} where
  dirtyCoversDiff := fun _ _ hne => absurd rfl hne
  boundsValid := Or.inl ⟨rfl, rfl, fun _ _ => rfl⟩

/-- Writing any slice `[start, end_)` into `serial` and calling `markDirtyRange` preserves `ConstInv`. -/
theorem markDirtyRange_preserves_inv {Val : Type} {serial uploaded : Nat → Val} {sh : DirtyShadow}
    (hInv : ConstInv Val serial uploaded sh) (start end_ : Nat) (newVals : Nat → Val) :
    let clampedEnd := min end_ kMaxRegisters
    let serial' := fun r => if start ≤ r && r < clampedEnd then newVals r else serial r
    ConstInv Val serial' uploaded (markDirtyRange sh start end_) := by
  unfold markDirtyRange
  dsimp only
  split
  · rename_i hge
    refine
      { dirtyCoversDiff := fun r hr hne => by
          have hout : (decide (start ≤ r) && decide (r < min end_ kMaxRegisters)) = false := by
            simp only [Bool.and_eq_false_iff, decide_eq_false_iff_not]; omega
          simp only [hout, Bool.false_eq_true, ↓reduceIte] at hne
          exact hInv.dirtyCoversDiff r hr hne
        boundsValid := hInv.boundsValid }
  · rename_i hlt
    have hstLt : start < min end_ kMaxRegisters := by omega
    refine
      { dirtyCoversDiff := fun r hr hne => ?_
        boundsValid := ?_ }
    · by_cases hin : start ≤ r ∧ r < min end_ kMaxRegisters
      · have htrue : (decide (start ≤ r) && decide (r < min end_ kMaxRegisters)) = true := by
          simp [hin.1, hin.2]
        simp [htrue]
      · have hout : (decide (start ≤ r) && decide (r < min end_ kMaxRegisters)) = false := by
          simp only [Bool.and_eq_false_iff, decide_eq_false_iff_not]; omega
        simp only [hout, Bool.false_eq_true, ↓reduceIte] at hne ⊢
        exact hInv.dirtyCoversDiff r hr hne
    · rcases hInv.boundsValid with ⟨h0, h1, _hnone⟩ | ⟨hlo, hhi, hbLo, hbHi, hall⟩
      · right
        have hnotGt : ¬(sh.dirtyEnd > sh.dirtyStart) := by omega
        simp only [hnotGt, ↓reduceIte]
        have hloIn : (decide (start ≤ start) && decide (start < min end_ kMaxRegisters)) = true := by
          simp; omega
        have hhiIn : (decide (start ≤ min end_ kMaxRegisters - 1) &&
            decide (min end_ kMaxRegisters - 1 < min end_ kMaxRegisters)) = true := by
          simp; omega
        refine ⟨hstLt, Nat.min_le_right _ _, by simp; exact Or.inl hstLt, by simp [hhiIn], fun r hr hbr => ?_⟩
        by_cases hin : start ≤ r ∧ r < min end_ kMaxRegisters
        · exact hin
        · have hout : (decide (start ≤ r) && decide (r < min end_ kMaxRegisters)) = false := by
            simp only [Bool.and_eq_false_iff, decide_eq_false_iff_not]; omega
          simp only [hout, Bool.false_eq_true, ↓reduceIte] at hbr
          rw [_hnone r hr] at hbr; cases hbr
      · right
        have hgt : sh.dirtyEnd > sh.dirtyStart := hlo
        simp only [hgt, ↓reduceIte]
        refine ⟨by omega, by omega, ?_, ?_, fun r hr hbr => ?_⟩
        · by_cases hmin : sh.dirtyStart ≤ start
          · rw [Nat.min_eq_left hmin]
            by_cases hin : start ≤ sh.dirtyStart ∧ sh.dirtyStart < min end_ kMaxRegisters
            · simp [hin.1, hin.2]
            · have hout : (decide (start ≤ sh.dirtyStart) &&
                  decide (sh.dirtyStart < min end_ kMaxRegisters)) = false := by
                simp only [Bool.and_eq_false_iff, decide_eq_false_iff_not]; omega
              simp [hout, hbLo]
          · rw [Nat.min_eq_right (by omega)]
            simp; exact Or.inl hstLt
        · by_cases hmax : sh.dirtyEnd ≥ min end_ kMaxRegisters
          · rw [Nat.max_eq_left hmax]
            by_cases hin : start ≤ sh.dirtyEnd - 1 ∧ sh.dirtyEnd - 1 < min end_ kMaxRegisters
            · simp [hin.1, hin.2]
            · have hout : (decide (start ≤ sh.dirtyEnd - 1) &&
                  decide (sh.dirtyEnd - 1 < min end_ kMaxRegisters)) = false := by
                simp only [Bool.and_eq_false_iff, decide_eq_false_iff_not]; omega
              simp [hout, hbHi]
          · rw [Nat.max_eq_right (by omega)]
            have hin : (decide (start ≤ min end_ kMaxRegisters - 1) &&
                decide (min end_ kMaxRegisters - 1 < min end_ kMaxRegisters)) = true := by
              simp; omega
            simp [hin]
        · by_cases hin : start ≤ r ∧ r < min end_ kMaxRegisters
          · omega
          · have hout : (decide (start ≤ r) && decide (r < min end_ kMaxRegisters)) = false := by
              simp only [Bool.and_eq_false_iff, decide_eq_false_iff_not]; omega
            simp only [hout, Bool.false_eq_true, ↓reduceIte] at hbr
            have := hall r hr hbr
            omega

/-- Uploading `[start, end_)` from `serial` into `uploaded` and calling `clearDirtyRange`
preserves `ConstInv` (including preserving every high dirty bit outside `[start, end_)`!). -/
theorem clearDirtyRange_preserves_inv {Val : Type} {serial uploaded : Nat → Val} {sh : DirtyShadow}
    (hInv : ConstInv Val serial uploaded sh) (start end_ : Nat) :
    let clampedEnd := min end_ kMaxRegisters
    let uploaded' := fun r => if start ≤ r && r < clampedEnd then serial r else uploaded r
    ConstInv Val serial uploaded' (clearDirtyRange sh start end_) := by
  unfold clearDirtyRange
  dsimp only
  split
  · rename_i hclean
    refine
      { dirtyCoversDiff := fun r hr hne => by
          by_cases hin : start ≤ r ∧ r < min end_ kMaxRegisters
          · have htrue : (decide (start ≤ r) && decide (r < min end_ kMaxRegisters)) = true := by
              simp [hin.1, hin.2]
            simp only [htrue, ↓reduceIte] at hne
            exact absurd rfl hne
          · have hout : (decide (start ≤ r) && decide (r < min end_ kMaxRegisters)) = false := by
              simp only [Bool.and_eq_false_iff, decide_eq_false_iff_not]; omega
            simp only [hout, Bool.false_eq_true, ↓reduceIte] at hne
            exact hInv.dirtyCoversDiff r hr hne
        boundsValid := hInv.boundsValid }
  · rename_i hdirty
    split
    · rename_i hge
      refine
        { dirtyCoversDiff := fun r hr hne => by
            have hout : (decide (start ≤ r) && decide (r < min end_ kMaxRegisters)) = false := by
              simp only [Bool.and_eq_false_iff, decide_eq_false_iff_not]; omega
            simp only [hout, Bool.false_eq_true, ↓reduceIte] at hne
            exact hInv.dirtyCoversDiff r hr hne
          boundsValid := hInv.boundsValid }
    · split
      · rename_i _ hcover
        simp only [Bool.and_eq_true, decide_eq_true_eq] at hcover
        refine
          { dirtyCoversDiff := fun r hr hne => by
              by_cases hin : start ≤ r ∧ r < min end_ kMaxRegisters
              · have htrue : (decide (start ≤ r) && decide (r < min end_ kMaxRegisters)) = true := by
                  simp [hin.1, hin.2]
                simp only [htrue, ↓reduceIte] at hne
                exact absurd rfl hne
              · have hout : (decide (start ≤ r) && decide (r < min end_ kMaxRegisters)) = false := by
                  simp only [Bool.and_eq_false_iff, decide_eq_false_iff_not]; omega
                simp only [hout, Bool.false_eq_true, ↓reduceIte] at hne
                have hbit := hInv.dirtyCoversDiff r hr hne
                rcases hInv.boundsValid with ⟨_, _, hnone⟩ | ⟨_, _, _, _, hall⟩
                · rw [hnone r hr] at hbit; cases hbit
                · have := hall r hr hbit; omega
            boundsValid := Or.inl ⟨rfl, rfl, fun _ _ => rfl⟩ }
      · unfold recomputeDirtyBounds computeBounds
        dsimp only
        let bits' : Nat → Bool :=
          fun r => if start ≤ r && r < min end_ kMaxRegisters then false else sh.bits r
        have hdiff : ∀ r, r < kMaxRegisters →
            serial r ≠ (if start ≤ r && r < min end_ kMaxRegisters then serial r else uploaded r) →
            bits' r = true := by
          intro r hr hne
          by_cases hin : start ≤ r ∧ r < min end_ kMaxRegisters
          · have htrue : (decide (start ≤ r) && decide (r < min end_ kMaxRegisters)) = true := by
              simp [hin.1, hin.2]
            simp only [htrue, ↓reduceIte] at hne
            exact absurd rfl hne
          · have hout : (decide (start ≤ r) && decide (r < min end_ kMaxRegisters)) = false := by
              simp only [Bool.and_eq_false_iff, decide_eq_false_iff_not]; omega
            simp only [hout, Bool.false_eq_true, ↓reduceIte] at hne
            simp only [bits', hout, Bool.false_eq_true, ↓reduceIte]
            exact hInv.dirtyCoversDiff r hr hne
        cases hscan : scanBoundsAux bits' kMaxRegisters kMaxRegisters with
        | none =>
          have hnone := (scanBoundsAux_none_iff bits' kMaxRegisters kMaxRegisters (Nat.le_refl _)).mp hscan
          exact ⟨hdiff, Or.inl ⟨rfl, rfl, hnone⟩⟩
        | some p =>
          rcases p with ⟨lo, hi⟩
          have hspec := scanBoundsAux_some_spec bits' kMaxRegisters kMaxRegisters lo hi (Nat.le_refl _) hscan
          exact ⟨hdiff, Or.inr hspec⟩

/-- `dirtyRangeBelow` returns `none` iff no dirty register exists `< min limit 256`, and returns
the exact tight bounding interval `(lo, hi)` otherwise. -/
theorem dirtyRangeBelow_sound {Val : Type} {serial uploaded : Nat → Val} {sh : DirtyShadow}
    (hInv : ConstInv Val serial uploaded sh) (limit : Nat) :
    let capped := min limit kMaxRegisters
    match dirtyRangeBelow sh limit with
    | none => ∀ r, r < capped → sh.bits r = false
    | some (lo, hi) =>
      lo < hi ∧ hi ≤ capped ∧
      sh.bits lo = true ∧ sh.bits (hi - 1) = true ∧
      ∀ r, r < capped → sh.bits r = true → lo ≤ r ∧ r < hi := by
  unfold dirtyRangeBelow
  by_cases hzero : (sh.dirtyEnd ≤ sh.dirtyStart || limit == 0) = true
  · simp only [hzero, ↓reduceIte]
    intro r hr
    simp only [Bool.or_eq_true, decide_eq_true_eq, beq_iff_eq] at hzero
    rcases hzero with hle | hl0
    · rcases hInv.boundsValid with ⟨_, _, hnone⟩ | ⟨hlo, _, _, _, _⟩
      · exact hnone r (by omega)
      · omega
    · omega
  · have hzeroF : (sh.dirtyEnd ≤ sh.dirtyStart || limit == 0) = false := by
      cases hv : (sh.dirtyEnd ≤ sh.dirtyStart || limit == 0) <;> simp_all
    simp only [hzeroF, Bool.false_eq_true, ↓reduceIte]
    simp only [Bool.or_eq_true, decide_eq_true_eq, beq_iff_eq, not_or] at hzero
    rcases hInv.boundsValid with ⟨h0, h1, _⟩ | ⟨hlo, hhi, hbLo, hbHi, hall⟩
    · omega
    · by_cases hge : sh.dirtyStart ≥ min limit kMaxRegisters
      · simp only [hge, ↓reduceIte]
        intro r hr
        cases hb : sh.bits r
        · rfl
        · have := hall r (by omega) hb; omega
      · simp only [hge, ↓reduceIte]
        by_cases hle : sh.dirtyEnd ≤ min limit kMaxRegisters
        · simp only [hle, ↓reduceIte]
          exact ⟨hlo, trivial, hbLo, hbHi, fun r hr hbr => hall r (by omega) hbr⟩
        · simp only [hle, ↓reduceIte]
          cases hscan : scanBoundsAux sh.bits (min limit kMaxRegisters) (min limit kMaxRegisters) with
          | none =>
            exact (scanBoundsAux_none_iff sh.bits _ _ (Nat.le_refl _)).mp hscan
          | some p =>
            rcases p with ⟨lo, hi⟩
            exact scanBoundsAux_some_spec sh.bits _ _ lo hi (Nat.le_refl _) hscan

end Dxmt9State.ConstDirty
