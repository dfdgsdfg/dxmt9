namespace Dxmt9Pass

/-!
# Tier 1b: Pass Store Elision & TBDR Barrier Soundness (R-VERIF-12.1..12.3)

Pure Lean 4 formalization of:
- `src/dxmt9/metal/dxmt9_tbdr_barrier_tracker.hpp` (`CbHazardTracker::subresourceMask`,
  3x3 `(consumerStage x producerStage)` monotonic barrier epoch matrix, RAW/WAR/WAW
  visibility classification);
- `src/dxmt9/metal/dxmt9_pass_store_elision.hpp` (abstract attachment memory
  refinement for `DontCare` load/store elision and dead-draw occlusion safety).
-/

def kAllSubresourcesMask : Nat := 18446744073709551615 -- 2^64 - 1

/-- Exact mirror of `CbHazardTracker::subresourceMask(mipLevel, slice)`. -/
def subresourceMask (mipLevel slice : Nat) : Nat :=
  if slice < 6 && mipLevel < 10 then
    1 <<< (slice * 10 + mipLevel)
  else if slice == 0 && mipLevel ≥ 10 && mipLevel < 14 then
    1 <<< (50 + mipLevel)
  else
    kAllSubresourcesMask

def subresourceBitIndex (mipLevel slice : Nat) : Option Nat :=
  if slice < 6 && mipLevel < 10 then
    some (slice * 10 + mipLevel)
  else if slice == 0 && mipLevel ≥ 10 && mipLevel < 14 then
    some (50 + mipLevel)
  else
    none

theorem subresourceBitIndex_lt_64 {mip slice idx : Nat}
    (h : subresourceBitIndex mip slice = some idx) : idx < 64 := by
  unfold subresourceBitIndex at h
  split at h
  · rename_i h1
    simp only [Bool.and_eq_true, decide_eq_true_eq] at h1
    injection h with heq; subst heq; omega
  · split at h
    · rename_i _ h2
      simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at h2
      injection h with heq; subst heq; omega
    · cases h

/-- Distinct in-range `(mip, slice)` pairs map to strictly distinct bit indices in `0..63`. -/
theorem subresourceBitIndex_injective {m1 s1 m2 s2 i1 i2 : Nat}
    (h1 : subresourceBitIndex m1 s1 = some i1)
    (h2 : subresourceBitIndex m2 s2 = some i2)
    (hne : m1 ≠ m2 ∨ s1 ≠ s2) : i1 ≠ i2 := by
  unfold subresourceBitIndex at h1 h2
  split at h1 <;> split at h2
  · rename_i ha hb
    simp only [Bool.and_eq_true, decide_eq_true_eq] at ha hb
    injection h1 with e1; injection h2 with e2
    subst e1; subst e2; omega
  · split at h2
    · rename_i ha _ hb
      simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at ha hb
      injection h1 with e1; injection h2 with e2
      subst e1; subst e2; omega
    · cases h2
  · split at h1
    · rename_i _ ha hb
      simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at ha hb
      injection h1 with e1; injection h2 with e2
      subst e1; subst e2; omega
    · cases h1
  · split at h1
    · split at h2
      · simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at *
        injection h1 with e1; injection h2 with e2
        subst e1; subst e2; omega
      · cases h2
    · cases h1

/-- Out-of-range `(mip, slice)` fails closed to `kAllSubresourcesMask`. -/
theorem subresourceMask_fail_closed {mip slice : Nat}
    (h : subresourceBitIndex mip slice = none) :
    subresourceMask mip slice = kAllSubresourcesMask := by
  unfold subresourceBitIndex at h
  unfold subresourceMask
  split at h
  · cases h
  · rename_i h1
    have h1F : (decide (slice < 6) && decide (mip < 10)) = false := by
      cases hv : (decide (slice < 6) && decide (mip < 10)) <;> simp_all
    simp only [h1F, Bool.false_eq_true, ↓reduceIte]
    split at h
    · cases h
    · rename_i h2
      have h2F : (slice == 0 && decide (mip ≥ 10) && decide (mip < 14)) = false := by
        cases hv : (slice == 0 && decide (mip ≥ 10) && decide (mip < 14)) <;> simp_all
      simp only [h2F, Bool.false_eq_true, ↓reduceIte]

/-! ### 3x3 Monotonic Stage Barrier Matrix (`waited[consumer][producer]`) -/

def kNumStages : Nat := 3 -- 0=Blit, 1=Vertex, 2=Fragment

structure BarrierMatrix where
  waited : Nat → Nat → Nat := fun _ _ => 0

def recordBarrier (m : BarrierMatrix) (consumer producer epoch : Nat) : BarrierMatrix :=
  { waited := fun c p =>
      if c == consumer && p == producer then max (m.waited c p) epoch else m.waited c p }

def isSatisfied (m : BarrierMatrix) (consumer producer hazardEpoch : Nat) : Bool :=
  hazardEpoch ≤ m.waited consumer producer

/-- Recording a barrier on `(c, p1)` NEVER falsely satisfies an unrelated producer stage `p2 ≠ p1`. -/
theorem barrier_no_cross_producer_clobber (m : BarrierMatrix) (c p1 p2 epoch : Nat)
    (hne : p1 ≠ p2) :
    (recordBarrier m c p1 epoch).waited c p2 = m.waited c p2 := by
  unfold recordBarrier
  have hnef : (p2 == p1) = false := beq_false_of_ne (Ne.symm hne)
  simp [hnef]

theorem barrier_monotone (m : BarrierMatrix) (c p c0 p0 epoch : Nat) :
    m.waited c0 p0 ≤ (recordBarrier m c p epoch).waited c0 p0 := by
  unfold recordBarrier
  dsimp only
  split <;> omega

theorem barrier_satisfies_target (m : BarrierMatrix) (c p epoch : Nat) :
    isSatisfied (recordBarrier m c p epoch) c p epoch = true := by
  unfold isSatisfied recordBarrier
  simp only [beq_self_eq_true, Bool.and_self, ↓reduceIte, decide_eq_true_eq]
  omega

/-- Hazard classification: RAW and WAW require device visibility; WAR is execution-only. -/
inductive HazardKind where
  | raw
  | war
  | waw
  deriving Repr, DecidableEq, BEq

def needsDeviceVisibility : HazardKind → Bool
  | .raw => true
  | .waw => true
  | .war => false

theorem raw_waw_require_device_visibility (hk : HazardKind) :
    (hk = .raw ∨ hk = .waw) → needsDeviceVisibility hk = true := by
  intro h
  rcases h with rfl | rfl <;> rfl

/-! ### Pass Store & Load Elision Refinement (R-VERIF-12.1) -/

inductive LoadAction where
  | load
  | clear (val : Nat)
  | dontCare
  deriving Repr, DecidableEq, BEq

inductive StoreAction where
  | store
  | dontCare
  deriving Repr, DecidableEq, BEq

/-- One abstract pass over a single attachment:
- `loadAct`: how tile memory initializes from backing memory;
- `readsBeforeWrite`: whether any draw reads the tile before a full overwrite;
- `writeVal`: optional full overwrite produced by the pass;
- `storeAct`: whether tile memory writes back to backing memory. -/
structure AbstractPass where
  loadAct : LoadAction
  readsBeforeWrite : Bool
  writeVal : Option Nat
  storeAct : StoreAction
  deriving Repr, DecidableEq, BEq

def evalPass (mem : Nat) (p : AbstractPass) : Nat × Nat :=
  -- returns (observedReadVal, nextMem)
  let tile0 :=
    match p.loadAct with
    | .load => mem
    | .clear v => v
    | .dontCare => 0
  let observed := if p.readsBeforeWrite then tile0 else 0
  let tile1 :=
    match p.writeVal with
    | some v => v
    | none => tile0
  let nextMem :=
    match p.storeAct with
    | .store => tile1
    | .dontCare => mem
  (observed, nextMem)

/-- Replacing `LoadAction.load` with `LoadAction.dontCare` is sound iff the pass does NOT read
before writing AND unconditionally overwrites the attachment (`writeVal = some v`). -/
theorem dontCare_load_refines_load (mem v : Nat) (st : StoreAction) :
    evalPass mem { loadAct := .dontCare, readsBeforeWrite := false, writeVal := some v, storeAct := st } =
    evalPass mem { loadAct := .load, readsBeforeWrite := false, writeVal := some v, storeAct := st } := by
  simp [evalPass]

/-- Replacing `StoreAction.store` with `StoreAction.dontCare` on pass 1 is sound when pass 2
does not depend on `mem` (i.e. `loadAct` is `clear` or `dontCare` and overwrites on store). -/
theorem dontCare_store_refines_before_clear (mem : Nat) (p1 : AbstractPass) (cv : Nat)
    (p2 : AbstractPass) (hClear : p2.loadAct = .clear cv) (hStore : p2.storeAct = .store) :
    let (_, m1a) := evalPass mem { p1 with storeAct := .dontCare }
    let (_, m1b) := evalPass mem { p1 with storeAct := .store }
    evalPass m1a p2 = evalPass m1b p2 := by
  simp [evalPass, hClear, hStore]

/-! ### UMA Constant Ring Subpass Replay Gate & Monotonic Cursor Safety (R-VERIF-12.4) -/

inductive SubpassReplayGate where
  | allow
  | blockedQuery
  | blockedUmaNoRing
  deriving Repr, DecidableEq, BEq

/-- Exact mirror of `subpassReplayBlocker(island, hasUmaConstRing)` in
`src/dxmt9/metal/dxmt9_direct_metal_encoder.hpp`. -/
def evalSubpassReplayGate (hasQuery hasUma hasUmaRing : Bool) : SubpassReplayGate :=
  if hasQuery then .blockedQuery
  else if hasUma && !hasUmaRing then .blockedUmaNoRing
  else .allow

/-- Exact mirror of `!islandHasUma` pass-hoist guard on UMA-const islands. -/
def allowIslandHoist (hasUma : Bool) : Bool := !hasUma

theorem subpassReplayGate_query_always_blocks (hasUma hasUmaRing : Bool) :
    evalSubpassReplayGate true hasUma hasUmaRing = .blockedQuery := by
  rfl

theorem subpassReplayGate_uma_without_ring_blocks :
    evalSubpassReplayGate false true false = .blockedUmaNoRing := by
  rfl

theorem subpassReplayGate_uma_with_ring_allows_no_hoist :
    evalSubpassReplayGate false true true = .allow ∧ allowIslandHoist true = false := by
  exact ⟨rfl, rfl⟩

/-- Non-decreasing list of UMA ring cursors across passes in original chunk order. -/
def nonDecreasing : List Nat → Prop
  | [] => True
  | [_] => True
  | a :: b :: rest => a ≤ b ∧ nonDecreasing (b :: rest)

theorem nonDecreasing_head_le_all {a : Nat} {xs : List Nat}
    (h : nonDecreasing (a :: xs)) : ∀ x ∈ xs, a ≤ x := by
  induction xs generalizing a with
  | nil => intro x hx; cases hx
  | cons b rest ih =>
    rcases h with ⟨hab, hrest⟩
    intro x hx
    cases hx with
    | head => exact hab
    | tail _ hmem => exact Nat.le_trans hab (ih hrest x hmem)

/-- Under in-order execution (`allowIslandHoist true = false`), for ANY mid-chunk CB split
`xs = prefix ++ suffix` of a non-decreasing UMA cursor list, every cursor in `prefix` is
`≤` every cursor in `suffix`. Hence retiring `prefix`'s high-water cursor on CB #1
completion can NEVER overtake or release any UMA slice still read by CB #2 (`suffix`). -/
theorem inOrder_split_preserves_cursor_order (pref suff : List Nat)
    (hMono : nonDecreasing (pref ++ suff)) :
    ∀ p ∈ pref, ∀ s ∈ suff, p ≤ s := by
  induction pref with
  | nil => intro p hp; cases hp
  | cons a rest ih =>
    intro p hp s hs
    cases hp with
    | head =>
      have hall := nonDecreasing_head_le_all hMono
      exact hall s (List.mem_append_right rest hs)
    | tail _ hmem =>
      have htail : nonDecreasing (rest ++ suff) := by
        cases hEq : rest ++ suff with
        | nil => trivial
        | cons b tl =>
          rw [List.cons_append, hEq] at hMono
          exact hMono.2
      exact ih htail p hmem s hs

end Dxmt9Pass
