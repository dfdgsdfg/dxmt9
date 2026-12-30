/-
  Dxmt9Rings/CommandRing.lean
  Unbounded parametric formalization and proofs for the Shared Command Ring
  (include/dxmt9/device_c.h D9CSharedCommandRingHeader,
   src/d3d9/wire/d3d9_shared_command_ring_policy.hpp,
   src/d3d9/pe/d3d9_pe_device_recorder.cpp,
   src/d3d9/provider/device_c_direct_wire_ingress.cpp,
   src/dxmt9/metal/dxmt9_direct_encode_queue.cpp).
  Requirement: R-VERIF-10.3.

  Models copy-then-early-release (F2/F3): Unix ingress copies each slot into
  private snapshot memory and immediately frees the ring slot back to `.free`
  (`consumerSeq` governs slot reuse), while GPU retirement (`completedSeq`)
  tracks decoding/completion of the independent private copies independently
  so PE can reuse freed slots before GPU completion passes them.

  Exclusions (R-VERIF-10.9): does not prove ARM64/x86 atomic weak-memory
  reordering, Wine PE/unix virtual-memory mapping faults, or OS wakeup fairness.
-/

namespace Dxmt9Rings.CommandRing

inductive SlotState where
  | free
  | published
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
  retiredFifo : List Nat := []
  deriving DecidableEq, Repr

def init (slotCount : Nat) : State :=
  { slotCount := slotCount
    slots := Array.replicate slotCount {} }

def isSlotFree (st : State) (idx : Nat) : Bool :=
  match st.slots[idx]? with
  | some m => m.state == .free
  | none => false

/-- Shared PE publish eligibility matches `canPublishSharedCommandSlot`:
    failStop is clear, slotCount >= 2, and the target slot is `.free`
    (no GPU-retirement gate `producerSeq - completedSeq < slotCount`). -/
def pePublish (st : State) : Option State :=
  if st.failStop || st.slotCount < 2 || st.slots.size != st.slotCount then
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

/-- Unix ingress copies the published slot into private snapshot memory and
    immediately releases the ring slot back to `.free`. -/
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
        let nextSlots := st.slots.set! idx { state := .free, seqToken := 0 }
        some { st with
          consumerSeq := expected
          slots := nextSlots
          observedFifo := st.observedFifo ++ [expected] }
      else
        none
    | none => none

/-- Worker completes decoding from its private snapshot copy and retires
    `completedSeq` independently of the shared ring slots. -/
def workerFinishDecode (st : State) : Option State :=
  if st.slotCount < 2 || st.slots.size != st.slotCount then
    none
  else if st.completedSeq >= st.consumerSeq then
    none
  else
    let expected := st.completedSeq + 1
    some { st with
      completedSeq := expected
      retiredFifo := st.retiredFifo ++ [expected] }

def peRequestFlush (st : State) : State :=
  if st.failStop then st
  else { st with requestedFlushSeq := max st.requestedFlushSeq st.producerSeq }

def peRequestFlushTo (st : State) (target : Nat) : State :=
  if st.failStop then st
  else { st with requestedFlushSeq := max st.requestedFlushSeq (min target st.producerSeq) }

def kSharedSlotSeqMapSize : Nat := 64

/-- Pure model of `DirectEncodeQueue::syncSharedFlushRequestFast` resolving a
    producer sequence through the bounded 64-entry slot-seq map, falling back
    conservatively to `lastAdmittedChunkSeq` on size mismatch or wraparound. -/
def resolveSharedFlushChunkSeq (mapSize : Nat) (entries : Array (Nat × Nat))
    (reqFlush lastAdmittedChunkSeq : Nat) : Nat :=
  if mapSize == 0 || entries.size != mapSize then
    lastAdmittedChunkSeq
  else
    match entries[reqFlush % mapSize]? with
    | some (mappedProd, mappedChunk) =>
      if mappedProd == reqFlush && mappedChunk > 0 then mappedChunk
      else lastAdmittedChunkSeq
    | none => lastAdmittedChunkSeq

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

/-- Core structural invariant for unbounded SharedCommandRing separating
    slot reuse (`consumerSeq`) from GPU retirement (`completedSeq`). -/
structure Invariant (st : State) : Prop where
  slotCountGe2 : st.slotCount ≥ 2
  slotsSize : st.slots.size = st.slotCount
  orderCompletedConsumer : st.completedSeq ≤ st.consumerSeq
  orderConsumerProducer : st.consumerSeq ≤ st.producerSeq
  slotWindowBound : st.producerSeq - st.consumerSeq ≤ st.slotCount
  flushBound : st.ackFlushSeq ≤ st.requestedFlushSeq ∧ st.requestedFlushSeq ≤ st.producerSeq
  historyExact : st.publishedHistory = seqRange 0 st.producerSeq
  observedExact : st.observedFifo = seqRange 0 st.consumerSeq
  retiredExact : st.retiredFifo = seqRange 0 st.completedSeq
  slotOwnership : ∀ i (hi : i < st.slotCount),
    let m := st.slots[i]'(by rw [slotsSize]; exact hi)
    (∃ s, st.consumerSeq ≤ s ∧ s < st.producerSeq ∧ s % st.slotCount = i ∧
          m = { state := .published, seqToken := s + 1 }) ∨
    ((∀ s, st.consumerSeq ≤ s → s < st.producerSeq → s % st.slotCount ≠ i) ∧
     m = { state := .free, seqToken := 0 })

theorem inv_init {slotCount : Nat} (h : slotCount ≥ 2) : Invariant (init slotCount) where
  slotCountGe2 := h
  slotsSize := by simp [init]
  orderCompletedConsumer := Nat.le_refl 0
  orderConsumerProducer := Nat.le_refl 0
  slotWindowBound := by simp [init]
  flushBound := by simp [init]
  historyExact := by simp [init, seqRange]
  observedExact := by simp [init, seqRange]
  retiredExact := by simp [init, seqRange]
  slotOwnership := fun i hi => by
    right
    refine ⟨fun s hs1 hs2 => by simp [init] at hs1 hs2, ?_⟩
    simp [init]

/-- Every valid state refines a serial FIFO: observedFifo is an exact prefix of publishedHistory. -/
theorem fifo_refinement {st : State} (hInv : Invariant st) :
    st.publishedHistory = st.observedFifo ++ seqRange st.consumerSeq st.producerSeq := by
  rw [hInv.historyExact, hInv.observedExact]
  exact seqRange_split (Nat.zero_le _) hInv.orderConsumerProducer

/-- Retired GPU completions form an exact prefix of ingested snapshot copies. -/
theorem retired_refines_observed {st : State} (hInv : Invariant st) :
    st.observedFifo = st.retiredFifo ++ seqRange st.completedSeq st.consumerSeq := by
  rw [hInv.observedExact, hInv.retiredExact]
  exact seqRange_split (Nat.zero_le _) hInv.orderCompletedConsumer

/-- Fail-stop is absorbing for publish and adopt. -/
theorem failstop_absorbing_publish {st : State} (hfs : st.failStop = true) :
    pePublish st = none := by
  simp [pePublish, hfs]

theorem failstop_absorbing_adopt {st : State} (hfs : st.failStop = true) :
    unixAdopt st = none := by
  simp [unixAdopt, hfs]

/-- pePublish never overwrites a Published slot. -/
theorem no_overwrite_live_slot {st st' : State} (hPub : pePublish st = some st') :
    ∃ tok, st.slots[st.producerSeq % st.slotCount]? = some { state := .free, seqToken := tok } := by
  unfold pePublish at hPub
  split at hPub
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
  · dsimp only at hPub
    split at hPub
    · contradiction
    · rename_i _hCond1 hNotFree
      injection hPub with hEq
      subst hEq
      have hIdxLt : st.producerSeq % st.slotCount < st.slotCount :=
        Nat.mod_lt _ (by have := hInv.slotCountGe2; omega)
      have hIdxSz : st.producerSeq % st.slotCount < st.slots.size := by rw [hSz]; exact hIdxLt
      simp only [Bool.not_eq_true', isSlotFree, Array.getElem?_eq_getElem hIdxSz] at hNotFree
      -- Derive slotWindowBound strictly from slotOwnership + target slot being free.
      have hWinLt : st.producerSeq - st.consumerSeq < st.slotCount := by
        cases Nat.lt_or_ge (st.producerSeq - st.consumerSeq) st.slotCount with
        | inl hlt => exact hlt
        | inr hGe =>
          have hFull : st.producerSeq - st.consumerSeq = st.slotCount := by
            have := hInv.slotWindowBound; omega
          have hConsMod : st.consumerSeq % st.slotCount = st.producerSeq % st.slotCount := by
            have hProdEq : st.producerSeq = st.consumerSeq + st.slotCount := by omega
            rw [hProdEq, Nat.add_mod_right]
          rcases hInv.slotOwnership (st.producerSeq % st.slotCount) hIdxLt with hPubSlot | hFreeSlot
          · rcases hPubSlot with ⟨_, _, _, _, hm⟩
            rw [hm] at hNotFree
            simp at hNotFree
          · rcases hFreeSlot with ⟨hNone, _⟩
            have hConsLtProd : st.consumerSeq < st.producerSeq := by
              have := hInv.slotCountGe2; omega
            exact absurd hConsMod (hNone st.consumerSeq (Nat.le_refl _) hConsLtProd)
      refine
        { slotCountGe2 := hInv.slotCountGe2
          slotsSize := by simp [hSz]
          orderCompletedConsumer := hInv.orderCompletedConsumer
          orderConsumerProducer := Nat.le_succ_of_le hInv.orderConsumerProducer
          slotWindowBound := by dsimp only; omega
          flushBound := ⟨hInv.flushBound.1, Nat.le_succ_of_le hInv.flushBound.2⟩
          historyExact := by
            dsimp only
            rw [hInv.historyExact]
            exact (seqRange_append_one (Nat.zero_le _)).symm
          observedExact := hInv.observedExact
          retiredExact := hInv.retiredExact
          slotOwnership := fun i hi => ?_ }
      dsimp only
      by_cases hEqIdx : i = st.producerSeq % st.slotCount
      · subst hEqIdx
        left
        refine ⟨st.producerSeq, hInv.orderConsumerProducer, Nat.lt_succ_self _, rfl, ?_⟩
        exact getElem_set!_self st.slots (st.producerSeq % st.slotCount) _ hIdxSz
      · have hGet : (st.slots.set! (st.producerSeq % st.slotCount)
            { state := .published, seqToken := st.producerSeq + 1 })[i]'(by simp [hSz]; exact hi) =
            st.slots[i]'(by rw [hSz]; exact hi) := by
          exact getElem_set!_ne st.slots (st.producerSeq % st.slotCount) i _ (by rw [hSz]; exact hi) (Ne.symm hEqIdx)
        rw [hGet]
        rcases hInv.slotOwnership i hi with h1 | h2
        · left
          rcases h1 with ⟨s, hs1, hs2, hmod, hm⟩
          exact ⟨s, hs1, Nat.lt_succ_of_lt hs2, hmod, hm⟩
        · right
          rcases h2 with ⟨hnone, hm⟩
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
            slotWindowBound := by dsimp only; have := hInv.slotWindowBound; omega
            flushBound := hInv.flushBound
            historyExact := hInv.historyExact
            observedExact := by
              dsimp only
              rw [hInv.observedExact]
              exact (seqRange_append_one (Nat.zero_le _)).symm
            retiredExact := hInv.retiredExact
            slotOwnership := fun i hi => ?_ }
        dsimp only
        by_cases hEqIdx : i = st.consumerSeq % st.slotCount
        · subst hEqIdx
          right
          refine ⟨fun s hs1 hs2 => ?_, getElem_set!_self st.slots (st.consumerSeq % st.slotCount) _ hIdxSz⟩
          have hwin : s - st.consumerSeq < st.slotCount := by
            have := hInv.slotWindowBound; omega
          exact (slot_index_unique_in_window hInv.slotCountGe2 (by omega) hwin).symm
        · have hGet : (st.slots.set! (st.consumerSeq % st.slotCount)
              { state := .free, seqToken := 0 })[i]'(by simp [hSz]; exact hi) =
              st.slots[i]'(by rw [hSz]; exact hi) := by
            exact getElem_set!_ne st.slots (st.consumerSeq % st.slotCount) i _ (by rw [hSz]; exact hi) (Ne.symm hEqIdx)
          rw [hGet]
          rcases hInv.slotOwnership i hi with h1 | h2
          · left
            rcases h1 with ⟨s, hs1, hs2, hmod, hm⟩
            have hne : s ≠ st.consumerSeq := by
              intro hseq; subst hseq; exact hEqIdx hmod.symm
            exact ⟨s, by omega, hs2, hmod, hm⟩
          · right
            rcases h2 with ⟨hnone, hm⟩
            exact ⟨fun s hs1 hs2 => hnone s (by omega) hs2, hm⟩
      · contradiction

theorem inv_preserved_finish {st st' : State} (hInv : Invariant st)
    (hFin : workerFinishDecode st = some st') : Invariant st' := by
  unfold workerFinishDecode at hFin
  split at hFin
  · contradiction
  · split at hFin
    · contradiction
    · rename_i _hCond1 hLt
      injection hFin with hEq
      subst hEq
      exact
        { slotCountGe2 := hInv.slotCountGe2
          slotsSize := hInv.slotsSize
          orderCompletedConsumer := by dsimp only; omega
          orderConsumerProducer := hInv.orderConsumerProducer
          slotWindowBound := hInv.slotWindowBound
          flushBound := hInv.flushBound
          historyExact := hInv.historyExact
          observedExact := hInv.observedExact
          retiredExact := by
            dsimp only
            rw [hInv.retiredExact]
            exact (seqRange_append_one (Nat.zero_le _)).symm
          slotOwnership := hInv.slotOwnership }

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
        slotWindowBound := hInv.slotWindowBound
        flushBound := by dsimp only; have := hInv.flushBound; omega
        historyExact := hInv.historyExact
        observedExact := hInv.observedExact
        retiredExact := hInv.retiredExact
        slotOwnership := hInv.slotOwnership }

theorem inv_preserved_flush_to {st : State} (target : Nat) (hInv : Invariant st) :
    Invariant (peRequestFlushTo st target) := by
  unfold peRequestFlushTo
  split
  · exact hInv
  · exact
      { slotCountGe2 := hInv.slotCountGe2
        slotsSize := hInv.slotsSize
        orderCompletedConsumer := hInv.orderCompletedConsumer
        orderConsumerProducer := hInv.orderConsumerProducer
        slotWindowBound := hInv.slotWindowBound
        flushBound := by dsimp only; have := hInv.flushBound; omega
        historyExact := hInv.historyExact
        observedExact := hInv.observedExact
        retiredExact := hInv.retiredExact
        slotOwnership := hInv.slotOwnership }

theorem peRequestFlush_eq_flushTo_producer (st : State) :
    peRequestFlush st = peRequestFlushTo st st.producerSeq := by
  simp [peRequestFlush, peRequestFlushTo]

theorem resolveSharedFlushChunkSeq_exact_within_window
    (mapSize : Nat) (entries : Array (Nat × Nat))
    (reqFlush mappedChunk lastAdmittedChunkSeq : Nat)
    (hSizePos : mapSize > 0) (hSizeEq : entries.size = mapSize)
    (hChunkPos : mappedChunk > 0)
    (hSlot : entries[reqFlush % mapSize]? = some (reqFlush, mappedChunk)) :
    resolveSharedFlushChunkSeq mapSize entries reqFlush lastAdmittedChunkSeq = mappedChunk := by
  unfold resolveSharedFlushChunkSeq
  have hNe0 : (mapSize == 0) = false := by
    cases mapSize with
    | zero => omega
    | succ _ => rfl
  simp [hNe0, hSizeEq, hSlot, hChunkPos]

theorem resolveSharedFlushChunkSeq_wraparound_conservative
    (mapSize : Nat) (entries : Array (Nat × Nat))
    (reqFlush mappedProd mappedChunk lastAdmittedChunkSeq : Nat)
    (hSlot : entries[reqFlush % mapSize]? = some (mappedProd, mappedChunk))
    (hMismatch : mappedProd ≠ reqFlush) :
    resolveSharedFlushChunkSeq mapSize entries reqFlush lastAdmittedChunkSeq =
      lastAdmittedChunkSeq := by
  unfold resolveSharedFlushChunkSeq
  split
  · rfl
  · rw [hSlot]
    have hF : (mappedProd == reqFlush) = false := beq_false_of_ne hMismatch
    simp [hF]

theorem inv_preserved_ack {st : State} (hInv : Invariant st) :
    Invariant (workerAckFlush st) := by
  unfold workerAckFlush
  split
  · exact
      { slotCountGe2 := hInv.slotCountGe2
        slotsSize := hInv.slotsSize
        orderCompletedConsumer := hInv.orderCompletedConsumer
        orderConsumerProducer := hInv.orderConsumerProducer
        slotWindowBound := hInv.slotWindowBound
        flushBound := by dsimp only; have := hInv.flushBound; omega
        historyExact := hInv.historyExact
        observedExact := hInv.observedExact
        retiredExact := hInv.retiredExact
        slotOwnership := hInv.slotOwnership }
  · exact hInv

theorem inv_preserved_failstop {st : State} (hInv : Invariant st) :
    Invariant (enterFailStop st) :=
  { slotCountGe2 := hInv.slotCountGe2
    slotsSize := hInv.slotsSize
    orderCompletedConsumer := hInv.orderCompletedConsumer
    orderConsumerProducer := hInv.orderConsumerProducer
    slotWindowBound := hInv.slotWindowBound
    flushBound := hInv.flushBound
    historyExact := hInv.historyExact
    observedExact := hInv.observedExact
    retiredExact := hInv.retiredExact
    slotOwnership := hInv.slotOwnership }

/-- Explicit witness (F3): on a 2-slot ring, PE publishes 1 and 2, Unix adopts
    both (freeing both ring slots while GPU `completedSeq` remains 0), and PE
    successfully publishes 3 BEFORE any GPU retirement, preserving `Invariant`. -/
theorem slot_reuse_before_gpu_retirement_witness :
    ∃ st5,
      (do
        let st1 ← pePublish (init 2)
        let st2 ← pePublish st1
        let st3 ← unixAdopt st2
        let st4 ← unixAdopt st3
        pePublish st4) = some st5 ∧
      st5.producerSeq = 3 ∧
      st5.consumerSeq = 2 ∧
      st5.completedSeq = 0 ∧
      Invariant st5 := by
  have h0 : Invariant (init 2) := inv_init (by omega)
  cases h1 : pePublish (init 2) with
  | none => simp [pePublish, init, isSlotFree] at h1
  | some s1 =>
    have hi1 : Invariant s1 := inv_preserved_publish h0 h1
    cases h2 : pePublish s1 with
    | none => simp [pePublish, init, isSlotFree] at h1; subst h1; simp [pePublish, isSlotFree] at h2
    | some s2 =>
      have hi2 : Invariant s2 := inv_preserved_publish hi1 h2
      cases h3 : unixAdopt s2 with
      | none =>
        simp [pePublish, init, isSlotFree] at h1; subst h1
        simp [pePublish, isSlotFree] at h2; subst h2
        simp [unixAdopt] at h3
      | some s3 =>
        have hi3 : Invariant s3 := inv_preserved_adopt hi2 h3
        cases h4 : unixAdopt s3 with
        | none =>
          simp [pePublish, init, isSlotFree] at h1; subst h1
          simp [pePublish, isSlotFree] at h2; subst h2
          simp [unixAdopt] at h3; subst h3
          simp [unixAdopt] at h4
        | some s4 =>
          have hi4 : Invariant s4 := inv_preserved_adopt hi3 h4
          cases h5 : pePublish s4 with
          | none =>
            simp [pePublish, init, isSlotFree] at h1; subst h1
            simp [pePublish, isSlotFree] at h2; subst h2
            simp [unixAdopt] at h3; subst h3
            simp [unixAdopt] at h4; subst h4
            simp [pePublish, isSlotFree] at h5
          | some s5 =>
            have hi5 : Invariant s5 := inv_preserved_publish hi4 h5
            refine ⟨s5, ?_, ?_, ?_, ?_, hi5⟩
            · simp [Bind.bind, Option.bind, h2, h3, h4, h5]
            · simp [pePublish, init, isSlotFree] at h1; subst h1
              simp [pePublish, isSlotFree] at h2; subst h2
              simp [unixAdopt] at h3; subst h3
              simp [unixAdopt] at h4; subst h4
              simp [pePublish, isSlotFree] at h5; subst h5
              rfl
            · simp [pePublish, init, isSlotFree] at h1; subst h1
              simp [pePublish, isSlotFree] at h2; subst h2
              simp [unixAdopt] at h3; subst h3
              simp [unixAdopt] at h4; subst h4
              simp [pePublish, isSlotFree] at h5; subst h5
              rfl
            · simp [pePublish, init, isSlotFree] at h1; subst h1
              simp [pePublish, isSlotFree] at h2; subst h2
              simp [unixAdopt] at h3; subst h3
              simp [unixAdopt] at h4; subst h4
              simp [pePublish, isSlotFree] at h5; subst h5
              rfl

/-- Pure scalar PE publish eligibility predicate extracted to C++23 (`d3d9_shared_command_ring_policy.hpp`). -/
def canPublishSharedCommandSlot (failStop slotCount slotState : Nat) : Bool :=
  failStop == 0 && slotCount >= 2 && slotState == 0

theorem canPublishSharedCommandSlot_iff_pePublish_ready
    (st : State) (hSize : st.slots.size = st.slotCount) (slotState : Nat)
    (hFree : slotState == 0 ↔ isSlotFree st (st.producerSeq % st.slotCount) = true) :
    canPublishSharedCommandSlot (if st.failStop then 1 else 0) st.slotCount slotState = true ↔
      (pePublish st).isSome = true := by
  unfold canPublishSharedCommandSlot pePublish
  have hSzF : (st.slots.size != st.slotCount) = false := by simp [hSize]
  cases hf : st.failStop <;> by_cases hc : st.slotCount < 2
  · have hnot : ¬(2 ≤ st.slotCount) := by omega
    simp [hc, hnot]
  · simp only [Bool.false_eq_true, ↓reduceIte, beq_self_eq_true, Bool.true_and,
      Bool.false_or, hc, hSzF, Bool.or_false, Bool.and_eq_true, decide_eq_true_eq]
    have hge : st.slotCount ≥ 2 := by omega
    simp only [hge, true_and]
    rw [hFree]
    cases hslot : isSlotFree st (st.producerSeq % st.slotCount) <;> simp
  · simp [hc]
  · simp [hc]

def kCommandPrefixRecords : Nat := 512
def kPrefixCpuBoundSuppressStreak : Nat := 2
def kDeferredCbOrphanTimeoutMs : Nat := 3
def kDeferredCbClosedPassTimeoutMs : Nat := 16
def kDeferredCbOpenPassTimeoutMs : Nat := 48
def kDeferredCbEarlyKickPasses : Nat := 12
def kDeferredCbMaxInPassQueries : Nat := 256

/-- Updates the consecutive GPU-idle-at-Present streak used to suppress
    mid-frame 512-record command prefixes on CPU-bound runtimes. -/
def stepPrefixGpuIdleStreak (streak prevSubmittedPresent completedPresent : Nat) : Nat :=
  if prevSubmittedPresent == 0 then 0
  else if completedPresent >= prevSubmittedPresent then
    if streak < kPrefixCpuBoundSuppressStreak then streak + 1 else kPrefixCpuBoundSuppressStreak
  else 0

/-- Pure scalar PE command-prefix publication gate extracted to C++23
    (`d3d9_pe_command_prefix.hpp`). -/
def shouldPublishCommandPrefix (firstWriter : Bool) (records : Nat)
    (grouped sleeping failed : Bool)
    (producer consumer submittedPresent completedPresent cpuIdleStreak : Nat) : Bool :=
  firstWriter && records == kCommandPrefixRecords && !grouped && sleeping && !failed &&
  producer == consumer && submittedPresent <= completedPresent &&
  cpuIdleStreak < kPrefixCpuBoundSuppressStreak

/-- Pure scalar worker deferred-CB wait timeout policy extracted to C++23
    (`dxmt9_deferred_cb_policy.hpp`). -/
def deferredCbWaitTimeoutMs (hasDeferredChunk hasOpenRenderPass : Bool) : Nat :=
  if !hasDeferredChunk then kDeferredCbOrphanTimeoutMs
  else if hasOpenRenderPass then kDeferredCbOpenPassTimeoutMs
  else kDeferredCbClosedPassTimeoutMs

/-- Pure scalar worker post-chunk deferred-CB action classifier:
    0 = KeepOpen, 1 = FlushQueryCap, 2 = FlushEarlyKick. -/
def classifyDeferredCbPostChunkActionCode (passOpen : Bool)
    (passesInOpenCb inPassQueriesInOpenCb : Nat)
    (hasNextWireChunkReady hasInFlightGpuPresents : Bool) : Nat :=
  if inPassQueriesInOpenCb >= kDeferredCbMaxInPassQueries then 1
  else if !passOpen && passesInOpenCb >= kDeferredCbEarlyKickPasses &&
          inPassQueriesInOpenCb == 0 && !hasNextWireChunkReady &&
          !hasInFlightGpuPresents then 2
  else 0

theorem stepPrefixGpuIdleStreak_bounded (streak prevSub comp : Nat) :
    stepPrefixGpuIdleStreak streak prevSub comp ≤ kPrefixCpuBoundSuppressStreak := by
  unfold stepPrefixGpuIdleStreak kPrefixCpuBoundSuppressStreak
  split
  · omega
  · split
    · split <;> omega
    · omega

theorem stepPrefixGpuIdleStreak_resets_when_gpu_busy (streak prevSub comp : Nat)
    (hPrev : prevSub > 0) (hBusy : comp < prevSub) :
    stepPrefixGpuIdleStreak streak prevSub comp = 0 := by
  unfold stepPrefixGpuIdleStreak
  have hNe : (prevSub == 0) = false := by
    cases prevSub with
    | zero => omega
    | succ _ => rfl
  have hNotGe : ¬(comp ≥ prevSub) := by omega
  simp [hNe, hNotGe]

theorem stepPrefixGpuIdleStreak_saturates_when_cpu_bound (prevSub comp : Nat)
    (hPrev : prevSub > 0) (hIdle : comp ≥ prevSub) :
    stepPrefixGpuIdleStreak (stepPrefixGpuIdleStreak 0 prevSub comp) prevSub comp =
      kPrefixCpuBoundSuppressStreak := by
  unfold stepPrefixGpuIdleStreak kPrefixCpuBoundSuppressStreak
  have hNe : (prevSub == 0) = false := by
    cases prevSub with
    | zero => omega
    | succ _ => rfl
  simp [hNe, hIdle]

theorem shouldPublishCommandPrefix_suppressed_when_cpu_bound
    (firstWriter : Bool) (records : Nat) (grouped sleeping failed : Bool)
    (producer consumer submitted completed cpuIdleStreak : Nat)
    (hSuppressed : cpuIdleStreak ≥ kPrefixCpuBoundSuppressStreak) :
    shouldPublishCommandPrefix firstWriter records grouped sleeping failed
      producer consumer submitted completed cpuIdleStreak = false := by
  unfold shouldPublishCommandPrefix
  have hNotLt : decide (cpuIdleStreak < kPrefixCpuBoundSuppressStreak) = false := by
    simp only [decide_eq_false_iff_not]; omega
  simp [hNotLt]

theorem shouldPublishCommandPrefix_requires_exact_prefix_and_idle
    (firstWriter : Bool) (records : Nat) (grouped sleeping failed : Bool)
    (producer consumer submitted completed cpuIdleStreak : Nat)
    (hPub : shouldPublishCommandPrefix firstWriter records grouped sleeping failed
              producer consumer submitted completed cpuIdleStreak = true) :
    records = kCommandPrefixRecords ∧ submitted ≤ completed ∧
    cpuIdleStreak < kPrefixCpuBoundSuppressStreak := by
  unfold shouldPublishCommandPrefix at hPub
  simp only [Bool.and_eq_true, beq_iff_eq, Bool.not_eq_true', decide_eq_true_eq] at hPub
  exact ⟨hPub.1.1.1.1.1.1.2, hPub.1.2, hPub.2⟩

theorem deferredCbWaitTimeoutMs_strict_hierarchy :
    0 < deferredCbWaitTimeoutMs false false ∧
    deferredCbWaitTimeoutMs false false < deferredCbWaitTimeoutMs true false ∧
    deferredCbWaitTimeoutMs true false < deferredCbWaitTimeoutMs true true ∧
    deferredCbWaitTimeoutMs true true ≤ kDeferredCbOpenPassTimeoutMs := by
  decide

theorem classifyDeferredCbPostChunkActionCode_query_cap_forces_flush
    (passOpen : Bool) (passes inPassQueries : Nat) (hasNext hasInFlight : Bool)
    (hCap : inPassQueries ≥ kDeferredCbMaxInPassQueries) :
    classifyDeferredCbPostChunkActionCode passOpen passes inPassQueries hasNext hasInFlight = 1 := by
  unfold classifyDeferredCbPostChunkActionCode
  simp [hCap]

theorem classifyDeferredCbPostChunkActionCode_open_pass_never_early_kicks
    (passes inPassQueries : Nat) (hasNext hasInFlight : Bool) :
    classifyDeferredCbPostChunkActionCode true passes inPassQueries hasNext hasInFlight ≠ 2 := by
  unfold classifyDeferredCbPostChunkActionCode
  split <;> simp

/-- Consecutive spin-window misses before backing off to immediate CV park. -/
def kSpinMissBackoffStreak : Nat := 4

/-- Tight CPU-relax burst window (microseconds) before sleeping on CV. -/
def kSpinBurstTightUs : Nat := 25

/-- Pure scalar update for the adaptive shared-ring spin miss streak. -/
def stepSpinMissStreak (streak : Nat) (hit : Bool) : Nat :=
  if hit then 0
  else if streak < kSpinMissBackoffStreak then streak + 1
  else kSpinMissBackoffStreak

/-- Pure scalar adaptive spin window (microseconds); 0 means park immediately. -/
def sharedRingSpinWindowUs (streak : Nat) : Nat :=
  if streak < kSpinMissBackoffStreak then kSpinBurstTightUs else 0

theorem stepSpinMissStreak_bounded (streak : Nat) (hit : Bool) :
    stepSpinMissStreak streak hit ≤ kSpinMissBackoffStreak := by
  unfold stepSpinMissStreak kSpinMissBackoffStreak
  split
  · omega
  · split <;> omega

theorem stepSpinMissStreak_resets_on_hit (streak : Nat) :
    stepSpinMissStreak streak true = 0 := rfl

theorem sharedRingSpinWindowUs_zero_when_backed_off (streak : Nat)
    (h : streak ≥ kSpinMissBackoffStreak) :
    sharedRingSpinWindowUs streak = 0 := by
  unfold sharedRingSpinWindowUs
  have hNot : ¬(streak < kSpinMissBackoffStreak) := by omega
  simp [hNot]

theorem sharedRingSpinWindowUs_bounded (streak : Nat) :
    sharedRingSpinWindowUs streak ≤ kSpinBurstTightUs := by
  unfold sharedRingSpinWindowUs kSpinBurstTightUs
  split <;> omega

end Dxmt9Rings.CommandRing
