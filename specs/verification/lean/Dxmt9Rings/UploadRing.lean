/-
  Dxmt9Rings/UploadRing.lean
  Unbounded parametric formalization and proofs for the Shared Upload Ring
  (src/d3d9/wire/d3d9_shared_upload_ring.hpp:
   SharedUploadRingAllocator, SharedUploadRingConsumerTracker).
  Requirement: R-VERIF-10.4.

  Exclusions (R-VERIF-10.9): does not prove ARM64/x86 seq_cst hardware memory
  reordering or Wine shared-memory mapping faults.
-/

namespace Dxmt9Rings.UploadRing

def kMinCapacity : Nat := 65536

def isPow2 (n : Nat) : Bool :=
  n != 0 && (n &&& (n - 1)) == 0

def capacityValid (cap : Nat) : Bool :=
  cap >= kMinCapacity && isPow2 cap

structure AllocResult where
  ok : Bool := false
  cursor : Nat := 0
  physOffset : Nat := 0
  nextCursor : Nat := 0
  deriving DecidableEq, Repr

structure Allocator where
  writeCursor : Nat := 0
  cachedConsumer : Nat := 0
  capacity : Nat := 0
  deriving DecidableEq, Repr

def allocCandidate (writeCursor capacity allocSize : Nat) : Nat :=
  let phys := writeCursor % capacity
  if phys + allocSize > capacity then
    writeCursor + (capacity - phys)
  else
    writeCursor

theorem allocCandidate_ge (writeCursor capacity allocSize : Nat) :
    writeCursor ≤ allocCandidate writeCursor capacity allocSize := by
  unfold allocCandidate; dsimp only; split <;> omega

theorem allocCandidate_no_straddle {writeCursor capacity allocSize : Nat}
    (hCap : capacity > 0) (hLe : allocSize ≤ capacity) :
    allocCandidate writeCursor capacity allocSize % capacity + allocSize ≤ capacity := by
  unfold allocCandidate; dsimp only
  split
  · have hModZero : (writeCursor + (capacity - writeCursor % capacity)) % capacity = 0 := by
      have hdiv := Nat.div_add_mod writeCursor capacity
      have hlt : writeCursor % capacity < capacity := Nat.mod_lt _ hCap
      have heq : writeCursor + (capacity - writeCursor % capacity) =
          capacity * (writeCursor / capacity + 1) := by
        rw [Nat.mul_add, Nat.mul_one]; omega
      rw [heq, Nat.mul_mod_right]
    rw [hModZero]; omega
  · omega

def tryAllocate (a : Allocator) (allocSize consumerCursor : Nat) : Allocator × AllocResult :=
  if !capacityValid a.capacity || allocSize == 0 || allocSize > a.capacity then
    (a, {})
  else
    let cand := allocCandidate a.writeCursor a.capacity allocSize
    if cand + allocSize < consumerCursor then
      (a, {})
    else if (cand + allocSize) - consumerCursor > a.capacity then
      (a, {})
    else
      let next := cand + allocSize
      ({ a with writeCursor := next },
       { ok := true, cursor := cand, physOffset := cand % a.capacity, nextCursor := next })

def tryAllocateCached (a : Allocator) (allocSize liveConsumer : Nat) : Allocator × AllocResult :=
  let (a1, r1) := tryAllocate a allocSize a.cachedConsumer
  if r1.ok then
    (a1, r1)
  else
    let a2 := { a with cachedConsumer := liveConsumer }
    tryAllocate a2 allocSize liveConsumer

theorem capacityValid_pos {cap : Nat} (h : capacityValid cap = true) : cap > 0 := by
  unfold capacityValid kMinCapacity at h
  simp only [Bool.and_eq_true, decide_eq_true_eq] at h
  omega

/-- Every accepted allocation never straddles physical offset 0 and stays within live capacity. -/
theorem tryAllocate_sound {a a' : Allocator} {allocSize consumer : Nat} {r : AllocResult}
    (h : tryAllocate a allocSize consumer = (a', r)) (hok : r.ok = true) :
    a.capacity > 0 ∧
    allocSize > 0 ∧
    r.physOffset = r.cursor % a.capacity ∧
    r.physOffset + allocSize ≤ a.capacity ∧
    r.nextCursor = r.cursor + allocSize ∧
    a.writeCursor ≤ r.cursor ∧
    r.cursor + allocSize ≤ a'.writeCursor ∧
    a'.writeCursor = r.nextCursor ∧
    a'.capacity = a.capacity ∧
    consumer ≤ r.nextCursor ∧
    r.nextCursor - consumer ≤ a.capacity := by
  unfold tryAllocate at h
  split at h
  · injection h with _ hr; subst hr; simp at hok
  · rename_i hValid
    simp only [Bool.or_eq_true, Bool.not_eq_true', beq_iff_eq, decide_eq_true_eq, not_or] at hValid
    have hCapPos : a.capacity > 0 := capacityValid_pos (by
      cases hcv : capacityValid a.capacity
      · exact absurd hcv hValid.1.1
      · rfl)
    have hSzPos : allocSize > 0 := by omega
    have hSzLe : allocSize ≤ a.capacity := by omega
    dsimp only at h
    split at h
    · injection h with _ hr; subst hr; simp at hok
    · split at h
      · injection h with _ hr; subst hr; simp at hok
      · rename_i hGe hLe
        injection h with ha hr
        subst ha; subst hr
        exact ⟨hCapPos, hSzPos, rfl, allocCandidate_no_straddle hCapPos hSzLe, rfl,
               allocCandidate_ge _ _ _, Nat.le_refl _, rfl, rfl,
               by dsimp only; omega, by dsimp only; omega⟩

/-- Two distinct live non-straddling intervals in `[consumer, consumer + cap]` are physically disjoint. -/
theorem live_intervals_disjoint {cap consumer c1 s1 c2 s2 : Nat}
    (_hCap : cap > 0)
    (h1Lo : consumer ≤ c1) (h1End : c1 + s1 ≤ c2) (h2Hi : c2 + s2 - consumer ≤ cap)
    (_h1Fit : c1 % cap + s1 ≤ cap) (_h2Fit : c2 % cap + s2 ≤ cap)
    (hs1 : s1 > 0) (hs2 : s2 > 0) :
    (c1 % cap + s1 ≤ c2 % cap) ∨ (c2 % cap + s2 ≤ c1 % cap) := by
  have hq1 : c1 = cap * (c1 / cap) + c1 % cap := (Nat.div_add_mod c1 cap).symm
  have hq2 : c2 = cap * (c2 / cap) + c2 % cap := (Nat.div_add_mod c2 cap).symm
  have hDivLe : c1 / cap ≤ c2 / cap := Nat.div_le_div_right (by omega)
  have hDiffBound : c2 + s2 - c1 ≤ cap := by omega
  by_cases hSameEpoch : c1 / cap = c2 / cap
  · left
    rw [hSameEpoch] at hq1
    omega
  · have hNextEpoch : c2 / cap ≥ c1 / cap + 1 := by omega
    have hMul : cap * (c2 / cap) ≥ cap * (c1 / cap) + cap := by
      calc cap * (c2 / cap) ≥ cap * (c1 / cap + 1) := Nat.mul_le_mul_left cap hNextEpoch
        _ = cap * (c1 / cap) + cap := by rw [Nat.mul_add, Nat.mul_one]
    right; omega

/-- If cachedConsumer ≤ liveConsumer, tryAllocateCached refines tryAllocate(liveConsumer). -/
theorem tryAllocateCached_refines {a a' : Allocator} {allocSize liveConsumer : Nat} {r : AllocResult}
    (hStale : a.cachedConsumer ≤ liveConsumer)
    (hWriteGe : liveConsumer ≤ a.writeCursor)
    (hCached : tryAllocateCached a allocSize liveConsumer = (a', r))
    (hok : r.ok = true) :
    ∃ aDirect, tryAllocate a allocSize liveConsumer = (aDirect, r) ∧
      aDirect.writeCursor = a'.writeCursor := by
  unfold tryAllocateCached at hCached
  cases h1 : tryAllocate a allocSize a.cachedConsumer with
  | mk a1 r1 =>
    rw [h1] at hCached
    dsimp only at hCached
    by_cases hr1 : r1.ok = true
    · simp only [hr1, ↓reduceIte] at hCached
      injection hCached with ha hr
      subst ha; subst hr
      unfold tryAllocate at h1 ⊢
      split at h1
      · injection h1 with _ hrr; subst hrr; simp at hok
      · rename_i hInvalid
        have hInvF : (!capacityValid a.capacity || allocSize == 0 || decide (allocSize > a.capacity)) = false := by
          cases hv : (!capacityValid a.capacity || allocSize == 0 || decide (allocSize > a.capacity)) <;> simp_all
        simp only [hInvF, Bool.false_eq_true, ↓reduceIte]
        dsimp only at h1 ⊢
        split at h1
        · injection h1 with _ hrr; subst hrr; simp at hok
        · split at h1
          · injection h1 with _ hrr; subst hrr; simp at hok
          · rename_i _hGe hLe
            have hCandGe : a.writeCursor ≤ allocCandidate a.writeCursor a.capacity allocSize :=
              allocCandidate_ge _ _ _
            have hGeLive : ¬ (allocCandidate a.writeCursor a.capacity allocSize + allocSize < liveConsumer) := by omega
            have hLeLive : ¬ (allocCandidate a.writeCursor a.capacity allocSize + allocSize - liveConsumer > a.capacity) := by omega
            simp only [hGeLive, hLeLive, ↓reduceIte]
            injection h1 with ha1 hr1eq
            subst ha1; subst hr1eq
            exact ⟨_, rfl, rfl⟩
    · have hr1F : r1.ok = false := by cases hv : r1.ok <;> simp_all
      simp only [hr1F, Bool.false_eq_true, ↓reduceIte] at hCached
      unfold tryAllocate at hCached ⊢
      dsimp only at hCached ⊢
      split at hCached
      · rename_i hc; simp only [hc, ↓reduceIte]; injection hCached with _ hr; subst hr; simp at hok
      · rename_i hc
        have hcF : (!capacityValid a.capacity || allocSize == 0 || decide (allocSize > a.capacity)) = false := by
          cases hv : (!capacityValid a.capacity || allocSize == 0 || decide (allocSize > a.capacity)) <;> simp_all
        simp only [hcF, Bool.false_eq_true, ↓reduceIte]
        split at hCached
        · rename_i hc2; simp only [hc2, ↓reduceIte]; injection hCached with _ hr; subst hr; simp at hok
        · rename_i hc2; simp only [hc2, ↓reduceIte]
          split at hCached
          · rename_i hc3; simp only [hc3, ↓reduceIte]; injection hCached with _ hr; subst hr; simp at hok
          · rename_i hc3; simp only [hc3, ↓reduceIte]
            injection hCached with ha' hr'
            subst ha'; subst hr'
            exact ⟨_, rfl, rfl⟩

/-! ### SharedUploadRingConsumerTracker -/

structure TrackerState where
  maxNotedDeferred : Nat := 0
  pendingNonDeferred : Nat := 0
  maxCompletedDeferred : Nat := 0
  publishedCursor : Nat := 0
  deriving DecidableEq, Repr

def noteDeferred (t : TrackerState) (cursor : Nat) : TrackerState :=
  if cursor ≤ t.publishedCursor then t
  else { t with maxNotedDeferred := max t.maxNotedDeferred cursor }

def completeNonDeferred (t : TrackerState) (cursor : Nat) : TrackerState :=
  let pending := max t.pendingNonDeferred cursor
  if t.maxCompletedDeferred < t.maxNotedDeferred then
    { t with pendingNonDeferred := pending }
  else
    { t with pendingNonDeferred := pending, publishedCursor := max t.publishedCursor cursor }

def completeDeferred (t : TrackerState) (cursor : Nat) : TrackerState :=
  let done := max t.maxCompletedDeferred cursor
  let target :=
    if done ≥ t.maxNotedDeferred && t.pendingNonDeferred > cursor then
      t.pendingNonDeferred
    else
      cursor
  { t with maxCompletedDeferred := done, publishedCursor := max t.publishedCursor target }

structure TrackerInv (t : TrackerState) : Prop where
  doneLeNoted : t.maxCompletedDeferred ≤ t.maxNotedDeferred
  pubSafeWhenDeferredInFlight :
    t.maxCompletedDeferred < t.maxNotedDeferred →
      t.publishedCursor ≤ t.maxCompletedDeferred ∨ t.publishedCursor < t.maxNotedDeferred

theorem tracker_note_monotone (t : TrackerState) (c : Nat) :
    t.publishedCursor ≤ (noteDeferred t c).publishedCursor := by
  unfold noteDeferred; split <;> exact Nat.le_refl _

theorem tracker_nonDeferred_monotone (t : TrackerState) (c : Nat) :
    t.publishedCursor ≤ (completeNonDeferred t c).publishedCursor := by
  unfold completeNonDeferred; dsimp only; split <;> dsimp only <;> omega

theorem tracker_deferred_monotone (t : TrackerState) (c : Nat) :
    t.publishedCursor ≤ (completeDeferred t c).publishedCursor := by
  unfold completeDeferred; dsimp only; omega

/-- A non-deferred completion NEVER advances publishedCursor while any deferred upload is still in flight. -/
theorem tracker_no_advance_past_deferred {t : TrackerState} {c : Nat}
    (hInFlight : t.maxCompletedDeferred < t.maxNotedDeferred) :
    (completeNonDeferred t c).publishedCursor = t.publishedCursor := by
  unfold completeNonDeferred
  simp only [hInFlight, ↓reduceIte]

/-- Once all noted deferred uploads complete, publishedCursor catches up to max(cursor, pendingNonDeferred). -/
theorem tracker_catchup_when_drained {t : TrackerState} {c : Nat}
    (hDrained : max t.maxCompletedDeferred c ≥ t.maxNotedDeferred) :
    (completeDeferred t c).publishedCursor ≥ max c t.pendingNonDeferred := by
  unfold completeDeferred
  dsimp only
  by_cases hgt : t.pendingNonDeferred > c
  · have hcond : (decide (max t.maxCompletedDeferred c ≥ t.maxNotedDeferred) &&
                  decide (t.pendingNonDeferred > c)) = true := by
      simp [hDrained, hgt]
    simp only [hcond, ↓reduceIte]
    omega
  · have hcond : (decide (max t.maxCompletedDeferred c ≥ t.maxNotedDeferred) &&
                  decide (t.pendingNonDeferred > c)) = false := by
      simp [hgt]
    simp only [hcond, Bool.false_eq_true, ↓reduceIte]
    omega

end Dxmt9Rings.UploadRing
