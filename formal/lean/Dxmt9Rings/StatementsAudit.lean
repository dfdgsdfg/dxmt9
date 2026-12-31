import Dxmt9Rings

/-!
# Pinned Headline Theorem Signatures for `Dxmt9Rings` (`R-VERIF-17.4`)
-/

-- R-VERIF-10.3: Shared Command Ring
example : ∀ {slotCount : Nat}, slotCount ≥ 2 →
    Dxmt9Rings.CommandRing.Invariant (Dxmt9Rings.CommandRing.init slotCount) :=
  Dxmt9Rings.CommandRing.inv_init

example : ∀ {st : Dxmt9Rings.CommandRing.State},
    Dxmt9Rings.CommandRing.Invariant st →
    st.publishedHistory =
      st.observedFifo ++ Dxmt9Rings.CommandRing.seqRange st.consumerSeq st.producerSeq :=
  Dxmt9Rings.CommandRing.fifo_refinement

example : ∀ {st : Dxmt9Rings.CommandRing.State},
    Dxmt9Rings.CommandRing.Invariant st →
    st.observedFifo =
      st.retiredFifo ++ Dxmt9Rings.CommandRing.seqRange st.completedSeq st.consumerSeq :=
  Dxmt9Rings.CommandRing.retired_refines_observed

example : ∀ {st st' : Dxmt9Rings.CommandRing.State},
    Dxmt9Rings.CommandRing.Invariant st →
    Dxmt9Rings.CommandRing.pePublish st = some st' →
    Dxmt9Rings.CommandRing.Invariant st' :=
  Dxmt9Rings.CommandRing.inv_preserved_publish

example : ∀ {st st' : Dxmt9Rings.CommandRing.State},
    Dxmt9Rings.CommandRing.Invariant st →
    Dxmt9Rings.CommandRing.unixAdopt st = some st' →
    Dxmt9Rings.CommandRing.Invariant st' :=
  Dxmt9Rings.CommandRing.inv_preserved_adopt

example : ∀ {st st' : Dxmt9Rings.CommandRing.State},
    Dxmt9Rings.CommandRing.Invariant st →
    Dxmt9Rings.CommandRing.workerFinishDecode st = some st' →
    Dxmt9Rings.CommandRing.Invariant st' :=
  Dxmt9Rings.CommandRing.inv_preserved_finish

example : ∀ {st st' : Dxmt9Rings.CommandRing.State},
    Dxmt9Rings.CommandRing.pePublish st = some st' →
    ∃ tok, st.slots[st.producerSeq % st.slotCount]? = some { state := .free, seqToken := tok } :=
  Dxmt9Rings.CommandRing.no_overwrite_live_slot

example : ∀ (st : Dxmt9Rings.CommandRing.State),
    st.slots.size = st.slotCount →
    ∀ (slotState : Nat),
    (slotState == 0 ↔
      Dxmt9Rings.CommandRing.isSlotFree st (st.producerSeq % st.slotCount) = true) →
    (Dxmt9Rings.CommandRing.canPublishSharedCommandSlot
      (if st.failStop then 1 else 0) st.slotCount slotState = true ↔
      (Dxmt9Rings.CommandRing.pePublish st).isSome = true) :=
  Dxmt9Rings.CommandRing.canPublishSharedCommandSlot_iff_pePublish_ready

example : ∀ (mapSize : Nat) (entries : Array (Nat × Nat))
    (reqFlush mappedChunk lastAdmittedChunkSeq : Nat),
    mapSize > 0 →
    entries.size = mapSize →
    mappedChunk > 0 →
    entries[reqFlush % mapSize]? = some (reqFlush, mappedChunk) →
    Dxmt9Rings.CommandRing.resolveSharedFlushChunkSeq mapSize entries reqFlush
      lastAdmittedChunkSeq = mappedChunk :=
  Dxmt9Rings.CommandRing.resolveSharedFlushChunkSeq_exact_within_window

example : ∀ (mapSize : Nat) (entries : Array (Nat × Nat))
    (reqFlush mappedProd mappedChunk lastAdmittedChunkSeq : Nat),
    entries[reqFlush % mapSize]? = some (mappedProd, mappedChunk) →
    mappedProd ≠ reqFlush →
    Dxmt9Rings.CommandRing.resolveSharedFlushChunkSeq mapSize entries reqFlush
      lastAdmittedChunkSeq = lastAdmittedChunkSeq :=
  Dxmt9Rings.CommandRing.resolveSharedFlushChunkSeq_wraparound_conservative

example :
    ∃ st5,
      (do
        let st1 ← Dxmt9Rings.CommandRing.pePublish (Dxmt9Rings.CommandRing.init 2)
        let st2 ← Dxmt9Rings.CommandRing.pePublish st1
        let st3 ← Dxmt9Rings.CommandRing.unixAdopt st2
        let st4 ← Dxmt9Rings.CommandRing.unixAdopt st3
        Dxmt9Rings.CommandRing.pePublish st4) = some st5 ∧
      st5.producerSeq = 3 ∧
      st5.consumerSeq = 2 ∧
      st5.completedSeq = 0 ∧
      Dxmt9Rings.CommandRing.Invariant st5 :=
  Dxmt9Rings.CommandRing.slot_reuse_before_gpu_retirement_witness

-- R-VERIF-10.4: Shared Upload Ring
example : ∀ {a a' : Dxmt9Rings.UploadRing.Allocator} {allocSize consumer : Nat}
    {r : Dxmt9Rings.UploadRing.AllocResult},
    Dxmt9Rings.UploadRing.tryAllocate a allocSize consumer = (a', r) →
    r.ok = true →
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
    r.nextCursor - consumer ≤ a.capacity :=
  Dxmt9Rings.UploadRing.tryAllocate_sound

example : ∀ {cap consumer c1 s1 c2 s2 : Nat},
    cap > 0 →
    consumer ≤ c1 →
    c1 + s1 ≤ c2 →
    c2 + s2 - consumer ≤ cap →
    c1 % cap + s1 ≤ cap →
    c2 % cap + s2 ≤ cap →
    s1 > 0 →
    s2 > 0 →
    (c1 % cap + s1 ≤ c2 % cap) ∨ (c2 % cap + s2 ≤ c1 % cap) :=
  Dxmt9Rings.UploadRing.live_intervals_disjoint

example : ∀ {a a' : Dxmt9Rings.UploadRing.Allocator} {allocSize liveConsumer : Nat}
    {r : Dxmt9Rings.UploadRing.AllocResult},
    a.cachedConsumer ≤ liveConsumer →
    liveConsumer ≤ a.writeCursor →
    Dxmt9Rings.UploadRing.tryAllocateCached a allocSize liveConsumer = (a', r) →
    r.ok = true →
    ∃ aDirect, Dxmt9Rings.UploadRing.tryAllocate a allocSize liveConsumer = (aDirect, r) ∧
      aDirect.writeCursor = a'.writeCursor :=
  Dxmt9Rings.UploadRing.tryAllocateCached_refines

example : Dxmt9Rings.UploadRing.TrackerRefines {} [] :=
  Dxmt9Rings.UploadRing.trackerRefines_init

example : ∀ {t : Dxmt9Rings.UploadRing.TrackerState} {inFlight : List Nat} {c : Nat},
    Dxmt9Rings.UploadRing.TrackerRefines t inFlight →
    ((t.maxNotedDeferred < c ∧ t.publishedCursor < c) ∨ c ≤ t.maxNotedDeferred) →
    Dxmt9Rings.UploadRing.TrackerRefines (Dxmt9Rings.UploadRing.noteDeferred t c)
      (if c ≤ t.maxNotedDeferred then inFlight else c :: inFlight) :=
  Dxmt9Rings.UploadRing.trackerRefines_preserved_note_or_renote

example : ∀ {t : Dxmt9Rings.UploadRing.TrackerState} {inFlight : List Nat} {c : Nat},
    Dxmt9Rings.UploadRing.TrackerRefines t inFlight →
    Dxmt9Rings.UploadRing.TrackerRefines
      (Dxmt9Rings.UploadRing.completeNonDeferred t c) inFlight :=
  Dxmt9Rings.UploadRing.trackerRefines_preserved_nonDeferred

example : ∀ {t : Dxmt9Rings.UploadRing.TrackerState} {inFlight : List Nat} {c : Nat},
    Dxmt9Rings.UploadRing.TrackerRefines t inFlight →
    c ∈ inFlight →
    (∀ d ∈ inFlight, c ≤ d) →
    Dxmt9Rings.UploadRing.TrackerRefines
      (Dxmt9Rings.UploadRing.completeDeferred t c) (inFlight.filter (· != c)) :=
  Dxmt9Rings.UploadRing.trackerRefines_preserved_deferred

example : ∀ {t : Dxmt9Rings.UploadRing.TrackerState} {c : Nat},
    t.maxCompletedDeferred < t.maxNotedDeferred →
    (Dxmt9Rings.UploadRing.completeNonDeferred t c).publishedCursor = t.publishedCursor :=
  Dxmt9Rings.UploadRing.tracker_no_advance_past_deferred

example : ∀ {t : Dxmt9Rings.UploadRing.TrackerState} {c : Nat},
    max t.maxCompletedDeferred c ≥ t.maxNotedDeferred →
    (Dxmt9Rings.UploadRing.completeDeferred t c).publishedCursor ≥
      max c t.pendingNonDeferred :=
  Dxmt9Rings.UploadRing.tracker_catchup_when_drained

example : ∀ {write completed cap sz cursor phys next : Nat},
    Dxmt9Rings.UploadRing.tryReserveMonotonic write completed cap sz =
      (true, cursor, phys, next) →
    cap > 0 ∧ sz > 0 ∧ sz ≤ cap ∧ write ≤ cursor ∧ completed ≤ write ∧
    next = cursor + sz ∧ next - completed ≤ cap :=
  Dxmt9Rings.UploadRing.tryReserveMonotonic_sound

-- R-VERIF-10.5: UMA Constant & UP Ring
example : ∀ {a a' : Dxmt9Rings.UmaConstRing.Allocator}
    {alignedBytes gpuCompleted : Nat} {r : Dxmt9Rings.UmaConstRing.AllocResult},
    a.writeCursor % Dxmt9Rings.UmaConstRing.kAlign = 0 →
    Dxmt9Rings.UmaConstRing.tryAllocate a alignedBytes gpuCompleted = (a', r) →
    r.ok = true →
    a.capacity > 0 ∧
    r.cursor % Dxmt9Rings.UmaConstRing.kAlign = 0 ∧
    a'.writeCursor % Dxmt9Rings.UmaConstRing.kAlign = 0 ∧
    r.physOffset = r.cursor % a.capacity ∧
    r.physOffset + alignedBytes ≤ a.capacity ∧
    r.cursor + alignedBytes = a'.writeCursor ∧
    a'.writeCursor - gpuCompleted ≤ a.capacity :=
  Dxmt9Rings.UmaConstRing.umaAlloc_aligned_waterline_safe

example : ∀ {vb ib : Nat}, vb > 0 →
    let l := Dxmt9Rings.UmaConstRing.umaUpLayout vb ib
    vb ≤ l.indexOffset ∧ l.indexOffset % 16 = 0 ∧
    l.indexOffset + ib ≤ l.span ∧ l.span % Dxmt9Rings.UmaConstRing.kAlign = 0 ∧ l.span > 0 :=
  Dxmt9Rings.UmaConstRing.umaUpLayout_aligned

example : ∀ {l : Dxmt9Rings.UmaConstRing.UmaUpLayout} {cursor cap completed published : Nat},
    Dxmt9Rings.UmaConstRing.umaUpLive l cursor cap completed published = true →
    cursor % Dxmt9Rings.UmaConstRing.kAlign = 0 ∧
    cursor % cap + l.span ≤ cap ∧
    completed ≤ cursor ∧
    cursor + l.span ≤ published ∧
    published - completed ≤ cap :=
  Dxmt9Rings.UmaConstRing.umaUpLive_sound

example : ∀ {r : Nat}, r < 256 →
    let b := Dxmt9Rings.UmaConstRing.bankForReg 0 r
    b < Dxmt9Rings.UmaConstRing.kVsBankCount ∧
    Dxmt9Rings.UmaConstRing.bankStartReg 0 b ≤ r ∧
    r < Dxmt9Rings.UmaConstRing.bankStartReg 0 b + Dxmt9Rings.UmaConstRing.bankRegCount 0 b :=
  Dxmt9Rings.UmaConstRing.vs_bank_partition_complete

example : ∀ {r : Nat}, r < 224 →
    let b := Dxmt9Rings.UmaConstRing.bankForReg 1 r
    b < Dxmt9Rings.UmaConstRing.kPsBankCount ∧
    Dxmt9Rings.UmaConstRing.bankStartReg 1 b ≤ r ∧
    r < Dxmt9Rings.UmaConstRing.bankStartReg 1 b + Dxmt9Rings.UmaConstRing.bankRegCount 1 b :=
  Dxmt9Rings.UmaConstRing.ps_bank_partition_complete

example : ∀ {b1 b2 : Nat},
    b1 < Dxmt9Rings.UmaConstRing.kVsBankCount →
    b2 < Dxmt9Rings.UmaConstRing.kVsBankCount →
    b1 < b2 →
    Dxmt9Rings.UmaConstRing.bankStartReg 0 b1 + Dxmt9Rings.UmaConstRing.bankRegCount 0 b1 ≤
      Dxmt9Rings.UmaConstRing.bankStartReg 0 b2 :=
  Dxmt9Rings.UmaConstRing.vs_banks_pairwise_disjoint

example : ∀ {b1 b2 : Nat},
    b1 < Dxmt9Rings.UmaConstRing.kPsBankCount →
    b2 < Dxmt9Rings.UmaConstRing.kPsBankCount →
    b1 < b2 →
    Dxmt9Rings.UmaConstRing.bankStartReg 1 b1 + Dxmt9Rings.UmaConstRing.bankRegCount 1 b1 ≤
      Dxmt9Rings.UmaConstRing.bankStartReg 1 b2 :=
  Dxmt9Rings.UmaConstRing.ps_banks_pairwise_disjoint

example : ∀ (l : Dxmt9Rings.UmaConstRing.UmaUpLayout) (cursor cap : Nat),
    cursor + l.span ≤ Dxmt9Rings.UmaConstRing.u64Max →
    Dxmt9Rings.UmaConstRing.umaUpFitsFlat l.span cursor cap =
      Dxmt9Rings.UmaConstRing.umaUpFits l cursor cap :=
  Dxmt9Rings.UmaConstRing.umaUpFitsFlat_eq_umaUpFits

example : ∀ (l : Dxmt9Rings.UmaConstRing.UmaUpLayout) (cursor cap completed published : Nat),
    cursor + l.span ≤ Dxmt9Rings.UmaConstRing.u64Max →
    Dxmt9Rings.UmaConstRing.umaUpLiveFlat l.span cursor cap completed published =
      Dxmt9Rings.UmaConstRing.umaUpLive l cursor cap completed published :=
  Dxmt9Rings.UmaConstRing.umaUpLiveFlat_eq_umaUpLive

-- R-VERIF-10.6: Metal Backend Shared Bump Ring Policy
example : ∀ {value align r : Nat},
    Dxmt9Rings.BumpRingPolicy.alignUpPow2Checked value align = some r → value ≤ r :=
  Dxmt9Rings.BumpRingPolicy.alignUpPow2Checked_ge

example : ∀ {value align r : Nat},
    Dxmt9Rings.BumpRingPolicy.alignUpPow2Checked value align = some r → align ∣ r :=
  Dxmt9Rings.BumpRingPolicy.alignUpPow2Checked_dvd

example : ∀ {value align r x : Nat},
    Dxmt9Rings.BumpRingPolicy.alignUpPow2Checked value align = some r →
    value ≤ x → align ∣ x → r ≤ x :=
  Dxmt9Rings.BumpRingPolicy.alignUpPow2Checked_min

example : ∀ {startOffset capacity align payloadBytes requiredTail off : Nat}
    {spans : List Dxmt9Rings.BumpRingPolicy.BumpRingSpan},
    Dxmt9Rings.BumpRingPolicy.findFreeAlignedOffset startOffset capacity align
      payloadBytes requiredTail spans = some off →
    startOffset ≤ off ∧ align ∣ off ∧ off + requiredTail ≤ capacity ∧
      ∀ sp ∈ spans, Dxmt9Rings.BumpRingPolicy.spanOverlaps off payloadBytes sp = false :=
  Dxmt9Rings.BumpRingPolicy.findFreeAlignedOffset_sound

example : ∀ {startOffset capacity align payloadBytes requiredTail off x : Nat}
    {spans : List Dxmt9Rings.BumpRingPolicy.BumpRingSpan},
    Dxmt9Rings.BumpRingPolicy.findFreeAlignedOffset startOffset capacity align
      payloadBytes requiredTail spans = some off →
    startOffset ≤ x → align ∣ x →
    (∀ sp ∈ spans, Dxmt9Rings.BumpRingPolicy.spanOverlaps x payloadBytes sp = false) →
    off ≤ x :=
  Dxmt9Rings.BumpRingPolicy.findFreeAlignedOffset_minimal

example : ∀ {startOffset capacity align payloadBytes requiredTail x : Nat}
    {spans : List Dxmt9Rings.BumpRingPolicy.BumpRingSpan},
    capacity > 0 → payloadBytes > 0 → payloadBytes ≤ requiredTail →
    Dxmt9Rings.BumpRingPolicy.isPow2 align = true →
    x + requiredTail ≤ capacity →
    x + (align - 1) ≤ Dxmt9Rings.BumpRingPolicy.u64Max →
    startOffset ≤ x → align ∣ x →
    (∀ sp ∈ spans, Dxmt9Rings.BumpRingPolicy.spanOverlaps x payloadBytes sp = false) →
    ∃ off, Dxmt9Rings.BumpRingPolicy.findFreeAlignedOffset startOffset capacity align
      payloadBytes requiredTail spans = some off :=
  Dxmt9Rings.BumpRingPolicy.findFreeAlignedOffset_complete

example : ∀ (currentCapacity initialCapacity maxSegmentCapacity requiredTail : Nat),
    requiredTail ≤
      Dxmt9Rings.BumpRingPolicy.computeNextRingSegmentCapacity
        currentCapacity initialCapacity maxSegmentCapacity requiredTail :=
  Dxmt9Rings.BumpRingPolicy.computeNextRingSegmentCapacity_ge_tail

example : ∀ (currentCapacity initialCapacity maxSegmentCapacity requiredTail : Nat),
    requiredTail ≤ max initialCapacity maxSegmentCapacity →
    Dxmt9Rings.BumpRingPolicy.computeNextRingSegmentCapacity
      currentCapacity initialCapacity maxSegmentCapacity requiredTail ≤
      max initialCapacity maxSegmentCapacity :=
  Dxmt9Rings.BumpRingPolicy.computeNextRingSegmentCapacity_le_cap

example : ∀ (currentCapacity initialCapacity maxSegmentCapacity requiredTail : Nat),
    requiredTail ≤ Dxmt9Rings.BumpRingPolicy.u64Max →
    Dxmt9Rings.BumpRingPolicy.computeNextRingSegmentCapacityFlat
      currentCapacity initialCapacity maxSegmentCapacity requiredTail =
      Dxmt9Rings.BumpRingPolicy.computeNextRingSegmentCapacity
        currentCapacity initialCapacity maxSegmentCapacity requiredTail :=
  Dxmt9Rings.BumpRingPolicy.computeNextRingSegmentCapacityFlat_eq

example : ∀ {spans : List Dxmt9Rings.BumpRingPolicy.BumpRingSpan} {capacity off bytes : Nat},
    spans.length ≤ Dxmt9Rings.BumpRingPolicy.kMaxReusedSpans →
    (Dxmt9Rings.BumpRingPolicy.noteReusedSlice spans capacity off bytes).length ≤
      Dxmt9Rings.BumpRingPolicy.kMaxReusedSpans :=
  Dxmt9Rings.BumpRingPolicy.noteReusedSlice_len_le

example : ∀ {spans : List Dxmt9Rings.BumpRingPolicy.BumpRingSpan} {capacity off bytes p : Nat},
    Dxmt9Rings.BumpRingPolicy.byteCovered p spans →
    Dxmt9Rings.BumpRingPolicy.byteCovered p
      (Dxmt9Rings.BumpRingPolicy.noteReusedSlice spans capacity off bytes) :=
  Dxmt9Rings.BumpRingPolicy.noteReusedSlice_preserves_old

example : ∀ {spans : List Dxmt9Rings.BumpRingPolicy.BumpRingSpan} {capacity off bytes p : Nat},
    bytes > 0 → capacity > 0 →
    (off ≤ p ∧ p < min (off + bytes) capacity) →
    Dxmt9Rings.BumpRingPolicy.byteCovered p
      (Dxmt9Rings.BumpRingPolicy.noteReusedSlice spans capacity off bytes) :=
  Dxmt9Rings.BumpRingPolicy.noteReusedSlice_covers_new

-- R-VERIF-10.7: Dynamic Buffer Rename & Packed Direct Ring (incl. Bounded-Loop Equivalences)
example : ∀ (slots : Array Dxmt9Rings.RenameRing.RenameSlotMeta)
    (activeIndex completedSeqId : Nat),
    let choice := Dxmt9Rings.RenameRing.selectDiscardRenameSlot slots activeIndex completedSeqId
    match choice.selection with
    | .activeIdle =>
      ∃ (hlt : choice.slotIndex < slots.size),
        choice.slotIndex = activeIndex ∧
        (slots[choice.slotIndex]'hlt).lastUsedSeqId ≤ completedSeqId ∧
        (slots[choice.slotIndex]'hlt).replayResident = false
    | .reusedIdle =>
      ∃ (hlt : choice.slotIndex < slots.size),
        choice.slotIndex ≠ activeIndex ∧
        (slots[choice.slotIndex]'hlt).lastUsedSeqId ≤ completedSeqId ∧
        (slots[choice.slotIndex]'hlt).replayResident = false
    | .fresh =>
      choice.slotIndex = slots.size ∧
      ∀ (j : Nat) (hj : j < slots.size),
        (slots[j]'hj).lastUsedSeqId > completedSeqId ∨ (slots[j]'hj).replayResident = true :=
  Dxmt9Rings.RenameRing.selectDiscardRenameSlot_safe

example : ∀ (slots : Array Dxmt9Rings.RenameRing.RenameSlotMeta)
    (activeIndex completedSeqId : Nat),
    Dxmt9Rings.RenameRing.selectDiscardRenameSlotBounded slots activeIndex completedSeqId =
    Dxmt9Rings.RenameRing.selectDiscardRenameSlot slots activeIndex completedSeqId :=
  Dxmt9Rings.RenameRing.selectDiscardRenameSlotBounded_eq

example : ∀ (size aligned available cap : Nat),
    Dxmt9Rings.RenameRing.planDirectRingBounded size aligned available cap =
    Dxmt9Rings.RenameRing.planDirectRingLoop size aligned available cap :=
  Dxmt9Rings.RenameRing.planDirectRingBounded_eq_loop

example : ∀ (size available : Nat),
    Dxmt9Rings.RenameRing.planDirectRingExtracted size available =
    Dxmt9Rings.RenameRing.planDirectRing size available :=
  Dxmt9Rings.RenameRing.planDirectRingExtracted_eq

example : ∀ (size usedBytes budgetBytes : Nat),
    Dxmt9Rings.RenameRing.planDirectRingWithBudgetExtracted size usedBytes budgetBytes =
    Dxmt9Rings.RenameRing.planDirectRingWithBudget size usedBytes budgetBytes :=
  Dxmt9Rings.RenameRing.planDirectRingWithBudgetExtracted_eq

example : ∀ {descSize requestedSlabs : Nat},
    (Dxmt9Rings.RenameRing.computePackedDirectRingLayout descSize requestedSlabs).packed = true →
    let l := Dxmt9Rings.RenameRing.computePackedDirectRingLayout descSize requestedSlabs
    0 < descSize ∧ descSize ≤ l.subStride ∧
    Dxmt9Rings.RenameRing.kPackedDirectRingSubAlign ∣ l.subStride ∧
    Dxmt9Rings.RenameRing.kPackedDirectRingPageBytes ∣ l.totalBackingBytes ∧
    l.subStride * requestedSlabs ≤ l.totalBackingBytes ∧
    ∀ i j, i < j → j < requestedSlabs → i * l.subStride + descSize ≤ j * l.subStride :=
  Dxmt9Rings.RenameRing.computePackedDirectRingLayout_valid

example : ∀ (size available : Nat),
    let p := Dxmt9Rings.RenameRing.planDirectRing size available
    p.vaBytes ≤ available ∧
    (p.slabs = 0 ∨ (2 ≤ p.slabs ∧ p.slabs ≤ Dxmt9Rings.RenameRing.kDirectRingMaxSlabs)) :=
  Dxmt9Rings.RenameRing.planDirectRing_valid

example : ∀ (size usedBytes budgetBytes : Nat),
    let p := Dxmt9Rings.RenameRing.planDirectRingWithBudget size usedBytes budgetBytes
    let avail := if usedBytes ≤ budgetBytes then budgetBytes - usedBytes else 0
    p.vaBytes ≤ avail ∧
    (p.slabs = 0 ∨
      (2 ≤ p.slabs ∧
       p.slabs ≤ min (Dxmt9Rings.RenameRing.preferredDirectRingSlabs size)
         (Dxmt9Rings.RenameRing.directRingBudgetSlabCapForSize size usedBytes budgetBytes))) :=
  Dxmt9Rings.RenameRing.planDirectRingWithBudget_valid

example : ∀ (size usedBytes budgetBytes : Nat),
    (Dxmt9Rings.RenameRing.planDirectRingWithBudget size usedBytes budgetBytes).slabs > 0 →
    usedBytes +
      (Dxmt9Rings.RenameRing.planDirectRingWithBudget size usedBytes budgetBytes).vaBytes ≤
      budgetBytes :=
  Dxmt9Rings.RenameRing.planDirectRingWithBudget_preserves_budget

example : ∀ (slots : Array Dxmt9Rings.RenameRing.RenameSlotMeta)
    (activeIndex directRingSlabCount completedSeqId minKeep ttlSeqs : Nat),
    let k := Dxmt9Rings.RenameRing.computeRenameRingTrimCount slots activeIndex
      directRingSlabCount completedSeqId minKeep ttlSeqs
    (k = 0 ∨ (directRingSlabCount = 0 ∧ minKeep + k ≤ slots.size)) ∧
    ∀ j (hj : j < slots.size), slots.size - k ≤ j →
      j ≠ activeIndex ∧ (slots[j]'hj).replayResident = false ∧
      (slots[j]'hj).lastUsedSeqId ≤ completedSeqId ∧
      completedSeqId - (slots[j]'hj).lastUsedSeqId ≥ ttlSeqs :=
  Dxmt9Rings.RenameRing.computeRenameRingTrimCount_safe

example : ∀ (slots : Array Dxmt9Rings.RenameRing.RenameSlotMeta)
    (activeIndex directRingSlabCount completedSeqId minKeep ttlSeqs : Nat),
    Dxmt9Rings.RenameRing.computeRenameRingTrimCountBounded slots activeIndex
      directRingSlabCount completedSeqId minKeep ttlSeqs =
    Dxmt9Rings.RenameRing.computeRenameRingTrimCount slots activeIndex
      directRingSlabCount completedSeqId minKeep ttlSeqs :=
  Dxmt9Rings.RenameRing.computeRenameRingTrimCountBounded_eq

example : ∀ (activeIdx slotIdx : Nat) (direct : Bool) (lastUse completed : Nat),
    Dxmt9Rings.RenameRing.isDirectRingRetiredSlab activeIdx slotIdx direct
      lastUse completed = true →
    lastUse ≤ completed ∧ (direct = true → slotIdx ≠ activeIdx) :=
  Dxmt9Rings.RenameRing.isDirectRingRetiredSlab_safe

example : ∀ (bufferSize lockSize : Nat) (readOnly activeBusy : Bool)
    (pendingPatchCount pendingPatchBytes : Nat) (lockOverlapsPending : Bool),
    Dxmt9Rings.RenameRing.planManagedUmaLockActionCode bufferSize lockSize readOnly activeBusy
      pendingPatchCount pendingPatchBytes lockOverlapsPending =
    (Dxmt9Rings.RenameRing.planManagedUmaLockAction bufferSize lockSize readOnly activeBusy
      pendingPatchCount pendingPatchBytes lockOverlapsPending).toNat :=
  Dxmt9Rings.RenameRing.planManagedUmaLockActionCode_eq

example : ∀ (bufferSize lockSize : Nat) (activeBusy : Bool)
    (pendingPatchCount pendingPatchBytes : Nat) (lockOverlapsPending : Bool),
    Dxmt9Rings.RenameRing.planManagedUmaLockAction bufferSize lockSize false activeBusy
      pendingPatchCount pendingPatchBytes lockOverlapsPending = .directMap →
    pendingPatchCount = 0 :=
  Dxmt9Rings.RenameRing.planManagedUmaLockAction_writable_directMap_requires_no_pending

example : ∀ (bufferSize lockSize : Nat) (readOnly activeBusy : Bool)
    (pendingPatchCount pendingPatchBytes : Nat) (lockOverlapsPending : Bool),
    Dxmt9Rings.RenameRing.planManagedUmaLockAction bufferSize lockSize readOnly activeBusy
      pendingPatchCount pendingPatchBytes lockOverlapsPending = .partialPatch →
    readOnly = false ∧
    Dxmt9Rings.RenameRing.shouldUseManagedPartialGpuPatch bufferSize lockSize
      (activeBusy || decide (pendingPatchCount > 0)) = true ∧
    pendingPatchCount < Dxmt9Rings.RenameRing.kManagedPartialPatchOverlayMaxEntries ∧
    lockSize ≤ Dxmt9Rings.RenameRing.kManagedPartialPatchOverlayMaxBytes ∧
    pendingPatchBytes + lockSize ≤ Dxmt9Rings.RenameRing.kManagedPartialPatchOverlayMaxBytes :=
  Dxmt9Rings.RenameRing.planManagedUmaLockAction_partialPatch_bounds
