namespace Dxmt9Lifetime

/-!
# Tier 2a: Resource Lifetime, Dual Waterline, Slot Table & Warm Pin Cache (R-VERIF-13.1..13.2)

Pure Lean 4 formalization of:
- `src/dxmt9/resources/dxmt9_mark_reclaim_predicates.hpp` (`canReclaimRecord`, `markStampUpper`)
- `src/dxmt9/resources/dxmt9_replay_waterline.hpp` (`ReplayWaterlineTracker` unbounded protocol)
- `src/d3d9/provider/device_c_warm_pin_cache.hpp` (eviction safety predicate)
- Generation-tagged slot table ABA safety (`kMaxGeneration = 0xffffffff`).
-/

def kMaxGeneration : Nat := 4294967295

def canReclaimRecord (destroyPending : Bool) (lastUsedSeqId completedSeqId : Nat) : Bool :=
  destroyPending && decide (lastUsedSeqId ≤ completedSeqId)

-- W1.4: Unified retirement predicate requiring explicit `replayResident` flag.
def isResourceRetired (lastUsedSeqId completedSeqId : Nat) (replayResident : Bool) : Bool :=
  decide (lastUsedSeqId ≤ completedSeqId) && !replayResident

def canReclaimRetiredRecord (destroyPending : Bool) (lastUsedSeqId completedSeqId : Nat)
    (replayResident : Bool) : Bool :=
  destroyPending && isResourceRetired lastUsedSeqId completedSeqId replayResident

theorem isResourceRetired_sound {lastUsed completed : Nat} {replayResident : Bool}
    (h : isResourceRetired lastUsed completed replayResident = true) :
    lastUsed ≤ completed ∧ replayResident = false := by
  unfold isResourceRetired at h
  simp only [Bool.and_eq_true, decide_eq_true_eq, Bool.not_eq_true'] at h
  exact h

theorem canReclaimRetiredRecord_sound {destroyPending : Bool} {lastUsed completed : Nat}
    {replayResident : Bool}
    (h : canReclaimRetiredRecord destroyPending lastUsed completed replayResident = true) :
    destroyPending = true ∧ lastUsed ≤ completed ∧ replayResident = false := by
  unfold canReclaimRetiredRecord at h
  simp only [Bool.and_eq_true] at h
  exact ⟨h.1, isResourceRetired_sound h.2⟩

def markStampUpper (current stamp : Nat) : Nat :=
  if stamp > current then stamp else current

theorem markStampUpper_monotone (current stamp : Nat) :
    current ≤ markStampUpper current stamp ∧ stamp ≤ markStampUpper current stamp := by
  unfold markStampUpper
  split <;> omega

theorem canReclaimRecord_sound {destroyPending : Bool} {lastUsed completed : Nat}
    (h : canReclaimRecord destroyPending lastUsed completed = true) :
    destroyPending = true ∧ lastUsed ≤ completed := by
  unfold canReclaimRecord at h
  simp only [Bool.and_eq_true, decide_eq_true_eq] at h
  exact h

/-! ### Unbounded Replay Waterline Tracker (`ReplayWaterlineTracker`) -/

structure WaterlineState where
  nextToken : Nat := 0
  completedWaterline : Nat := 0
  retired : Nat → Bool := fun _ => false

def advanceWaterlineAux (retired : Nat → Bool) : Nat → Nat → Nat
  | 0, cur => cur
  | fuel + 1, cur =>
    if retired (cur + 1) then
      advanceWaterlineAux retired fuel (cur + 1)
    else
      cur

def beginToken (s : WaterlineState) : WaterlineState × Nat :=
  let tok := s.nextToken + 1
  ({ s with nextToken := tok }, tok)

def endToken (s : WaterlineState) (tok : Nat) : WaterlineState :=
  if tok == 0 || tok ≤ s.completedWaterline then
    s
  else
    let ret' := fun t => if t == tok then true else s.retired t
    let wl' := advanceWaterlineAux ret' s.nextToken s.completedWaterline
    { s with completedWaterline := wl', retired := ret' }

def isResident (s : WaterlineState) (lastReplaySeq : Nat) : Bool :=
  lastReplaySeq > s.completedWaterline

structure WaterlineInv (s : WaterlineState) : Prop where
  wlLeNext : s.completedWaterline ≤ s.nextToken
  allBelowRetired : ∀ t, 1 ≤ t → t ≤ s.completedWaterline → s.retired t = true
  noneAboveNext : ∀ t, t > s.nextToken → s.retired t = false

theorem advanceWaterlineAux_preserves (retired : Nat → Bool) (nextTok : Nat)
    (hAbove : ∀ t, t > nextTok → retired t = false) :
    ∀ fuel cur, cur ≤ nextTok →
      (∀ t, 1 ≤ t → t ≤ cur → retired t = true) →
      let cur' := advanceWaterlineAux retired fuel cur
      cur ≤ cur' ∧ cur' ≤ nextTok ∧ ∀ t, 1 ≤ t → t ≤ cur' → retired t = true := by
  intro fuel
  induction fuel with
  | zero =>
    intro cur hle hall
    exact ⟨Nat.le_refl _, hle, hall⟩
  | succ fuel ih =>
    intro cur hle hall
    unfold advanceWaterlineAux
    cases hr : retired (cur + 1)
    · simp only [Bool.false_eq_true, ↓reduceIte]
      exact ⟨Nat.le_refl _, hle, hall⟩
    · simp only [↓reduceIte]
      have hnextLe : cur + 1 ≤ nextTok := by
        by_cases h : cur + 1 ≤ nextTok
        · exact h
        · have := hAbove (cur + 1) (by omega)
          rw [this] at hr; cases hr
      have hall' : ∀ t, 1 ≤ t → t ≤ cur + 1 → retired t = true := by
        intro t ht1 ht2
        by_cases hteq : t = cur + 1
        · subst hteq; exact hr
        · exact hall t ht1 (by omega)
      rcases ih (cur + 1) hnextLe hall' with ⟨h1, h2, h3⟩
      exact ⟨by omega, h2, h3⟩

theorem waterline_init_inv : WaterlineInv {} where
  wlLeNext := Nat.le_refl 0
  allBelowRetired := fun _ h1 h2 => by dsimp only at h2; omega
  noneAboveNext := fun _ _ => rfl

theorem waterline_beginToken_inv {s : WaterlineState} (hInv : WaterlineInv s) :
    WaterlineInv (beginToken s).1 where
  wlLeNext := Nat.le_succ_of_le hInv.wlLeNext
  allBelowRetired := hInv.allBelowRetired
  noneAboveNext := fun t ht => hInv.noneAboveNext t (by unfold beginToken at ht; dsimp only at ht; omega)

theorem waterline_endToken_inv {s : WaterlineState} (hInv : WaterlineInv s)
    (tok : Nat) (hIssued : tok ≤ s.nextToken) :
    WaterlineInv (endToken s tok) := by
  unfold endToken
  split
  · exact hInv
  · dsimp only
    let ret' := fun t => if t == tok then true else s.retired t
    have hAbove' : ∀ t, t > s.nextToken → ret' t = false := by
      intro t ht
      have hne : (t == tok) = false := beq_false_of_ne (by omega)
      simp only [ret', hne, Bool.false_eq_true, ↓reduceIte]
      exact hInv.noneAboveNext t ht
    have hAll' : ∀ t, 1 ≤ t → t ≤ s.completedWaterline → ret' t = true := by
      intro t ht1 ht2
      by_cases hteq : t = tok
      · subst hteq; simp [ret']
      · have hnef : (t == tok) = false := beq_false_of_ne hteq
        simp only [ret', hnef, Bool.false_eq_true, ↓reduceIte]
        exact hInv.allBelowRetired t ht1 ht2
    have hAdv := advanceWaterlineAux_preserves ret' s.nextToken hAbove'
      s.nextToken s.completedWaterline hInv.wlLeNext hAll'
    exact ⟨hAdv.2.1, hAdv.2.2, hAbove'⟩

/-- Any issued unretired token `tok ≥ 1` with `retired tok = false` is ALWAYS strictly resident
(`isResident s tok = true`), so replay-resident resources are never reclaimed early. -/
theorem waterline_unretired_is_resident {s : WaterlineState} (hInv : WaterlineInv s)
    {tok : Nat} (hpos : 1 ≤ tok) (hUnret : s.retired tok = false) :
    isResident s tok = true := by
  unfold isResident
  simp only [decide_eq_true_eq]
  by_cases hle : tok ≤ s.completedWaterline
  · have hret := hInv.allBelowRetired tok hpos hle
    rw [hUnret] at hret
    cases hret
  · omega

/-! ### Warm Pin Cache Eviction Gate & Generation-Tagged Slot Table ABA Safety -/

def canEvictWarmPin (occupied : Bool) (activeCaptures lastUsedSeqId completedSeqId : Nat) : Bool :=
  occupied && activeCaptures == 0 && decide (lastUsedSeqId ≤ completedSeqId)

theorem warmPin_eviction_safe {occ : Bool} {act lastUsed completed : Nat}
    (h : canEvictWarmPin occ act lastUsed completed = true) :
    occ = true ∧ act = 0 ∧ lastUsed ≤ completed := by
  unfold canEvictWarmPin at h
  simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at h
  exact ⟨h.1.1, h.1.2, h.2⟩

structure GenSlot where
  generation : Nat := 1
  live : Bool := false
  retired : Bool := false
  deriving Repr, DecidableEq, BEq

def slotLookup (s : GenSlot) (queryGen : Nat) : Bool :=
  s.live && !s.retired && queryGen != 0 && s.generation == queryGen

def slotFree (s : GenSlot) : GenSlot :=
  if s.generation ≥ kMaxGeneration then
    { s with live := false, retired := true }
  else
    { generation := s.generation + 1, live := false, retired := false }

/-- Freeing a slot invalidates its previous generation forever (strict increment or retirement). -/
theorem slotFree_invalidates_old_gen (s : GenSlot) :
    slotLookup (slotFree s) s.generation = false ∧
    ((slotFree s).retired = true ∨ (slotFree s).generation > s.generation) := by
  unfold slotFree slotLookup
  split
  · exact ⟨by simp, Or.inl rfl⟩
  · exact ⟨by simp, Or.inr (by dsimp only; omega)⟩

end Dxmt9Lifetime
