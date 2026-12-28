namespace Dxmt9State.PsoMemo

/-!
# Direct PSO Memo Soundness (R-VERIF-11.2)

Pure Lean 4 formalization of `src/dxmt9/metal/dxmt9_direct_pso_memo.hpp`
(`DirectPsoMemo`, 128-set 2-way associative memo with round-robin victim).
Proves that for ANY canonical serial pipeline compiler `oracle : Input → Ready`:
- `find` never returns a non-ready (`handle = 0`) or mismatched pipeline;
- `insert` with `handle = 0` (failed compilation) is a strict no-op;
- `insert` with `ready = oracle input` preserves memo soundness across arbitrary
  insertions, collisions, evictions, and `clear` operations.
-/

def kSets : Nat := 128

structure DirectPsoReady where
  handle : Nat := 0
  samplerLodBias : Bool := false
  fragmentlessDepthOnly : Bool := false
  deriving Repr, DecidableEq, BEq

structure Way (Input : Type) where
  inputs : Input
  pso : DirectPsoReady := {}
  deriving Repr, DecidableEq, BEq

structure MemoSet (Input : Type) where
  way0 : Way Input
  way1 : Way Input
  next : Bool := false
  deriving Repr, DecidableEq, BEq

structure Memo (Input : Type) where
  sets : Nat → MemoSet Input

def Memo.empty {Input : Type} (defaultInput : Input) : Memo Input :=
  { sets := fun _ => { way0 := { inputs := defaultInput }, way1 := { inputs := defaultInput }, next := false } }

def Memo.find {Input : Type} [DecidableEq Input] (setIdx : Input → Nat)
    (m : Memo Input) (input : Input) : Option DirectPsoReady :=
  let s := m.sets (setIdx input % kSets)
  if s.way0.pso.handle != 0 && s.way0.inputs == input then
    some s.way0.pso
  else if s.way1.pso.handle != 0 && s.way1.inputs == input then
    some s.way1.pso
  else
    none

def Memo.insert {Input : Type} (setIdx : Input → Nat)
    (m : Memo Input) (input : Input) (ready : DirectPsoReady) : Memo Input :=
  if ready.handle == 0 then
    m
  else
    let idx := setIdx input % kSets
    let s := m.sets idx
    let s' :=
      if !s.next then
        { s with way0 := { inputs := input, pso := ready }, next := true }
      else
        { s with way1 := { inputs := input, pso := ready }, next := false }
    { sets := fun i => if i == idx then s' else m.sets i }

def Memo.clear {Input : Type} (m : Memo Input) : Memo Input :=
  { sets := fun i =>
      let s := m.sets i
      { way0 := { s.way0 with pso := {} }
      , way1 := { s.way1 with pso := {} }
      , next := false } }

/-- Every populated entry in every set has non-zero handle and matches `oracle way.inputs`. -/
def MemoValid {Input : Type} (oracle : Input → DirectPsoReady) (m : Memo Input) : Prop :=
  ∀ i,
    ((m.sets i).way0.pso.handle ≠ 0 → (m.sets i).way0.pso = oracle (m.sets i).way0.inputs) ∧
    ((m.sets i).way1.pso.handle ≠ 0 → (m.sets i).way1.pso = oracle (m.sets i).way1.inputs)

theorem memo_empty_valid {Input : Type} (oracle : Input → DirectPsoReady) (d : Input) :
    MemoValid oracle (Memo.empty d) := by
  intro i
  exact ⟨fun h => absurd rfl h, fun h => absurd rfl h⟩

theorem memo_clear_valid {Input : Type} (oracle : Input → DirectPsoReady) (m : Memo Input) :
    MemoValid oracle (Memo.clear m) := by
  intro i
  exact ⟨fun h => absurd rfl h, fun h => absurd rfl h⟩

theorem memo_insert_zero_noop {Input : Type} (setIdx : Input → Nat)
    (m : Memo Input) (input : Input) (ready : DirectPsoReady)
    (hz : ready.handle = 0) :
    Memo.insert setIdx m input ready = m := by
  unfold Memo.insert
  simp [hz]

theorem memo_insert_preserves_valid {Input : Type} (setIdx : Input → Nat)
    (oracle : Input → DirectPsoReady) {m : Memo Input}
    (hInv : MemoValid oracle m) (input : Input) (ready : DirectPsoReady)
    (hOracle : ready.handle ≠ 0 → ready = oracle input) :
    MemoValid oracle (Memo.insert setIdx m input ready) := by
  unfold Memo.insert
  split
  · exact hInv
  · rename_i hnz
    have hne0 : ready.handle ≠ 0 := by
      simp only [beq_iff_eq] at hnz; exact hnz
    have heq := hOracle hne0
    intro i
    dsimp only
    by_cases hi : i = setIdx input % kSets
    · subst hi
      simp only [beq_self_eq_true, ↓reduceIte]
      cases hn : (m.sets (setIdx input % kSets)).next
      · simp only [Bool.not_false, ↓reduceIte]
        exact ⟨fun _ => heq, (hInv _).2⟩
      · simp only [Bool.not_true, Bool.false_eq_true, ↓reduceIte]
        exact ⟨(hInv _).1, fun _ => heq⟩
    · have hnef : (i == setIdx input % kSets) = false := beq_false_of_ne hi
      simp only [hnef, Bool.false_eq_true, ↓reduceIte]
      exact hInv i

/-- Soundness of `Memo.find`: any hit returns a ready (`handle ≠ 0`) pipeline identical to `oracle input`. -/
theorem memo_find_sound {Input : Type} [DecidableEq Input] (setIdx : Input → Nat)
    (oracle : Input → DirectPsoReady) {m : Memo Input}
    (hInv : MemoValid oracle m) {input : Input} {r : DirectPsoReady}
    (hFind : Memo.find setIdx m input = some r) :
    r.handle ≠ 0 ∧ r = oracle input := by
  unfold Memo.find at hFind
  dsimp only at hFind
  split at hFind
  · rename_i h0
    injection hFind with heq
    subst heq
    simp only [Bool.and_eq_true, bne_iff_ne, beq_iff_eq] at h0
    refine ⟨h0.1, ?_⟩
    rw [(hInv _).1 h0.1, h0.2]
  · split at hFind
    · rename_i _ h1
      injection hFind with heq
      subst heq
      simp only [Bool.and_eq_true, bne_iff_ne, beq_iff_eq] at h1
      refine ⟨h1.1, ?_⟩
      rw [(hInv _).2 h1.1, h1.2]
    · cases hFind

/-- Flat slot-lookup kernel extracted to `dxmt9_pipeline_policy_tables.generated.hpp`:
returns `1` for way0, `2` for way1, or `0` for miss. -/
def psoMemoLookupWay (way0Handle : Nat) (way0Match : Bool)
    (way1Handle : Nat) (way1Match : Bool) : Nat :=
  if way0Handle != 0 && way0Match then 1
  else if way1Handle != 0 && way1Match then 2
  else 0

/-- Flat victim-selection kernel extracted to `dxmt9_pipeline_policy_tables.generated.hpp`:
returns `0` (no-op on failed compile), `1` (way0), or `2` (way1). -/
def psoMemoInsertTargetWay (readyHandle : Nat) (nextBit : Bool) : Nat :=
  if readyHandle == 0 then 0
  else if !nextBit then 1
  else 2

theorem psoMemoLookupWay_eq_find {Input : Type} [DecidableEq Input] (setIdx : Input → Nat)
    (m : Memo Input) (input : Input) :
    let s := m.sets (setIdx input % kSets)
    let w := psoMemoLookupWay s.way0.pso.handle (s.way0.inputs == input)
                              s.way1.pso.handle (s.way1.inputs == input)
    Memo.find setIdx m input =
      if w == 1 then some s.way0.pso else if w == 2 then some s.way1.pso else none := by
  unfold Memo.find psoMemoLookupWay
  dsimp only
  split <;> simp_all
  split <;> simp_all

theorem psoMemoInsertTargetWay_zero_iff (readyHandle : Nat) (nextBit : Bool) :
    psoMemoInsertTargetWay readyHandle nextBit = 0 ↔ readyHandle = 0 := by
  unfold psoMemoInsertTargetWay
  cases h0 : (readyHandle == 0) <;> cases nextBit <;> simp_all

-- ============================================================================
-- F-BACK-47.1: Dirty-Tracked FFP Key Cache & Unified 4-Mode DirectPsoInputs
-- ============================================================================

structure FfpVsCacheToken where
  resetGen : Nat
  rsKeyVer : Nat
  tssVer : Nat
  lightVer : Nat
  deriving Repr, DecidableEq, BEq

structure FfpPsCacheToken where
  resetGen : Nat
  rsKeyVer : Nat
  tssVer : Nat
  texShapeGen : Nat
  isPoint : Bool
  hasProgVs : Bool
  deriving Repr, DecidableEq, BEq

structure FfpKeyCacheEntry (Tok Key : Type) where
  valid : Bool := false
  token : Tok
  key : Key
  deriving Repr, DecidableEq, BEq

def ffpKeyCacheHit {Tok Key : Type} [DecidableEq Tok]
    (entry : FfpKeyCacheEntry Tok Key) (liveTok : Tok) : Bool :=
  entry.valid && entry.token == liveTok

/-- Semantic token refinement: if every input mutation advances the token
    tuple (never leaving an older token paired with a different oracle key),
    any cache hit returns the exact recomputed FFP key. -/
theorem ffpKeyCache_hit_refines_oracle {Tok Key : Type} [DecidableEq Tok]
    (entry : FfpKeyCacheEntry Tok Key) (liveTok : Tok) (oracleKey : Key)
    (hInv : entry.valid = true → entry.key = oracleKey ∨ entry.token ≠ liveTok)
    (hHit : ffpKeyCacheHit entry liveTok = true) :
    entry.key = oracleKey := by
  unfold ffpKeyCacheHit at hHit
  simp only [Bool.and_eq_true, beq_iff_eq] at hHit
  rcases hInv hHit.1 with hEq | hNe
  · exact hEq
  · exact absurd hHit.2 hNe

/-- Four-mode unified `(vs, ps)` draw key input (`Prog+Prog`, `Ffp+Prog`, `Prog+Ffp`, `Ffp+Ffp`). -/
structure UnifiedPsoInput (ProgBase VsKey PsKey : Type) where
  base : ProgBase
  vsIsProg : Bool
  psIsProg : Bool
  ffpDeclLayoutHash : Nat
  ffpVsKey : Option VsKey
  ffpPsKey : Option PsKey
  deriving Repr, DecidableEq, BEq

def unifiedPsoInputCanonical {ProgBase VsKey PsKey : Type}
    (u : UnifiedPsoInput ProgBase VsKey PsKey) : Prop :=
  (u.vsIsProg = true → u.ffpVsKey = none ∧ u.ffpDeclLayoutHash = 0) ∧
  (u.vsIsProg = false → u.ffpVsKey.isSome = true) ∧
  (u.psIsProg = true → u.ffpPsKey = none) ∧
  (u.psIsProg = false → u.ffpPsKey.isSome = true)

theorem unified_memo_find_sound {ProgBase VsKey PsKey : Type}
    [DecidableEq ProgBase] [DecidableEq VsKey] [DecidableEq PsKey]
    (setIdx : UnifiedPsoInput ProgBase VsKey PsKey → Nat)
    (oracle : UnifiedPsoInput ProgBase VsKey PsKey → DirectPsoReady)
    {m : Memo (UnifiedPsoInput ProgBase VsKey PsKey)}
    (hInv : MemoValid oracle m)
    {input : UnifiedPsoInput ProgBase VsKey PsKey} {r : DirectPsoReady}
    (hFind : Memo.find setIdx m input = some r) :
    r.handle ≠ 0 ∧ r = oracle input :=
  memo_find_sound setIdx oracle hInv hFind

theorem unified_modes_never_collide {ProgBase VsKey PsKey : Type}
    (a b : UnifiedPsoInput ProgBase VsKey PsKey)
    (hMode : a.vsIsProg ≠ b.vsIsProg ∨ a.psIsProg ≠ b.psIsProg) :
    a ≠ b := by
  intro heq
  subst heq
  rcases hMode with h | h <;> exact h rfl

/-- Negative control: omitting `hasProgVs` from the FFP pixel key cache token
    produces a stale hit when switching between FFP VS and programmable VS. -/
theorem buggy_omitting_hasProgVs_in_ffp_ps_cache_refuted :
    let tokFfpVs : FfpPsCacheToken := { resetGen := 1, rsKeyVer := 2, tssVer := 3, texShapeGen := 4, isPoint := false, hasProgVs := false }
    let tokProgVs : FfpPsCacheToken := { resetGen := 1, rsKeyVer := 2, tssVer := 3, texShapeGen := 4, isPoint := false, hasProgVs := true }
    let buggySameTok : Bool :=
      tokFfpVs.resetGen == tokProgVs.resetGen &&
      tokFfpVs.rsKeyVer == tokProgVs.rsKeyVer &&
      tokFfpVs.tssVer == tokProgVs.tssVer &&
      tokFfpVs.texShapeGen == tokProgVs.texShapeGen &&
      tokFfpVs.isPoint == tokProgVs.isPoint
    buggySameTok = true ∧ (tokFfpVs == tokProgVs) = false := by
  decide

end Dxmt9State.PsoMemo
