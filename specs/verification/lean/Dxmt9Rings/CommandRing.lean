/-
  Dxmt9Rings/CommandRing.lean
  Unbounded parametric formalization and proofs for the Shared Command Ring
  (include/dxmt9/device_c.h D9CSharedCommandRingHeader,
   src/d3d9/pe/d3d9_pe_device_recorder.cpp,
   src/d3d9/provider/device_c_direct_wire_ingress.cpp,
   src/dxmt9/metal/dxmt9_direct_encode_queue.cpp).
  Requirement: R-VERIF-10.3.

  Exclusions (R-VERIF-10.9): does not prove ARM64/x86 atomic weak-memory
  reordering, Wine PE/unix virtual-memory mapping faults, or OS wakeup fairness.
-/

namespace Dxmt9Rings.CommandRing

inductive SlotState where
  | free
  | published
  | ingested
  deriving DecidableEq, Repr

structure SlotMeta where
  state : SlotState := .free
  seqToken : Nat := 0
  deriving DecidableEq, Repr

structure State where
  slotCount : Nat
  failStop : Bool := false
  producerSeq : Nat := 0
  consumerSeq : Nat := 0
  completedSeq : Nat := 0
  requestedFlushSeq : Nat := 0
  ackFlushSeq : Nat := 0
  slots : Array SlotMeta
  publishedHistory : List Nat := []
  observedFifo : List Nat := []
  deriving DecidableEq, Repr

def init (slotCount : Nat) : State :=
  { slotCount := slotCount
    slots := Array.replicate slotCount {} }

def isSlotFree (st : State) (idx : Nat) : Bool :=
  match st.slots[idx]? with
  | some m => m.state == .free
  | none => false

def pePublish (st : State) : Option State :=
  if st.failStop || st.slotCount < 2 || st.slots.size != st.slotCount then
    none
  else if st.producerSeq - st.completedSeq >= st.slotCount then
    none
  else
    let idx := st.producerSeq % st.slotCount
    if !isSlotFree st idx then
      none
    else
      let nextSeq := st.producerSeq + 1
      let nextSlots := st.slots.set! idx { state := .published, seqToken := nextSeq }
      some { st with
        producerSeq := nextSeq
        slots := nextSlots
        publishedHistory := st.publishedHistory ++ [nextSeq] }

def unixAdopt (st : State) : Option State :=
  if st.failStop || st.slotCount < 2 || st.slots.size != st.slotCount then
    none
  else if st.consumerSeq >= st.producerSeq then
    none
  else
    let idx := st.consumerSeq % st.slotCount
    let expected := st.consumerSeq + 1
    match st.slots[idx]? with
    | some m =>
      if m.state == .published && m.seqToken == expected then
        let nextSlots := st.slots.set! idx { m with state := .ingested }
        some { st with
          consumerSeq := expected
          slots := nextSlots
          observedFifo := st.observedFifo ++ [expected] }
      else
        none
    | none => none

def workerFinishDecode (st : State) : Option State :=
  if st.slotCount < 2 || st.slots.size != st.slotCount then
    none
  else if st.completedSeq >= st.consumerSeq then
    none
  else
    let idx := st.completedSeq % st.slotCount
    let expected := st.completedSeq + 1
    match st.slots[idx]? with
    | some m =>
      if m.state == .ingested && m.seqToken == expected then
        let nextSlots := st.slots.set! idx { state := .free, seqToken := 0 }
        some { st with
          completedSeq := expected
          slots := nextSlots }
      else
        none
    | none => none

def peRequestFlush (st : State) : State :=
  if st.failStop then st
  else { st with requestedFlushSeq := max st.requestedFlushSeq st.producerSeq }

def workerAckFlush (st : State) : State :=
  if st.consumerSeq >= st.requestedFlushSeq then
    { st with ackFlushSeq := max st.ackFlushSeq st.requestedFlushSeq }
  else
    st

def enterFailStop (st : State) : State :=
  { st with failStop := true }

def seqRange (lo hi : Nat) : List Nat :=
  (List.range (hi - lo)).map (fun k => lo + k + 1)

theorem seqRange_append_one {lo hi : Nat} (h : lo ≤ hi) :
    seqRange lo (hi + 1) = seqRange lo hi ++ [hi + 1] := by
  unfold seqRange
  have hsub : hi + 1 - lo = (hi - lo) + 1 := by omega
  rw [hsub, List.range_succ, List.map_append]
  simp only [List.map_singleton]
  have heq : lo + (hi - lo) + 1 = hi + 1 := by omega
  rw [heq]

theorem seqRange_split {lo mid hi : Nat} (h1 : lo ≤ mid) (h2 : mid ≤ hi) :
    seqRange lo hi = seqRange lo mid ++ seqRange mid hi := by
  induction hi with
  | zero =>
    have hm : mid = 0 := by omega
    have hl : lo = 0 := by omega
    subst hm; subst hl; simp [seqRange]
  | succ k ih =>
    by_cases hmk : mid ≤ k
    · rw [seqRange_append_one (by omega), seqRange_append_one hmk, ih hmk, List.append_assoc]
    · have hmeq : mid = k + 1 := by omega
      subst hmeq
      simp [seqRange]

/-- Active window indices `s % slotCount` are pairwise distinct for any window of length ≤ slotCount. -/
theorem slot_index_unique_in_window {slotCount a b : Nat}
    (_hCount : slotCount ≥ 2) (hlo : a < b) (hwin : b - a < slotCount) :
    a % slotCount ≠ b % slotCount := by
  intro heq
  have hdiv : slotCount ∣ (b - a) := by
    have h1 : a = slotCount * (a / slotCount) + a % slotCount := (Nat.div_add_mod a slotCount).symm
    have h2 : b = slotCount * (b / slotCount) + b % slotCount := (Nat.div_add_mod b slotCount).symm
    refine ⟨b / slotCount - a / slotCount, ?_⟩
    have hq : a / slotCount ≤ b / slotCount := Nat.div_le_div_right (Nat.le_of_lt hlo)
    rw [Nat.mul_sub_left_distrib]
    omega
  have hpos : 0 < b - a := by omega
  have hle : slotCount ≤ b - a := Nat.le_of_dvd hpos hdiv
  omega

/-- Core structural invariant for unbounded SharedCommandRing. -/
structure Invariant (st : State) : Prop where
  slotCountGe2 : st.slotCount ≥ 2
  slotsSize : st.slots.size = st.slotCount
  orderCompletedConsumer : st.completedSeq ≤ st.consumerSeq
  orderConsumerProducer : st.consumerSeq ≤ st.producerSeq
  windowBound : st.producerSeq - st.completedSeq ≤ st.slotCount
  flushBound : st.ackFlushSeq ≤ st.requestedFlushSeq ∧ st.requestedFlushSeq ≤ st.producerSeq
  historyExact : st.publishedHistory = seqRange 0 st.producerSeq
  observedExact : st.observedFifo = seqRange 0 st.consumerSeq
  slotOwnership : ∀ i (hi : i < st.slotCount),
    let m := st.slots[i]'(by rw [slotsSize]; exact hi)
    (∃ s, st.completedSeq ≤ s ∧ s < st.consumerSeq ∧ s % st.slotCount = i ∧
          m = { state := .ingested, seqToken := s + 1 }) ∨
    (∃ s, st.consumerSeq ≤ s ∧ s < st.producerSeq ∧ s % st.slotCount = i ∧
          m = { state := .published, seqToken := s + 1 }) ∨
    ((∀ s, st.completedSeq ≤ s → s < st.producerSeq → s % st.slotCount ≠ i) ∧
     m = { state := .free, seqToken := 0 })

theorem inv_init {slotCount : Nat} (h : slotCount ≥ 2) : Invariant (init slotCount) where
  slotCountGe2 := h
  slotsSize := by simp [init]
  orderCompletedConsumer := Nat.le_refl 0
  orderConsumerProducer := Nat.le_refl 0
  windowBound := by simp [init]
  flushBound := by simp [init]
  historyExact := by simp [init, seqRange]
  observedExact := by simp [init, seqRange]
  slotOwnership := fun i hi => by
    right; right
    refine ⟨fun s hs1 hs2 => by simp [init] at hs1 hs2, ?_⟩
    simp [init]

/-- Every valid state refines a serial FIFO: observedFifo is an exact prefix of publishedHistory. -/
theorem fifo_refinement {st : State} (hInv : Invariant st) :
    st.publishedHistory = st.observedFifo ++ seqRange st.consumerSeq st.producerSeq := by
  rw [hInv.historyExact, hInv.observedExact]
  exact seqRange_split (Nat.zero_le _) hInv.orderConsumerProducer

/-- Fail-stop is absorbing for publish and adopt. -/
theorem failstop_absorbing_publish {st : State} (hfs : st.failStop = true) :
    pePublish st = none := by
  simp [pePublish, hfs]

theorem failstop_absorbing_adopt {st : State} (hfs : st.failStop = true) :
    unixAdopt st = none := by
  simp [unixAdopt, hfs]

/-- pePublish never overwrites a Published or Ingested slot. -/
theorem no_overwrite_live_slot {st st' : State} (hPub : pePublish st = some st') :
    st.slots[st.producerSeq % st.slotCount]? = some { state := .free, seqToken := 0 } ∨
    (∃ tok, st.slots[st.producerSeq % st.slotCount]? = some { state := .free, seqToken := tok }) := by
  unfold pePublish at hPub
  split at hPub
  · contradiction
  · split at hPub
    · contradiction
    · dsimp only at hPub
      split at hPub
      · contradiction
      · rename_i hNotFree
        simp only [Bool.not_eq_true', isSlotFree] at hNotFree
        cases hget : st.slots[st.producerSeq % st.slotCount]? with
        | none => rw [hget] at hNotFree; simp at hNotFree
        | some m =>
          rw [hget] at hNotFree
          right
          refine ⟨m.seqToken, ?_⟩
          cases m with
          | mk s t =>
            simp only at hNotFree
            cases s <;> simp at hNotFree
            rfl

private theorem getElem_set!_self {α : Type} (a : Array α) (i : Nat) (v : α)
    (hi : i < a.size) : (a.set! i v)[i]'(by simp [hi]) = v := by
  simp [Array.set!, Array.setIfInBounds, hi]

private theorem getElem_set!_ne {α : Type} (a : Array α) (i j : Nat) (v : α)
    (hj : j < a.size) (hne : i ≠ j) : (a.set! i v)[j]'(by simp [hj]) = a[j]'hj := by
  by_cases hi : i < a.size
  · simp [Array.set!, Array.setIfInBounds, hi, Array.getElem_set, hne]
  · simp [Array.set!, Array.setIfInBounds, hi]

theorem inv_preserved_publish {st st' : State} (hInv : Invariant st)
    (hPub : pePublish st = some st') : Invariant st' := by
  unfold pePublish at hPub
  have hSz : st.slots.size = st.slotCount := hInv.slotsSize
  split at hPub
  · contradiction
  · split at hPub
    · contradiction
    · dsimp only at hPub
      split at hPub
      · contradiction
      · rename_i _hCond1 hWin _hFree
        have hWinLt : st.producerSeq - st.completedSeq < st.slotCount := by omega
        injection hPub with hEq
        subst hEq
        have hIdxLt : st.producerSeq % st.slotCount < st.slotCount :=
          Nat.mod_lt _ (by have := hInv.slotCountGe2; omega)
        have hIdxSz : st.producerSeq % st.slotCount < st.slots.size := by rw [hSz]; exact hIdxLt
        refine
          { slotCountGe2 := hInv.slotCountGe2
            slotsSize := by simp [hSz]
            orderCompletedConsumer := hInv.orderCompletedConsumer
            orderConsumerProducer := Nat.le_succ_of_le hInv.orderConsumerProducer
            windowBound := by dsimp only; omega
            flushBound := ⟨hInv.flushBound.1, Nat.le_succ_of_le hInv.flushBound.2⟩
            historyExact := by
              dsimp only
              rw [hInv.historyExact]
              exact (seqRange_append_one (Nat.zero_le _)).symm
            observedExact := hInv.observedExact
            slotOwnership := fun i hi => ?_ }
        dsimp only
        by_cases hEqIdx : i = st.producerSeq % st.slotCount
        · subst hEqIdx
          right; left
          refine ⟨st.producerSeq, hInv.orderConsumerProducer, Nat.lt_succ_self _, rfl, ?_⟩
          exact getElem_set!_self st.slots (st.producerSeq % st.slotCount) _ hIdxSz
        · have hGet : (st.slots.set! (st.producerSeq % st.slotCount)
              { state := .published, seqToken := st.producerSeq + 1 })[i]'(by simp [hSz]; exact hi) =
              st.slots[i]'(by rw [hSz]; exact hi) := by
            exact getElem_set!_ne st.slots (st.producerSeq % st.slotCount) i _ (by rw [hSz]; exact hi) (Ne.symm hEqIdx)
          rw [hGet]
          rcases hInv.slotOwnership i hi with h1 | h2 | h3
          · left; exact h1
          · right; left
            rcases h2 with ⟨s, hs1, hs2, hmod, hm⟩
            exact ⟨s, hs1, Nat.lt_succ_of_lt hs2, hmod, hm⟩
          · right; right
            rcases h3 with ⟨hnone, hm⟩
            refine ⟨fun s hs1 hs2 => ?_, hm⟩
            by_cases hsp : s = st.producerSeq
            · subst hsp; exact Ne.symm hEqIdx
            · exact hnone s hs1 (by omega)

theorem inv_preserved_adopt {st st' : State} (hInv : Invariant st)
    (hAd : unixAdopt st = some st') : Invariant st' := by
  unfold unixAdopt at hAd
  have hSz : st.slots.size = st.slotCount := hInv.slotsSize
  split at hAd
  · contradiction
  · split at hAd
    · contradiction
    · rename_i _hCond1 hLt
      dsimp only at hAd
      have hConsLt : st.consumerSeq < st.producerSeq := by omega
      have hIdxLt : st.consumerSeq % st.slotCount < st.slotCount :=
        Nat.mod_lt _ (by have := hInv.slotCountGe2; omega)
      have hIdxSz : st.consumerSeq % st.slotCount < st.slots.size := by rw [hSz]; exact hIdxLt
      have hGetSome : st.slots[st.consumerSeq % st.slotCount]? =
          some (st.slots[st.consumerSeq % st.slotCount]'hIdxSz) := Array.getElem?_eq_getElem hIdxSz
      rw [hGetSome] at hAd
      dsimp only at hAd
      split at hAd
      · rename_i hMatch
        injection hAd with hEq
        subst hEq
        simp only [Bool.and_eq_true, beq_iff_eq] at hMatch
        refine
          { slotCountGe2 := hInv.slotCountGe2
            slotsSize := by simp [hSz]
            orderCompletedConsumer := Nat.le_succ_of_le hInv.orderCompletedConsumer
            orderConsumerProducer := hConsLt
            windowBound := hInv.windowBound
            flushBound := hInv.flushBound
            historyExact := hInv.historyExact
            observedExact := by
              dsimp only
              rw [hInv.observedExact]
              exact (seqRange_append_one (Nat.zero_le _)).symm
            slotOwnership := fun i hi => ?_ }
        dsimp only
        by_cases hEqIdx : i = st.consumerSeq % st.slotCount
        · subst hEqIdx
          left
          refine ⟨st.consumerSeq, hInv.orderCompletedConsumer, Nat.lt_succ_self _, rfl, ?_⟩
          rw [getElem_set!_self st.slots (st.consumerSeq % st.slotCount) _ hIdxSz, hMatch.2]
        · have hGet : (st.slots.set! (st.consumerSeq % st.slotCount)
              { state := .ingested, seqToken := (st.slots[st.consumerSeq % st.slotCount]'hIdxSz).seqToken })[i]'(by simp [hSz]; exact hi) =
              st.slots[i]'(by rw [hSz]; exact hi) := by
            exact getElem_set!_ne st.slots (st.consumerSeq % st.slotCount) i _ (by rw [hSz]; exact hi) (Ne.symm hEqIdx)
          rw [hGet]
          rcases hInv.slotOwnership i hi with h1 | h2 | h3
          · left
            rcases h1 with ⟨s, hs1, hs2, hmod, hm⟩
            exact ⟨s, hs1, Nat.lt_succ_of_lt hs2, hmod, hm⟩
          · right; left
            rcases h2 with ⟨s, hs1, hs2, hmod, hm⟩
            have hne : s ≠ st.consumerSeq := by
              intro hseq; subst hseq; exact hEqIdx hmod.symm
            exact ⟨s, by omega, hs2, hmod, hm⟩
          · right; right; exact h3
      · contradiction

theorem inv_preserved_finish {st st' : State} (hInv : Invariant st)
    (hFin : workerFinishDecode st = some st') : Invariant st' := by
  unfold workerFinishDecode at hFin
  have hSz : st.slots.size = st.slotCount := hInv.slotsSize
  split at hFin
  · contradiction
  · split at hFin
    · contradiction
    · rename_i _hCond1 hLt
      dsimp only at hFin
      have hCompLt : st.completedSeq < st.consumerSeq := by omega
      have hIdxLt : st.completedSeq % st.slotCount < st.slotCount :=
        Nat.mod_lt _ (by have := hInv.slotCountGe2; omega)
      have hIdxSz : st.completedSeq % st.slotCount < st.slots.size := by rw [hSz]; exact hIdxLt
      have hGetSome : st.slots[st.completedSeq % st.slotCount]? =
          some (st.slots[st.completedSeq % st.slotCount]'hIdxSz) := Array.getElem?_eq_getElem hIdxSz
      rw [hGetSome] at hFin
      dsimp only at hFin
      split at hFin
      · injection hFin with hEq
        subst hEq
        refine
          { slotCountGe2 := hInv.slotCountGe2
            slotsSize := by simp [hSz]
            orderCompletedConsumer := hCompLt
            orderConsumerProducer := hInv.orderConsumerProducer
            windowBound := by dsimp only; have := hInv.windowBound; omega
            flushBound := hInv.flushBound
            historyExact := hInv.historyExact
            observedExact := hInv.observedExact
            slotOwnership := fun i hi => ?_ }
        dsimp only
        by_cases hEqIdx : i = st.completedSeq % st.slotCount
        · subst hEqIdx
          right; right
          refine ⟨fun s hs1 hs2 => ?_, getElem_set!_self st.slots (st.completedSeq % st.slotCount) _ hIdxSz⟩
          have hwin : s - st.completedSeq < st.slotCount := by
            have := hInv.windowBound; omega
          exact (slot_index_unique_in_window hInv.slotCountGe2 (by omega) hwin).symm
        · have hGet : (st.slots.set! (st.completedSeq % st.slotCount)
              { state := .free, seqToken := 0 })[i]'(by simp [hSz]; exact hi) =
              st.slots[i]'(by rw [hSz]; exact hi) := by
            exact getElem_set!_ne st.slots (st.completedSeq % st.slotCount) i _ (by rw [hSz]; exact hi) (Ne.symm hEqIdx)
          rw [hGet]
          rcases hInv.slotOwnership i hi with h1 | h2 | h3
          · left
            rcases h1 with ⟨s, hs1, hs2, hmod, hm⟩
            have hne : s ≠ st.completedSeq := by
              intro hseq; subst hseq; exact hEqIdx hmod.symm
            exact ⟨s, by omega, hs2, hmod, hm⟩
          · right; left; exact h2
          · right; right
            rcases h3 with ⟨hnone, hm⟩
            exact ⟨fun s hs1 hs2 => hnone s (by omega) hs2, hm⟩
      · contradiction

theorem inv_preserved_flush {st : State} (hInv : Invariant st) :
    Invariant (peRequestFlush st) := by
  unfold peRequestFlush
  split
  · exact hInv
  · exact
      { slotCountGe2 := hInv.slotCountGe2
        slotsSize := hInv.slotsSize
        orderCompletedConsumer := hInv.orderCompletedConsumer
        orderConsumerProducer := hInv.orderConsumerProducer
        windowBound := hInv.windowBound
        flushBound := by dsimp only; have := hInv.flushBound; omega
        historyExact := hInv.historyExact
        observedExact := hInv.observedExact
        slotOwnership := hInv.slotOwnership }

theorem inv_preserved_ack {st : State} (hInv : Invariant st) :
    Invariant (workerAckFlush st) := by
  unfold workerAckFlush
  split
  · exact
      { slotCountGe2 := hInv.slotCountGe2
        slotsSize := hInv.slotsSize
        orderCompletedConsumer := hInv.orderCompletedConsumer
        orderConsumerProducer := hInv.orderConsumerProducer
        windowBound := hInv.windowBound
        flushBound := by dsimp only; have := hInv.flushBound; omega
        historyExact := hInv.historyExact
        observedExact := hInv.observedExact
        slotOwnership := hInv.slotOwnership }
  · exact hInv

theorem inv_preserved_failstop {st : State} (hInv : Invariant st) :
    Invariant (enterFailStop st) :=
  { slotCountGe2 := hInv.slotCountGe2
    slotsSize := hInv.slotsSize
    orderCompletedConsumer := hInv.orderCompletedConsumer
    orderConsumerProducer := hInv.orderConsumerProducer
    windowBound := hInv.windowBound
    flushBound := hInv.flushBound
    historyExact := hInv.historyExact
    observedExact := hInv.observedExact
    slotOwnership := hInv.slotOwnership }

end Dxmt9Rings.CommandRing
