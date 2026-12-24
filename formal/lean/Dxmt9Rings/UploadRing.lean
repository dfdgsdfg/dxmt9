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

/-- Refinement coupling `TrackerState` to the ghost list `inFlight` of
    unretired deferred upload cursors under the monotonic-note / FIFO-waterline
    retirement caller precondition (`R-VERIF-10.4` / `F4`). -/
structure TrackerRefines (t : TrackerState) (inFlight : List Nat) : Prop where
  inv : TrackerInv t
  inFlightAboveDone : ∀ d ∈ inFlight, t.maxCompletedDeferred < d
  inFlightLeNoted : ∀ d ∈ inFlight, d ≤ t.maxNotedDeferred
  notedWitness : t.maxCompletedDeferred < t.maxNotedDeferred → t.maxNotedDeferred ∈ inFlight
  emptyIffDrained : inFlight = [] ↔ t.maxCompletedDeferred = t.maxNotedDeferred
  neverOvertake : ∀ d ∈ inFlight, t.publishedCursor < d

theorem trackerInv_init : TrackerInv {} where
  doneLeNoted := Nat.le_refl 0
  pubSafeWhenDeferredInFlight := fun h => absurd h (Nat.lt_irrefl 0)

theorem trackerRefines_init : TrackerRefines {} [] where
  inv := trackerInv_init
  inFlightAboveDone := fun _ hd => by cases hd
  inFlightLeNoted := fun _ hd => by cases hd
  notedWitness := fun h => absurd h (Nat.lt_irrefl 0)
  emptyIffDrained := ⟨fun _ => rfl, fun _ => rfl⟩
  neverOvertake := fun _ hd => by cases hd

/-- `noteDeferred` preserves `TrackerRefines` under monotonic caller precondition
    `t.maxNotedDeferred < c ∧ t.publishedCursor < c`. -/
theorem trackerRefines_preserved_note {t : TrackerState} {inFlight : List Nat} {c : Nat}
    (hRef : TrackerRefines t inFlight)
    (hAboveNoted : t.maxNotedDeferred < c)
    (hAbovePub : t.publishedCursor < c) :
    TrackerRefines (noteDeferred t c) (c :: inFlight) := by
  have hNotLe : ¬ c ≤ t.publishedCursor := by omega
  have hDoneLtC : t.maxCompletedDeferred < c := by
    have := hRef.inv.doneLeNoted; omega
  have hMaxEq : max t.maxNotedDeferred c = c := by omega
  unfold noteDeferred
  simp only [hNotLe, ↓reduceIte]
  refine
    { inv :=
        { doneLeNoted := by dsimp only; omega
          pubSafeWhenDeferredInFlight := fun _ => Or.inr (by dsimp only; omega) }
      inFlightAboveDone := fun d hd => by
        dsimp only
        rcases List.mem_cons.mp hd with rfl | hMem
        · exact hDoneLtC
        · exact hRef.inFlightAboveDone d hMem
      inFlightLeNoted := fun d hd => by
        dsimp only
        rcases List.mem_cons.mp hd with rfl | hMem
        · omega
        · have := hRef.inFlightLeNoted d hMem; omega
      notedWitness := fun _ => by
        dsimp only; rw [hMaxEq]; exact List.mem_cons_self
      emptyIffDrained := by
        dsimp only; constructor
        · intro h; cases h
        · intro h; omega
      neverOvertake := fun d hd => by
        dsimp only
        rcases List.mem_cons.mp hd with rfl | hMem
        · exact hAbovePub
        · exact hRef.neverOvertake d hMem }

theorem trackerInv_preserved_note {t : TrackerState} {c : Nat}
    (hInv : TrackerInv t) (hAboveNoted : t.maxNotedDeferred < c)
    (hAbovePub : t.publishedCursor < c) :
    TrackerInv (noteDeferred t c) := by
  have hNotLe : ¬ c ≤ t.publishedCursor := by omega
  unfold noteDeferred
  simp only [hNotLe, ↓reduceIte]
  exact
    { doneLeNoted := by dsimp only; have := hInv.doneLeNoted; omega
      pubSafeWhenDeferredInFlight := fun _ => Or.inr (by dsimp only; omega) }

/-- Idempotence (`F10`): re-noting any cursor `c ≤ t.maxNotedDeferred` leaves
    `TrackerState` unchanged (matches the encode -> completion-record handoff). -/
theorem noteDeferred_le_noted_noop (t : TrackerState) (c : Nat)
    (hLe : c ≤ t.maxNotedDeferred) :
    noteDeferred t c = t := by
  unfold noteDeferred
  split
  · rfl
  · cases t
    simp only [Nat.max_eq_left hLe]

/-- `noteDeferred` preserves `TrackerRefines` for either a strictly new cursor
    above `maxNotedDeferred` and `publishedCursor` (prepending `c`) or an
    idempotent re-note `c ≤ maxNotedDeferred` (leaving `inFlight` unchanged). -/
theorem trackerRefines_preserved_note_or_renote {t : TrackerState} {inFlight : List Nat} {c : Nat}
    (hRef : TrackerRefines t inFlight)
    (hPre : (t.maxNotedDeferred < c ∧ t.publishedCursor < c) ∨ c ≤ t.maxNotedDeferred) :
    TrackerRefines (noteDeferred t c)
      (if c ≤ t.maxNotedDeferred then inFlight else c :: inFlight) := by
  rcases hPre with ⟨hAboveNoted, hAbovePub⟩ | hLe
  · have hNotLe : ¬ c ≤ t.maxNotedDeferred := by omega
    simp only [hNotLe, ↓reduceIte]
    exact trackerRefines_preserved_note hRef hAboveNoted hAbovePub
  · simp only [hLe, ↓reduceIte, noteDeferred_le_noted_noop t c hLe]
    exact hRef

theorem trackerInv_preserved_note_or_renote {t : TrackerState} {c : Nat}
    (hInv : TrackerInv t)
    (hPre : (t.maxNotedDeferred < c ∧ t.publishedCursor < c) ∨ c ≤ t.maxNotedDeferred) :
    TrackerInv (noteDeferred t c) := by
  rcases hPre with ⟨hAboveNoted, hAbovePub⟩ | hLe
  · exact trackerInv_preserved_note hInv hAboveNoted hAbovePub
  · rw [noteDeferred_le_noted_noop t c hLe]
    exact hInv

/-- `completeNonDeferred` preserves `TrackerRefines` unconditionally. -/
theorem trackerRefines_preserved_nonDeferred {t : TrackerState} {inFlight : List Nat} {c : Nat}
    (hRef : TrackerRefines t inFlight) :
    TrackerRefines (completeNonDeferred t c) inFlight := by
  unfold completeNonDeferred
  dsimp only
  split
  · exact
      { inv :=
          { doneLeNoted := hRef.inv.doneLeNoted
            pubSafeWhenDeferredInFlight := hRef.inv.pubSafeWhenDeferredInFlight }
        inFlightAboveDone := hRef.inFlightAboveDone
        inFlightLeNoted := hRef.inFlightLeNoted
        notedWitness := hRef.notedWitness
        emptyIffDrained := hRef.emptyIffDrained
        neverOvertake := hRef.neverOvertake }
  · rename_i hNotLt
    have hEq : t.maxCompletedDeferred = t.maxNotedDeferred := by
      have := hRef.inv.doneLeNoted; omega
    have hEmpty : inFlight = [] := hRef.emptyIffDrained.mpr hEq
    exact
      { inv :=
          { doneLeNoted := hRef.inv.doneLeNoted
            pubSafeWhenDeferredInFlight := fun h => absurd h hNotLt }
        inFlightAboveDone := hRef.inFlightAboveDone
        inFlightLeNoted := hRef.inFlightLeNoted
        notedWitness := fun h => absurd h hNotLt
        emptyIffDrained := hRef.emptyIffDrained
        neverOvertake := fun d hd => by rw [hEmpty] at hd; cases hd }

theorem trackerInv_preserved_nonDeferred {t : TrackerState} {c : Nat}
    (hInv : TrackerInv t) : TrackerInv (completeNonDeferred t c) := by
  unfold completeNonDeferred
  dsimp only
  split
  · exact
      { doneLeNoted := hInv.doneLeNoted
        pubSafeWhenDeferredInFlight := hInv.pubSafeWhenDeferredInFlight }
  · rename_i hNotLt
    exact
      { doneLeNoted := hInv.doneLeNoted
        pubSafeWhenDeferredInFlight := fun h => absurd h hNotLt }

/-- `completeDeferred` preserves `TrackerRefines` under the FIFO retirement
    caller precondition (`c` is in `inFlight` and is the minimum in-flight
    deferred cursor), proving `publishedCursor` never overtakes any remaining
    in-flight deferred upload. -/
theorem trackerRefines_preserved_deferred {t : TrackerState} {inFlight : List Nat} {c : Nat}
    (hRef : TrackerRefines t inFlight)
    (hMem : c ∈ inFlight)
    (hMin : ∀ d ∈ inFlight, c ≤ d) :
    TrackerRefines (completeDeferred t c) (inFlight.filter (· != c)) := by
  have hDoneLtC : t.maxCompletedDeferred < c := hRef.inFlightAboveDone c hMem
  have hCLeNoted : c ≤ t.maxNotedDeferred := hRef.inFlightLeNoted c hMem
  have hMaxDone : max t.maxCompletedDeferred c = c := by omega
  have hMemAbove : ∀ d ∈ inFlight.filter (· != c), c < d := by
    intro d hd
    rw [List.mem_filter] at hd
    have hLe : c ≤ d := hMin d hd.1
    have hNe : d ≠ c := by
      have hb := hd.2
      simp only [bne_iff_ne, ne_eq] at hb
      exact hb
    omega
  unfold completeDeferred
  dsimp only
  rw [hMaxDone]
  by_cases hAllDone : c = t.maxNotedDeferred
  · have hFilterEmpty : inFlight.filter (· != c) = [] := by
      cases hfl : inFlight.filter (· != c) with
      | nil => rfl
      | cons d ds =>
        have hdm : d ∈ inFlight.filter (· != c) := by rw [hfl]; exact List.mem_cons_self
        have hgt : c < d := hMemAbove d hdm
        rw [List.mem_filter] at hdm
        have hle : d ≤ t.maxNotedDeferred := hRef.inFlightLeNoted d hdm.1
        omega
    refine
      { inv :=
          { doneLeNoted := by dsimp only; omega
            pubSafeWhenDeferredInFlight := fun h => by dsimp only at h; omega }
        inFlightAboveDone := fun d hd => by rw [hFilterEmpty] at hd; cases hd
        inFlightLeNoted := fun d hd => by rw [hFilterEmpty] at hd; cases hd
        notedWitness := fun h => by dsimp only at h; omega
        emptyIffDrained := by dsimp only; exact ⟨fun _ => hAllDone, fun _ => hFilterEmpty⟩
        neverOvertake := fun d hd => by rw [hFilterEmpty] at hd; cases hd }
  · have hCLtNoted : c < t.maxNotedDeferred := by omega
    have hCondFalse : (decide (c ≥ t.maxNotedDeferred) && decide (t.pendingNonDeferred > c)) = false := by
      have : ¬ (c ≥ t.maxNotedDeferred) := by omega
      simp [this]
    simp only [hCondFalse, Bool.false_eq_true, ↓reduceIte]
    have hNotedInFlight : t.maxNotedDeferred ∈ inFlight :=
      hRef.notedWitness (by omega)
    have hNotedInFilter : t.maxNotedDeferred ∈ inFlight.filter (· != c) := by
      rw [List.mem_filter]
      refine ⟨hNotedInFlight, ?_⟩
      simp only [bne_iff_ne, ne_eq]; omega
    have hPubLtNoted : t.publishedCursor < t.maxNotedDeferred :=
      hRef.neverOvertake t.maxNotedDeferred hNotedInFlight
    refine
      { inv :=
          { doneLeNoted := by dsimp only; omega
            pubSafeWhenDeferredInFlight := fun _ => Or.inr (by dsimp only; omega) }
        inFlightAboveDone := fun d hd => by dsimp only; exact hMemAbove d hd
        inFlightLeNoted := fun d hd => by
          dsimp only; rw [List.mem_filter] at hd; exact hRef.inFlightLeNoted d hd.1
        notedWitness := fun _ => by dsimp only; exact hNotedInFilter
        emptyIffDrained := by
          dsimp only; constructor
          · intro hEmp; rw [hEmp] at hNotedInFilter; cases hNotedInFilter
          · intro hEq; omega
        neverOvertake := fun d hd => by
          dsimp only
          have hPubOld : t.publishedCursor < d := by
            rw [List.mem_filter] at hd; exact hRef.neverOvertake d hd.1
          have hCLtD : c < d := hMemAbove d hd
          omega }

theorem trackerInv_preserved_deferred {t : TrackerState} {c : Nat}
    (hInv : TrackerInv t) (hLeNoted : c ≤ t.maxNotedDeferred) :
    TrackerInv (completeDeferred t c) := by
  unfold completeDeferred
  dsimp only
  refine
    { doneLeNoted := by dsimp only; have := hInv.doneLeNoted; omega
      pubSafeWhenDeferredInFlight := fun hInFlight => ?_ }
  dsimp only at hInFlight ⊢
  have hCondFalse :
      (decide (max t.maxCompletedDeferred c ≥ t.maxNotedDeferred) &&
       decide (t.pendingNonDeferred > c)) = false := by
    have : ¬ (max t.maxCompletedDeferred c ≥ t.maxNotedDeferred) := by omega
    simp [this]
  simp only [hCondFalse, Bool.false_eq_true, ↓reduceIte]
  rcases hInv.pubSafeWhenDeferredInFlight (by omega) with hLe | hLt
  · left; omega
  · right; omega

/-- Negative control (F4): retiring deferred cursor 20 while earlier cursor 10
    is still in flight advances `publishedCursor` to 20, overtaking 10. Proves
    the FIFO waterline-retirement precondition is necessary. -/
theorem out_of_order_completeDeferred_overtakes :
    let t1 := noteDeferred {} 10
    let t2 := noteDeferred t1 20
    let t3 := completeDeferred t2 20
    t3.publishedCursor = 20 ∧ t3.publishedCursor > 10 := by
  decide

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

-- W1.4: Overflow-safe UInt64 monotonic ring reservation kernel (shared by
-- SharedUploadRingAllocator and UmaConstRingAllocator).
structure RingReserveResult where
  ok : Bool := false
  cursor : Nat := 0
  physOffset : Nat := 0
  nextCursor : Nat := 0
  deriving DecidableEq, Repr

def tryReserveMonotonic (writeCursor completedCursor : Nat)
    (capacity allocSize : Nat) : Bool × Nat × Nat × Nat :=
  let mask := capacity - 1
  let isPow2Cap := capacity > 0 && (capacity &&& mask) == 0
  if !isPow2Cap || allocSize == 0 || allocSize > capacity then
    (false, 0, 0, 0)
  else
    let phys := writeCursor &&& mask
    let needWrap := phys + allocSize > capacity
    let cand := if needWrap then writeCursor + (capacity - phys) else writeCursor
    if writeCursor < completedCursor then
      (false, 0, 0, 0)
    else if (cand + allocSize) - completedCursor > capacity then
      (false, 0, 0, 0)
    else
      (true, cand, cand &&& mask, cand + allocSize)

theorem tryReserveMonotonic_sound {write completed cap sz : Nat} {cursor phys next : Nat}
    (h : tryReserveMonotonic write completed cap sz = (true, cursor, phys, next)) :
    cap > 0 ∧ sz > 0 ∧ sz ≤ cap ∧ write ≤ cursor ∧ completed ≤ write ∧
    next = cursor + sz ∧ next - completed ≤ cap := by
  unfold tryReserveMonotonic at h
  dsimp only at h
  split at h
  · simp at h
  · rename_i hValid
    simp only [Bool.or_eq_true, Bool.not_eq_true', beq_iff_eq, decide_eq_true_eq, not_or] at hValid
    rcases hValid with ⟨⟨hPow, hSzNe⟩, hSzNotGt⟩
    have hCapPos : cap > 0 := by
      cases hc : decide (cap > 0) with
      | true => exact of_decide_eq_true hc
      | false => simp [hc] at hPow
    split at h
    · simp at h
    · rename_i hWc
      by_cases hWrap : (write &&& (cap - 1)) + sz > cap
      · simp only [hWrap, ↓reduceIte] at h
        split at h
        · simp at h
        · rename_i hCap
          cases h
          exact ⟨hCapPos, by omega, by omega, by omega, by omega, rfl, by omega⟩
      · simp only [hWrap, ↓reduceIte] at h
        split at h
        · simp at h
        · rename_i hCap
          cases h
          exact ⟨hCapPos, by omega, by omega, by omega, by omega, rfl, by omega⟩

-- `Nat`-parameterized `uint64_t` overflow-checked variant for `dxmt9_cpp_fn%` (wideUint64).
def kUint64Max : Nat := 18446744073709551615

def tryReserveMonotonicChecked (writeCursor completedCursor capacity allocSize : Nat) :
    RingReserveResult :=
  let mask := capacity - 1
  if capacity == 0 || (capacity &&& mask) != 0 || allocSize == 0 || allocSize > capacity then
    { ok := false, cursor := 0, physOffset := 0, nextCursor := 0 }
  else
    let phys := writeCursor &&& mask
    let pad := if phys + allocSize > capacity then capacity - phys else 0
    if writeCursor > kUint64Max - pad then
      { ok := false, cursor := 0, physOffset := 0, nextCursor := 0 }
    else
      let cand := writeCursor + pad
      if cand > kUint64Max - allocSize || writeCursor < completedCursor then
        { ok := false, cursor := 0, physOffset := 0, nextCursor := 0 }
      else if (cand + allocSize) - completedCursor > capacity then
        { ok := false, cursor := 0, physOffset := 0, nextCursor := 0 }
      else
        { ok := true, cursor := cand, physOffset := cand &&& mask, nextCursor := cand + allocSize }

end Dxmt9Rings.UploadRing
