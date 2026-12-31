import Dxmt9Formal

/-!
# Pinned Headline Theorem Signatures for `Dxmt9Formal` (`R-VERIF-17.4`)
-/

-- Tier 1b (R-VERIF-12): Pass Store Elision, TBDR Barriers & Coalesced Scheduling
example : ∀ {mip slice idx : Nat},
    Dxmt9Pass.subresourceBitIndex mip slice = some idx → idx < 64 :=
  Dxmt9Pass.subresourceBitIndex_lt_64

example : ∀ {m1 s1 m2 s2 i1 i2 : Nat},
    Dxmt9Pass.subresourceBitIndex m1 s1 = some i1 →
    Dxmt9Pass.subresourceBitIndex m2 s2 = some i2 →
    (m1 ≠ m2 ∨ s1 ≠ s2) → i1 ≠ i2 :=
  Dxmt9Pass.subresourceBitIndex_injective

example : ∀ {mip slice : Nat},
    Dxmt9Pass.subresourceBitIndex mip slice = none →
    Dxmt9Pass.subresourceMask mip slice = Dxmt9Pass.kAllSubresourcesMask :=
  Dxmt9Pass.subresourceMask_fail_closed

example : ∀ (m : Dxmt9Pass.BarrierMatrix) (c p1 p2 epoch : Nat),
    p1 ≠ p2 →
    (Dxmt9Pass.recordBarrier m c p1 epoch).waited c p2 = m.waited c p2 :=
  Dxmt9Pass.barrier_no_cross_producer_clobber

example : ∀ (m : Dxmt9Pass.BarrierMatrix) (c p c0 p0 epoch : Nat),
    m.waited c0 p0 ≤ (Dxmt9Pass.recordBarrier m c p epoch).waited c0 p0 :=
  Dxmt9Pass.barrier_monotone

example : ∀ (m : Dxmt9Pass.BarrierMatrix) (c p epoch : Nat),
    Dxmt9Pass.isSatisfied (Dxmt9Pass.recordBarrier m c p epoch) c p epoch = true :=
  Dxmt9Pass.barrier_satisfies_target

example : ∀ (hk : Dxmt9Pass.HazardKind),
    (hk = .raw ∨ hk = .waw) → Dxmt9Pass.needsDeviceVisibility hk = true :=
  Dxmt9Pass.raw_waw_require_device_visibility

example : ∀ (mem v : Nat) (st : Dxmt9Pass.StoreAction),
    Dxmt9Pass.evalPass mem
      { loadAct := .dontCare, readsBeforeWrite := false, writeVal := some v, storeAct := st } =
    Dxmt9Pass.evalPass mem
      { loadAct := .load, readsBeforeWrite := false, writeVal := some v, storeAct := st } :=
  Dxmt9Pass.dontCare_load_refines_load

example : ∀ (mem : Nat) (p1 : Dxmt9Pass.AbstractPass) (cv : Nat)
    (p2 : Dxmt9Pass.AbstractPass),
    p2.loadAct = .clear cv →
    p2.storeAct = .store →
    let (_, m1a) := Dxmt9Pass.evalPass mem { p1 with storeAct := .dontCare }
    let (_, m1b) := Dxmt9Pass.evalPass mem { p1 with storeAct := .store }
    Dxmt9Pass.evalPass m1a p2 = Dxmt9Pass.evalPass m1b p2 :=
  Dxmt9Pass.dontCare_store_refines_before_clear

example : ∀ (mem v2 : Nat) (p1 : Dxmt9Pass.AbstractPass),
    let p2 : Dxmt9Pass.AbstractPass :=
      { loadAct := .dontCare, readsBeforeWrite := false, writeVal := some v2, storeAct := .store }
    let (_, m1a) := Dxmt9Pass.evalPass mem { p1 with storeAct := .dontCare }
    let (_, m1b) := Dxmt9Pass.evalPass mem { p1 with storeAct := .store }
    Dxmt9Pass.evalPass m1a p2 = Dxmt9Pass.evalPass m1b p2 :=
  Dxmt9Pass.dontCare_store_refines_before_fullscreen_overwrite

example : ∀ (enable func fragA refA : Nat),
    Dxmt9Pass.alphaTestIsAlwaysPass enable func = true →
    (enable == 0 || Dxmt9Pass.evalD3dCmp func fragA refA) = true :=
  Dxmt9Pass.alphaTestIsAlwaysPass_sound

example : ∀ (enable frontFunc twoSided ccwFunc isBack refS bufS : Nat),
    Dxmt9Pass.stencilTestIsAlwaysPass enable frontFunc twoSided ccwFunc = true →
    let effFunc := if twoSided != 0 && isBack != 0 then ccwFunc else frontFunc
    (enable == 0 || Dxmt9Pass.evalD3dCmp effFunc refS bufS) = true :=
  Dxmt9Pass.stencilTestIsAlwaysPass_sound

example : ∀ (enable srcRgb dstRgb opRgb sepA srcA dstA opA sRgb dRgb sA dA : Nat),
    Dxmt9Pass.blendIsOpaqueOverwrite enable srcRgb dstRgb opRgb sepA srcA dstA opA = true →
    Dxmt9Pass.evalBlendChannel enable srcRgb dstRgb opRgb sRgb dRgb = sRgb ∧
    Dxmt9Pass.evalBlendChannel enable (if sepA != 0 then srcA else srcRgb)
      (if sepA != 0 then dstA else dstRgb) (if sepA != 0 then opA else opRgb) sA dA = sA :=
  Dxmt9Pass.blendIsOpaqueOverwrite_sound

example : ∀ (pref suff : List Nat),
    Dxmt9Pass.nonDecreasing (pref ++ suff) →
    ∀ p ∈ pref, ∀ s ∈ suff, p ≤ s :=
  Dxmt9Pass.inOrder_split_preserves_cursor_order

example : ∀ (hasUmaConst hasSharedUp hasUmaRing atomicSingleCb : Bool),
    Dxmt9Pass.allowIslandSchedule hasUmaConst hasSharedUp true hasUmaRing atomicSingleCb = false :=
  Dxmt9Pass.allowIslandSchedule_inOrderUpload_false

example : ∀ (hasUmaConst hasSharedUp hasInOrderUpload hasUmaRing : Bool),
    Dxmt9Pass.allowIslandSchedule hasUmaConst hasSharedUp hasInOrderUpload hasUmaRing false =
      Dxmt9Pass.allowIslandHoistEx hasUmaConst hasSharedUp hasInOrderUpload :=
  Dxmt9Pass.allowIslandSchedule_nonAtomic_eq_hoistEx

example : ∀ (hasUmaConst hasSharedUp hasInOrderUpload hasUmaRing atomicSingleCb : Bool),
    (hasUmaConst = true ∨ hasSharedUp = true) →
    Dxmt9Pass.allowIslandSchedule hasUmaConst hasSharedUp hasInOrderUpload hasUmaRing
      atomicSingleCb = true →
    hasUmaRing = true ∧ atomicSingleCb = true ∧ hasInOrderUpload = false :=
  Dxmt9Pass.allowIslandSchedule_uma_requires_ring_and_atomic

example : ∀ (orig reordered : List Nat),
    (∀ c, c ∈ reordered → c ∈ orig) →
    ∀ c ∈ reordered, c ≤ Dxmt9Pass.listMax orig :=
  Dxmt9Pass.atomic_single_cb_permutation_preserves_cursor_liveness

example : ∀ (prevValid curValid sameTargets sameSrgb origOrderIncreasing
    curHasClear hasSelfRawHazard curFeedsNextFusion : Bool),
    Dxmt9Pass.canCoalesceScheduledPair prevValid curValid sameTargets sameSrgb origOrderIncreasing
      curHasClear hasSelfRawHazard curFeedsNextFusion = true →
    prevValid = true ∧ curValid = true ∧ sameTargets = true ∧ sameSrgb = true ∧
    origOrderIncreasing = true ∧ curHasClear = false ∧ hasSelfRawHazard = false ∧
    curFeedsNextFusion = false :=
  Dxmt9Pass.canCoalesceScheduledPair_sound_preconditions

example : ∀ (groupValid : Bool) (tcd tdd tdfc : Nat) (tdfd topen : Bool),
    Dxmt9Pass.finalizeGroupStoreHints groupValid true tcd tdd tdfc tdfd topen =
      ⟨0, 0, 0, false, false⟩ :=
  Dxmt9Pass.finalizeGroupStoreHints_inverted_tail_zero

example : ∀ (groupValid hasInvertedTail : Bool) (tcd tdd tdfc : Nat) (tdfd topen : Bool),
    let h := Dxmt9Pass.finalizeGroupStoreHints groupValid hasInvertedTail
      tcd tdd tdfc tdfd topen
    h.colorDiscardMask ≤ 0xf ∧ h.dsDiscardMask ≤ 0x6 ∧ h.deferColorStoreMask ≤ 0xf :=
  Dxmt9Pass.finalizeGroupStoreHints_bounds

example : ∀ (mem : Nat) (p1 p2 : Dxmt9Pass.AbstractPass),
    p1.storeAct = .store →
    p2.loadAct = .load →
    p2.storeAct = .store →
    Dxmt9Pass.evalCoalescedPhysical mem p1 p2 p2.storeAct =
      Dxmt9Pass.evalTwoSerial mem p1 p2 :=
  Dxmt9Pass.coalesced_physical_pass_refines_serial

example : ∀ (mem : Dxmt9Pass.CellVal) (p1 : Dxmt9Pass.AbstractPass) (cv : Nat)
    (p2 : Dxmt9Pass.AbstractPass),
    p2.loadAct = .clear cv →
    let (_, m1a) := Dxmt9Pass.evalPassND mem { p1 with storeAct := .dontCare }
    let (_, m1b) := Dxmt9Pass.evalPassND mem { p1 with storeAct := .store }
    Dxmt9Pass.evalPassND m1a p2 = Dxmt9Pass.evalPassND m1b p2 :=
  Dxmt9Pass.dontCare_store_refines_before_clear_nd

example : ∀ (mem : Dxmt9Pass.CellVal) (p1 p2 : Dxmt9Pass.AbstractPass) (v : Nat),
    p2.loadAct = .dontCare →
    p2.readsBeforeWrite = false →
    p2.writeVal = some v →
    let (_, m1a) := Dxmt9Pass.evalPassND mem { p1 with storeAct := .dontCare }
    let (_, m1b) := Dxmt9Pass.evalPassND mem { p1 with storeAct := .store }
    Dxmt9Pass.evalPassND m1a p2 = Dxmt9Pass.evalPassND m1b p2 :=
  Dxmt9Pass.dontCare_store_refines_before_fullscreen_overwrite_nd

example : ∀ (mem : Dxmt9Pass.CellVal) (p1 p2 : Dxmt9Pass.AbstractPass),
    p1.storeAct = .store →
    p2.loadAct = .load →
    Dxmt9Pass.evalCoalescedPhysicalND mem p1 p2 p2.storeAct =
      Dxmt9Pass.evalTwoSerialND mem p1 p2 :=
  Dxmt9Pass.coalesced_physical_pass_refines_serial_nd

example :
    let p1 : Dxmt9Pass.AbstractPass :=
      { loadAct := .load, readsBeforeWrite := false, writeVal := some 1, storeAct := .dontCare }
    let p2 : Dxmt9Pass.AbstractPass :=
      { loadAct := .load, readsBeforeWrite := false, writeVal := some 7, storeAct := .store }
    Dxmt9Pass.evalCoalescedPhysicalND (.val 7) p1 p2 p1.storeAct ≠
      Dxmt9Pass.evalTwoSerialND (.val 7) p1 p2 :=
  Dxmt9Pass.buggy_coalesced_head_dontCare_corrupts_nd

example : ∀ (m : Dxmt9Pass.BarrierMatrix) (c p hazardEpoch : Nat),
    Dxmt9Pass.isSatisfiedScalar (m.waited c p) hazardEpoch =
      Dxmt9Pass.isSatisfied m c p hazardEpoch :=
  Dxmt9Pass.isSatisfiedScalar_eq

-- Tier 2a (R-VERIF-13): Resource Lifetime, Replay Waterline, Slot Table & Warm Pin
example : ∀ (current stamp : Nat),
    current ≤ Dxmt9Lifetime.markStampUpper current stamp ∧
    stamp ≤ Dxmt9Lifetime.markStampUpper current stamp :=
  Dxmt9Lifetime.markStampUpper_monotone

example : ∀ {destroyPending : Bool} {lastUsed completed : Nat},
    Dxmt9Lifetime.canReclaimRecord destroyPending lastUsed completed = true →
    destroyPending = true ∧ lastUsed ≤ completed :=
  Dxmt9Lifetime.canReclaimRecord_sound

example : ∀ {lastUsed completed : Nat} {replayResident : Bool},
    Dxmt9Lifetime.isResourceRetired lastUsed completed replayResident = true →
    lastUsed ≤ completed ∧ replayResident = false :=
  Dxmt9Lifetime.isResourceRetired_sound

example : ∀ {destroyPending : Bool} {lastUsed completed : Nat} {replayResident : Bool},
    Dxmt9Lifetime.canReclaimRetiredRecord destroyPending lastUsed completed replayResident = true →
    destroyPending = true ∧ lastUsed ≤ completed ∧ replayResident = false :=
  Dxmt9Lifetime.canReclaimRetiredRecord_sound

example : Dxmt9Lifetime.WaterlineInv {} :=
  Dxmt9Lifetime.waterline_init_inv

example : ∀ {s : Dxmt9Lifetime.WaterlineState},
    Dxmt9Lifetime.WaterlineInv s →
    Dxmt9Lifetime.WaterlineInv (Dxmt9Lifetime.beginToken s).1 :=
  Dxmt9Lifetime.waterline_beginToken_inv

example : ∀ {s : Dxmt9Lifetime.WaterlineState},
    Dxmt9Lifetime.WaterlineInv s →
    ∀ (tok : Nat), tok ≤ s.nextToken →
    Dxmt9Lifetime.WaterlineInv (Dxmt9Lifetime.endToken s tok) :=
  Dxmt9Lifetime.waterline_endToken_inv

example : ∀ {s : Dxmt9Lifetime.WaterlineState},
    Dxmt9Lifetime.WaterlineInv s →
    ∀ {tok : Nat}, 1 ≤ tok → s.retired tok = false →
    Dxmt9Lifetime.isResident s tok = true :=
  Dxmt9Lifetime.waterline_unretired_is_resident

example : ∀ {occ : Bool} {act lastUsed completed : Nat},
    Dxmt9Lifetime.canEvictWarmPin occ act lastUsed completed = true →
    occ = true ∧ act = 0 ∧ lastUsed ≤ completed :=
  Dxmt9Lifetime.warmPin_eviction_safe

example : ∀ (s : Dxmt9Lifetime.GenSlot),
    Dxmt9Lifetime.slotLookup (Dxmt9Lifetime.slotFree s) s.generation = false ∧
    ((Dxmt9Lifetime.slotFree s).retired = true ∨
      (Dxmt9Lifetime.slotFree s).generation > s.generation) :=
  Dxmt9Lifetime.slotFree_invalidates_old_gen

example : ∀ (n : Nat),
    0 < n → n ≤ Dxmt9Lifetime.kReadbackStagingMaxPooledBytes →
    let b := Dxmt9Lifetime.readbackStagingBucketBytes n
    n ≤ b ∧ Dxmt9Lifetime.kReadbackStagingMinSlotBytes ≤ b ∧
    b ≤ Dxmt9Lifetime.kReadbackStagingMaxPooledBytes ∧
    b ≤ max (2 * n) Dxmt9Lifetime.kReadbackStagingMinSlotBytes :=
  Dxmt9Lifetime.readbackStagingBucketBytes_sound

example : ∀ (a b : Nat),
    a ≤ b → b ≤ Dxmt9Lifetime.kReadbackStagingMaxPooledBytes →
    Dxmt9Lifetime.readbackStagingBucketBytes a ≤ Dxmt9Lifetime.readbackStagingBucketBytes b :=
  Dxmt9Lifetime.readbackStagingBucketBytes_monotone

example : ∀ {stateCode cap bucket lastUsed completed : Nat},
    Dxmt9Lifetime.readbackStagingSlotCanReuse stateCode cap bucket lastUsed completed = true →
    stateCode = 1 ∧ bucket > 0 ∧ cap ≥ bucket ∧ cap ≤ bucket * 2 ∧ lastUsed ≤ completed :=
  Dxmt9Lifetime.readbackStagingSlotCanReuse_sound

example : ∀ {submittedSeq : Nat} {gpuCompleted : Bool},
    submittedSeq > 0 → gpuCompleted = false →
    Dxmt9Lifetime.readbackStagingReleaseNextState submittedSeq gpuCompleted = 3 :=
  Dxmt9Lifetime.readbackStagingReleaseNextState_failClosed

example : ∀ {stateCode retireAfter completed : Nat},
    Dxmt9Lifetime.readbackStagingCanReclaimRetired stateCode retireAfter completed = true →
    stateCode = 3 ∧ retireAfter ≤ completed :=
  Dxmt9Lifetime.readbackStagingCanReclaimRetired_sound

example : ∀ {liveSlots totalBytes bucketBytes : Nat},
    Dxmt9Lifetime.readbackStagingFitsBudget liveSlots totalBytes bucketBytes = true →
    bucketBytes > 0 ∧ bucketBytes ≤ Dxmt9Lifetime.kReadbackStagingMaxPooledBytes ∧
    liveSlots < Dxmt9Lifetime.kReadbackStagingMaxSlots ∧
    totalBytes + bucketBytes ≤ Dxmt9Lifetime.kReadbackStagingMaxTotalBytes :=
  Dxmt9Lifetime.readbackStagingFitsBudget_bounds

-- Tier 2b (R-VERIF-14): Query Lifecycle, Replay Receipt & PE Stall Hints
example : ∀ (captured admitted replayed : Nat) (terminal : Bool),
    Dxmt9Query.classifyReplayReceipt captured admitted replayed terminal = .ready ↔
      terminal = false ∧ captured = admitted ∧ replayed = captured :=
  Dxmt9Query.classifyReplayReceipt_ready_iff

example : ∀ (captured admitted replayed : Nat),
    Dxmt9Query.classifyReplayReceipt captured admitted replayed true = .failed :=
  Dxmt9Query.classifyReplayReceipt_terminal_failed

example : ∀ {captured admitted replayed : Nat},
    captured < admitted → replayed ≤ admitted →
    Dxmt9Query.classifyReplayReceipt captured admitted replayed false = .superseded :=
  Dxmt9Query.classifyReplayReceipt_superseded_of_newer_issue

example : ∀ (xs ys : List Nat),
    Dxmt9Query.sumSamples (xs ++ ys) = Dxmt9Query.sumSamples xs + Dxmt9Query.sumSamples ys :=
  Dxmt9Query.sumSamples_append

example : ∀ (policyOrd stallMask : Nat) (latched epochChanged : Bool),
    let s : Dxmt9Query.PeQueryStallState :=
      { policy := Dxmt9Query.PeQueryStallPolicy.fromNat policyOrd,
        stallMask := stallMask, latched := latched }
    let mask0 := if epochChanged then 0 else stallMask
    let r := Dxmt9Query.peQueryStallOnEndDecision policyOrd stallMask latched epochChanged
      (Dxmt9Query.popcount32 mask0)
    Dxmt9Query.peQueryStallOnEnd s epochChanged =
      ({ s with stallMask := r.nextMask, latched := r.nextLatched }, r.hint) :=
  Dxmt9Query.peQueryStallOnEndDecision_eq

example : ∀ (policyOrd stallMask : Nat) (flush currentEnd : Bool),
    let s : Dxmt9Query.PeQueryStallState :=
      { policy := Dxmt9Query.PeQueryStallPolicy.fromNat policyOrd,
        stallMask := stallMask, latched := false }
    (Dxmt9Query.peQueryStallNotePending s flush currentEnd).stallMask =
      Dxmt9Query.peQueryStallNotePendingMask policyOrd stallMask flush currentEnd :=
  Dxmt9Query.peQueryStallNotePendingMask_eq

example : ∀ (s : Dxmt9Query.PeOcclusionHintBudgetState) (ownsEnd : Bool) (epoch : Nat),
    s.phase = .spent →
    Dxmt9Query.peOcclusionBudgetOnQualifiedEnd s ownsEnd epoch = (s, false) :=
  Dxmt9Query.peOcclusionBudget_spent_blocks_rearm

example : ∀ (s : Dxmt9Query.PeOcclusionHintBudgetState) (ownsEnd : Bool) (epoch : Nat),
    let r := Dxmt9Query.peOcclusionBudgetOnQualifiedEndStep s.phase s.epoch ownsEnd epoch
    Dxmt9Query.peOcclusionBudgetOnQualifiedEnd s ownsEnd epoch =
      ({ phase := r.nextPhase, epoch := r.nextEpoch }, r.result) :=
  Dxmt9Query.peOcclusionBudgetOnQualifiedEndStep_eq

example : ∀ (s : Dxmt9Query.PeOcclusionHintBudgetState) (live : Bool) (epoch : Nat),
    let r := Dxmt9Query.peOcclusionBudgetBeforeDrawStep s.phase s.epoch live epoch
    Dxmt9Query.peOcclusionBudgetBeforeDraw s live epoch =
      ({ phase := r.nextPhase, epoch := r.nextEpoch }, r.result) :=
  Dxmt9Query.peOcclusionBudgetBeforeDrawStep_eq

example : ∀ (isFlushPoll queryRefInPending pendingHasQueryIssue pendingHasPresentOrReadback
    occlusionGroupPending sharedRingActive ringHasFreeSlot ringFailStop : Bool)
    (pendingRecordCount : Nat),
    Dxmt9Query.peQueryShouldPrePublishPendingChunk isFlushPoll queryRefInPending
      pendingHasQueryIssue pendingHasPresentOrReadback occlusionGroupPending
      sharedRingActive ringHasFreeSlot ringFailStop pendingRecordCount = true →
    isFlushPoll = true ∧ ringHasFreeSlot = true ∧
    pendingRecordCount ≥ Dxmt9Query.kQueryPrePublishMinRecords :=
  Dxmt9Query.peQueryShouldPrePublishPendingChunk_requires_min_records_and_slot

example : ∀ (lastQueryPublishedSeq currentProducerSeq : Nat),
    Dxmt9Query.peQueryFlushTargetSeq lastQueryPublishedSeq currentProducerSeq ≤
      currentProducerSeq :=
  Dxmt9Query.peQueryFlushTargetSeq_le_producer

example : ∀ (isTail hasPresent stagedPresentPending renderPassOpen activeCbHasEncodedWork
    hasPendingCommitBatch hasDeferredResources hasPendingInitializerUploads
    hasInFlightOrphanBlit hasPendingRingSpans : Bool),
    Dxmt9Query.canElideZeroWorkTailCb isTail hasPresent stagedPresentPending renderPassOpen
      activeCbHasEncodedWork hasPendingCommitBatch hasDeferredResources
      hasPendingInitializerUploads hasInFlightOrphanBlit hasPendingRingSpans = true →
    isTail = true ∧ hasPresent = false ∧ stagedPresentPending = false ∧
    renderPassOpen = false ∧ activeCbHasEncodedWork = false :=
  Dxmt9Query.canElideZeroWorkTailCb_requires_tail_no_present_no_work

example : ∀ (completedSeq depSeq targetSeq : Nat),
    let r := Dxmt9Query.resolveZeroWorkWaterlineStep completedSeq depSeq targetSeq true
    r.canAdvanceNow = false ∧ r.nextCompletedSeq = completedSeq :=
  Dxmt9Query.resolveZeroWorkWaterlineStep_terminal_never_advances

example : ∀ (completedSeq depSeq targetSeq : Nat) (terminalFailed : Bool),
    completedSeq < depSeq →
    let r := Dxmt9Query.resolveZeroWorkWaterlineStep completedSeq depSeq targetSeq terminalFailed
    r.canAdvanceNow = false ∧ r.nextCompletedSeq = completedSeq :=
  Dxmt9Query.resolveZeroWorkWaterlineStep_never_advances_before_dep

example : ∀ (completedSeq depSeq targetSeq : Nat) (terminalFailed : Bool),
    (Dxmt9Query.resolveZeroWorkWaterlineStep completedSeq depSeq targetSeq
      terminalFailed).nextCompletedSeq ≥ completedSeq :=
  Dxmt9Query.resolveZeroWorkWaterlineStep_monotone

-- Tier 2c (R-VERIF-15): PE↔Unix V2 Chunk Validator Geometry
example : ∀ {blobSize : Nat} {h : Dxmt9Wire.ChunkHeader},
    Dxmt9Wire.validateChunkGeometry blobSize h = true →
    Dxmt9Wire.kHeaderBytes ≤ h.recordTableOffset ∧
    h.recordTableOffset + h.recordCount * Dxmt9Wire.kRecordStride ≤ h.handleTableOffset ∧
    h.handleTableOffset + h.handleCount * Dxmt9Wire.kHandleStride ≤ h.payloadArenaOffset ∧
    h.payloadArenaOffset + h.payloadArenaBytes ≤ blobSize ∧
    ∀ i, i < h.recordCount →
      h.recordTableOffset + (i + 1) * Dxmt9Wire.kRecordStride ≤ h.handleTableOffset ∧
      h.recordTableOffset + (i + 1) * Dxmt9Wire.kRecordStride ≤ blobSize :=
  Dxmt9Wire.validateChunkGeometry_sound

example : ∀ {blobSize : Nat} {h : Dxmt9Wire.ChunkHeader} {r : Dxmt9Wire.RecordSlice},
    Dxmt9Wire.validateChunkGeometry blobSize h = true →
    Dxmt9Wire.validateRecordSlice h r = true →
    h.payloadArenaOffset + r.payloadOffset + r.payloadSize ≤ blobSize ∧
    ∀ k, k < r.handleCount →
      h.handleTableOffset + (r.firstHandle + k + 1) * Dxmt9Wire.kHandleStride ≤
        h.payloadArenaOffset ∧
      h.handleTableOffset + (r.firstHandle + k + 1) * Dxmt9Wire.kHandleStride ≤ blobSize :=
  Dxmt9Wire.validateRecordSlice_in_bounds

example : ∀ {blobSize : Nat} {h : Dxmt9Wire.ChunkHeader} {r : Dxmt9Wire.RecordSlice}
    {secTableOff secCount secPayOff : Nat} {sec : Dxmt9Wire.SectionDesc},
    Dxmt9Wire.validateChunkGeometry blobSize h = true →
    Dxmt9Wire.validateRecordSlice h r = true →
    Dxmt9Wire.validateSectionSlice r.payloadSize secTableOff secCount secPayOff sec = true →
    secTableOff + secCount * Dxmt9Wire.kSectionDescBytes ≤ sec.payloadOffset ∧
    h.payloadArenaOffset + r.payloadOffset + sec.payloadOffset + sec.byteSize ≤ blobSize :=
  Dxmt9Wire.validateSectionSlice_in_bounds

example : ∀ {blobSize : Nat} {h : Dxmt9Wire.ChunkHeader},
    Dxmt9Wire.validatePayloadFirstGeometry blobSize h = true →
    Dxmt9Wire.kHeaderBytes ≤ h.payloadArenaOffset ∧
    h.payloadArenaOffset % 8 = 0 ∧
    h.payloadArenaOffset + h.payloadArenaBytes ≤ h.recordTableOffset ∧
    h.recordTableOffset % 8 = 0 ∧
    h.recordTableOffset + h.recordCount * Dxmt9Wire.kRecordStride ≤ h.handleTableOffset ∧
    h.handleTableOffset % 8 = 0 ∧
    h.handleTableOffset + h.handleCount * Dxmt9Wire.kHandleStride = blobSize :=
  Dxmt9Wire.validatePayloadFirstGeometry_sound

example : ∀ {blobSize : Nat} {h : Dxmt9Wire.ChunkHeader} {r : Dxmt9Wire.RecordSlice},
    Dxmt9Wire.validatePayloadFirstGeometry blobSize h = true →
    Dxmt9Wire.validateRecordSlice h r = true →
    h.payloadArenaOffset + r.payloadOffset + r.payloadSize ≤ h.recordTableOffset ∧
    h.payloadArenaOffset + r.payloadOffset + r.payloadSize ≤ blobSize ∧
    ∀ k, k < r.handleCount →
      h.handleTableOffset + (r.firstHandle + k + 1) * Dxmt9Wire.kHandleStride ≤ blobSize :=
  Dxmt9Wire.validateRecordSlice_in_bounds_payloadFirst

example : ∀ {recordPayloadSize sectionTableOffset sectionCount sectionPayloadOffset : Nat}
    {sec : Dxmt9Wire.SectionDesc},
    sectionCount ≤ Dxmt9Wire.kMaxSections →
    Dxmt9Wire.validateSectionSliceWithHeader recordPayloadSize sectionTableOffset
      sectionCount sectionPayloadOffset 0 sec =
    Dxmt9Wire.validateSectionSlice recordPayloadSize sectionTableOffset
      sectionCount sectionPayloadOffset sec :=
  Dxmt9Wire.validateSectionSliceWithHeader_zero_eq

example : ∀ {blobSize : Nat} {h : Dxmt9Wire.ChunkHeader} {r : Dxmt9Wire.RecordSlice}
    {secTableOff secCount secPayOff extraHdr : Nat} {sec : Dxmt9Wire.SectionDesc},
    Dxmt9Wire.validateChunkGeometry blobSize h = true →
    Dxmt9Wire.validateRecordSlice h r = true →
    Dxmt9Wire.validateSectionSliceWithHeader r.payloadSize secTableOff secCount secPayOff
      extraHdr sec = true →
    secTableOff + secCount * Dxmt9Wire.kSectionDescBytes ≤ sec.payloadOffset ∧
    h.payloadArenaOffset + r.payloadOffset + sec.payloadOffset + sec.byteSize ≤ blobSize :=
  Dxmt9Wire.validateSectionSliceWithHeader_in_bounds

example : ∀ {blobSize : Nat} {h : Dxmt9Wire.ChunkHeader} {r : Dxmt9Wire.RecordSlice}
    {secTableOff secCount secPayOff extraHdr : Nat} {sec : Dxmt9Wire.SectionDesc},
    Dxmt9Wire.validatePayloadFirstGeometry blobSize h = true →
    Dxmt9Wire.validateRecordSlice h r = true →
    Dxmt9Wire.validateSectionSliceWithHeader r.payloadSize secTableOff secCount secPayOff
      extraHdr sec = true →
    secTableOff + secCount * Dxmt9Wire.kSectionDescBytes ≤ sec.payloadOffset ∧
    h.payloadArenaOffset + r.payloadOffset + sec.payloadOffset + sec.byteSize ≤
      h.recordTableOffset ∧
    h.payloadArenaOffset + r.payloadOffset + sec.payloadOffset + sec.byteSize ≤ blobSize :=
  Dxmt9Wire.validateSectionSliceWithHeader_in_bounds_payloadFirst

example : ∀ (payloadArenaBytes handleCount payloadOffset payloadSize
    firstHandle handleCountRec : UInt64),
    Dxmt9Wire.validateRecordSliceU64 payloadArenaBytes handleCount payloadOffset payloadSize
      firstHandle handleCountRec =
    Dxmt9Wire.validateRecordSlice
      { version := Dxmt9Wire.kChunkVersion, headerBytes := Dxmt9Wire.kHeaderBytes,
        recordStride := Dxmt9Wire.kRecordStride, handleStride := Dxmt9Wire.kHandleStride,
        recordTableOffset := 0, recordCount := 0,
        handleTableOffset := 0, handleCount := handleCount.toNat,
        payloadArenaOffset := 0, payloadArenaBytes := payloadArenaBytes.toNat }
      { payloadOffset := payloadOffset.toNat, payloadSize := payloadSize.toNat,
        firstHandle := firstHandle.toNat, handleCount := handleCountRec.toNat } :=
  Dxmt9Wire.validateRecordSliceU64_eq

example : ∀ (recordPayloadSize sectionTableOffset sectionCount sectionPayloadOffset
    elementSize count payloadOffset byteSize extraHeaderBytes : UInt64),
    elementSize.toNat ≤ 0xFFFFFFFF →
    count.toNat ≤ 0xFFFFFFFF →
    extraHeaderBytes.toNat ≤ 0xFFFFFFFF →
    Dxmt9Wire.validateSectionSliceU64 recordPayloadSize sectionTableOffset sectionCount
      sectionPayloadOffset elementSize count payloadOffset byteSize extraHeaderBytes =
    Dxmt9Wire.validateSectionSliceWithHeader recordPayloadSize.toNat sectionTableOffset.toNat
      sectionCount.toNat sectionPayloadOffset.toNat extraHeaderBytes.toNat
      { elementSize := elementSize.toNat, count := count.toNat,
        payloadOffset := payloadOffset.toNat, byteSize := byteSize.toNat } :=
  Dxmt9Wire.validateSectionSliceU64_eq

-- Tier 3 (R-VERIF-16): Shader Cache Axes, Direct Constant Banks & Backend/FFP Gating
example : ∀ (ctx : Dxmt9ShaderPolicy.AirSamplerContext) (sampled declared : Nat)
    (ps1 : Bool) (i : Nat),
    i < 16 →
    let ax := Dxmt9ShaderPolicy.makeAirSamplerCacheAxes ctx sampled declared ps1
    (ax.halfSampleSafeMask &&& ax.sampledDepthTextureMask).testBit i = false ∧
    (ax.halfSampleSafeMask &&& ax.shadowCompareMask).testBit i = false ∧
    (ax.halfSampleSafeMask &&& ax.fetch4SamplerMask).testBit i = false ∧
    (ax.halfSampleSafeMask.testBit i = true → ax.declaredSamplers.testBit i = true) :=
  Dxmt9ShaderPolicy.airCacheAxes_halfSampleSafe_disjoint

example : ∀ (ctx : Dxmt9ShaderPolicy.AirSamplerContext) (sampled declared s : Nat) (ps1 : Bool),
    (ps1 = false ∨ s ≥ 16 ∨ (((declared &&& Dxmt9ShaderPolicy.u16Mask) >>> s) &&& 1) = 0) →
    (Dxmt9ShaderPolicy.makeAirSamplerCacheAxes ctx sampled declared ps1).legacyTextureTypes s = 0 :=
  Dxmt9ShaderPolicy.airCacheAxes_legacyTypes_gated

example : ∀ {r : Nat}, r < 256 →
    let b := Dxmt9ShaderPolicy.vsDirectBankForReg r
    let loc := Dxmt9ShaderPolicy.vsDirectBankLocalOffset r
    b < Dxmt9ShaderPolicy.kVsDirectBankCount ∧
    loc < Dxmt9ShaderPolicy.vsDirectBankRegCount b ∧
    Dxmt9ShaderPolicy.vsDirectBankStartReg b + loc = r :=
  Dxmt9ShaderPolicy.vsDirectBank_bijection

example : ∀ b1 < 11, ∀ b2 < 11, b1 ≠ b2 →
    Dxmt9ShaderPolicy.vsDirectBankMetalSlot b1 ≠ Dxmt9ShaderPolicy.vsDirectBankMetalSlot b2 :=
  Dxmt9ShaderPolicy.vsDirectBank_slots_pairwise_distinct

example : ∀ b < 11,
    Dxmt9ShaderPolicy.isFixedVertexSlot (Dxmt9ShaderPolicy.vsDirectBankMetalSlot b) = false :=
  Dxmt9ShaderPolicy.vsDirectBank_slots_disjoint_fixed

example : ∀ (usedMask staleMask uploadedBytes : Nat) (indexed everWritten sliceValid : Bool),
    (usedMask &&& 4294967295) ≠ 0 →
    ¬(indexed = true ∧ everWritten = false) →
    (staleMask &&& (usedMask &&& 4294967295)) ≠ 0 →
    (Dxmt9ShaderPolicy.decideVsBankUpload usedMask staleMask indexed everWritten sliceValid
      uploadedBytes).needUpload = true :=
  Dxmt9ShaderPolicy.decideVsBankUpload_never_skips_stale

example : ∀ (h1 h2 v1 v2 : Nat),
    Dxmt9ShaderPolicy.ShaderCacheKey.mk .msl h1 v1 ≠
      Dxmt9ShaderPolicy.ShaderCacheKey.mk .directAir h2 v2 :=
  Dxmt9ShaderPolicy.backend_key_isolates_msl_and_air

example : ∀ (psMajor : Nat), psMajor ≥ 3 →
    ∀ (fogEnable : Bool) (fogTable fogVertex : Nat),
    Dxmt9ShaderPolicy.effectiveFfpFogMode true psMajor fogEnable fogTable fogVertex = 0 :=
  Dxmt9ShaderPolicy.ps3_ffp_fog_always_off

-- Safe Reductions: TraceReduction, PassReduction, Shrinker & FiniteBounds
example : ∀ (cmds : List Dxmt9Reduction.TraceReduction.BindCmd)
    (sh : Dxmt9State.BindingShadow.Shadow) (hwR hwS : Dxmt9State.BindingShadow.HwState),
    Dxmt9State.BindingShadow.ShadowMatchesHw sh hwR →
    Dxmt9Reduction.TraceReduction.HwObsEq hwR hwS →
    Dxmt9Reduction.TraceReduction.DrawTracesObsEq
      (Dxmt9Reduction.TraceReduction.runReducedDraws sh hwR cmds)
      (Dxmt9Reduction.TraceReduction.runSerialDraws hwS cmds) :=
  Dxmt9Reduction.TraceReduction.shadow_trace_reduction_sound

example : ∀ (cmds : List Dxmt9Reduction.TraceReduction.BindCmd)
    (sh : Dxmt9State.BindingShadow.Shadow) (hw : Dxmt9State.BindingShadow.HwState),
    Dxmt9Reduction.TraceReduction.countReducedBinds sh hw cmds ≤
      Dxmt9Reduction.TraceReduction.countRawBinds cmds :=
  Dxmt9Reduction.TraceReduction.shadow_trace_reduction_non_expanding

example : ∀ (ws : List Dxmt9Reduction.TraceReduction.ConstWrite)
    (rf : Dxmt9Reduction.TraceReduction.RegFile) (r : Nat),
    Dxmt9Reduction.TraceReduction.evalConstWrites rf
      (Dxmt9Reduction.TraceReduction.coalesceConstWrites ws) r =
    Dxmt9Reduction.TraceReduction.evalConstWrites rf ws r :=
  Dxmt9Reduction.TraceReduction.coalesceConstWrites_sound

example : ∀ (ws : List Dxmt9Reduction.TraceReduction.ConstWrite),
    (Dxmt9Reduction.TraceReduction.coalesceConstWrites ws).length ≤ ws.length :=
  Dxmt9Reduction.TraceReduction.coalesceConstWrites_length_le

example : ∀ {cpu gpuPrev : Dxmt9Reduction.TraceReduction.RegFile}
    {usedMask stale : Nat → Bool} {trimLimit : Nat},
    (∀ r, usedMask r = true → r < trimLimit) →
    (∀ r, stale r = false → gpuPrev r = cpu r) →
    ∀ r, usedMask r = true →
      Dxmt9Reduction.TraceReduction.uploadTrimmedElided cpu gpuPrev stale trimLimit r = cpu r :=
  Dxmt9Reduction.TraceReduction.uploadTrimmedElided_preserves_used_reads

example : ∀ {undef : Nat} {liveOut : Nat → Bool}
    (ops : List Dxmt9Reduction.PassReduction.PassOp)
    (mem : Dxmt9Reduction.PassReduction.AttachMem) (a v1 v2 : Nat),
    Dxmt9Reduction.PassReduction.isDeadAfter a liveOut ops = true →
    ∀ x, liveOut x = true →
      Dxmt9Reduction.PassReduction.evalPlan undef
        (Dxmt9Reduction.PassReduction.writeAttach mem a v1) ops x =
      Dxmt9Reduction.PassReduction.evalPlan undef
        (Dxmt9Reduction.PassReduction.writeAttach mem a v2) ops x :=
  Dxmt9Reduction.PassReduction.isDeadAfter_sound

example : ∀ {undef : Nat} {liveOut : Nat → Bool}
    (p : Dxmt9Reduction.PassReduction.RenderPassOp)
    (rest : List Dxmt9Reduction.PassReduction.PassOp)
    (mem : Dxmt9Reduction.PassReduction.AttachMem),
    Dxmt9Reduction.PassReduction.isDeadAfter p.rt liveOut rest = true →
    ∀ x, liveOut x = true →
      Dxmt9Reduction.PassReduction.evalPlan undef mem
        (.render { p with store := .dontCare } :: rest) x =
      Dxmt9Reduction.PassReduction.evalPlan undef mem (.render p :: rest) x :=
  Dxmt9Reduction.PassReduction.storeElision_backward_dead_sound

example : ∀ {undef : Nat} (p : Dxmt9Reduction.PassReduction.RenderPassOp) (src dst : Nat),
    Dxmt9Reduction.PassReduction.canHoistBlitBeforePass p src dst = true →
    ∀ (mem : Dxmt9Reduction.PassReduction.AttachMem),
    Dxmt9Reduction.PassReduction.evalPlan undef mem [.blit src dst, .render p] =
    Dxmt9Reduction.PassReduction.evalPlan undef mem [.render p, .blit src dst] :=
  Dxmt9Reduction.PassReduction.independent_blit_hoist_sound

example : ∀ {undef : Nat} (rt v : Nat) (p : Dxmt9Reduction.PassReduction.RenderPassOp),
    Dxmt9Reduction.PassReduction.canFuseClearIntoPass rt p = true →
    ∀ (mem : Dxmt9Reduction.PassReduction.AttachMem),
    Dxmt9Reduction.PassReduction.evalPlan undef mem [.render { p with load := .clear v }] =
    Dxmt9Reduction.PassReduction.evalPlan undef mem [.fullClear rt v, .render p] :=
  Dxmt9Reduction.PassReduction.fuse_clear_into_pass_sound

example : ∀ (undef : Nat) (liveOut : Nat → Bool)
    (plan : List Dxmt9Reduction.PassReduction.PassOp)
    (mem : Dxmt9Reduction.PassReduction.AttachMem),
    ∀ x, liveOut x = true →
      Dxmt9Reduction.PassReduction.evalPlan undef mem
        (Dxmt9Reduction.PassReduction.reducePassPlan liveOut plan) x =
      Dxmt9Reduction.PassReduction.evalPlan undef mem plan x :=
  Dxmt9Reduction.PassReduction.reducePassPlan_sound

example : ∀ (liveOut : Nat → Bool) (plan : List Dxmt9Reduction.PassReduction.PassOp),
    (Dxmt9Reduction.PassReduction.reducePassPlan liveOut plan).length ≤ plan.length :=
  Dxmt9Reduction.PassReduction.reducePassPlan_length_le

example : ∀ (m : Dxmt9Pass.BarrierMatrix) (s : Dxmt9Reduction.PassReduction.HazardStep),
    let res := Dxmt9Reduction.PassReduction.stepBarrierElided m s
    Dxmt9Pass.isSatisfied res.1 s.consumer s.producer s.writeEpoch = true ∧
    (∀ c0 p0 e0, Dxmt9Pass.isSatisfied m c0 p0 e0 = true →
      Dxmt9Pass.isSatisfied res.1 c0 p0 e0 = true) :=
  Dxmt9Reduction.PassReduction.stepBarrierElided_covers_hazard

example : ∀ {S Op : Type} {stepOk : S → Op → Option S} {init : S}
    {fails : List Op → Bool} {t t' : List Op},
    Dxmt9Reduction.Shrinker.shrinkStep stepOk init fails t = some t' →
    t'.length < t.length ∧ Dxmt9Reduction.Shrinker.isValidTrace stepOk init t' = true ∧
    fails t' = true :=
  Dxmt9Reduction.Shrinker.shrinkStep_sound

example : ∀ {S Op : Type} (stepOk : S → Op → Option S) (init : S)
    (fails : List Op → Bool) (t : List Op),
    Dxmt9Reduction.Shrinker.isValidTrace stepOk init t = true →
    fails t = true →
    let tStar := Dxmt9Reduction.Shrinker.shrinkToFixpoint stepOk init fails t
    tStar.length ≤ t.length ∧ Dxmt9Reduction.Shrinker.isValidTrace stepOk init tStar = true ∧
    fails tStar = true :=
  Dxmt9Reduction.Shrinker.shrinkToFixpoint_preserves_witness

example : ∀ {S Op : Type} (stepOk : S → Op → Option S) (init : S)
    (fails : List Op → Bool) (t : List Op),
    let tStar := Dxmt9Reduction.Shrinker.shrinkToFixpoint stepOk init fails t
    ∀ i, i < tStar.length →
      Dxmt9Reduction.Shrinker.isWitness stepOk init fails
        (Dxmt9Reduction.Shrinker.deleteAt tStar i) = false :=
  Dxmt9Reduction.Shrinker.shrinkToFixpoint_one_minimal

example : ∀ {S Op : Type} (stepOk : S → Op → Option S) (init : S)
    (fails : List Op → Bool) (t : List Op),
    let tStar := Dxmt9Reduction.Shrinker.shrinkToFixpoint stepOk init fails t
    ∀ i, i + 1 < tStar.length →
      Dxmt9Reduction.Shrinker.isWitness stepOk init fails
        (Dxmt9Reduction.Shrinker.deleteChunk tStar i 2) = false :=
  Dxmt9Reduction.Shrinker.shrinkToFixpoint_pair_minimal

example : ∀ (cap : Nat) (hcap : 0 < cap) (head i j : Nat),
    head ≤ i → i < j → j < head + cap →
    (⟨i % cap, Nat.mod_lt i hcap⟩ : Fin cap) ≠ ⟨j % cap, Nat.mod_lt j hcap⟩ :=
  Dxmt9Reduction.FiniteBounds.ring_active_window_slot_injective

example : ∀ (cur t1 t2 : Nat),
    cur + 1 ≤ t1 → t1 < t2 → t2 ≤ cur + 256 →
    (⟨t1 % 256, Nat.mod_lt t1 (by decide)⟩ : Fin 256) ≠
    ⟨t2 % 256, Nat.mod_lt t2 (by decide)⟩ :=
  Dxmt9Reduction.FiniteBounds.waterline_ring256_window_no_alias

example : ∀ (de1 dw1 de2 dw2 : Bool) (f1 f2 : Fin 10),
    (Dxmt9Reduction.FiniteBounds.fastNoStencilIdx de1 dw1 f1.val ==
      Dxmt9Reduction.FiniteBounds.fastNoStencilIdx de2 dw2 f2.val) =
    (Dxmt9Reduction.FiniteBounds.canonicalNoStencilDesc de1 dw1 f1.val ==
      Dxmt9Reduction.FiniteBounds.canonicalNoStencilDesc de2 dw2 f2.val) :=
  Dxmt9Reduction.FiniteBounds.fastNoStencilDss_bijective_on_canonical

example : ∀ {a b : Dxmt9Reduction.FiniteBounds.CanonSamplerTuple},
    Dxmt9Reduction.FiniteBounds.packSamplerTuple a =
      Dxmt9Reduction.FiniteBounds.packSamplerTuple b → a = b :=
  Dxmt9Reduction.FiniteBounds.packSamplerTuple_injective

example : ∀ {op1 opA1 op2 opA2 : Fin 16} {s1 d1 sA1 dA1 s2 d2 sA2 dA2 : Fin 32},
    Dxmt9Reduction.FiniteBounds.packPsoBlendWord op1 opA1 s1 d1 sA1 dA1 =
      Dxmt9Reduction.FiniteBounds.packPsoBlendWord op2 opA2 s2 d2 sA2 dA2 →
    op1 = op2 ∧ opA1 = opA2 ∧ s1 = s2 ∧ d1 = d2 ∧ sA1 = sA2 ∧ dA1 = dA2 :=
  Dxmt9Reduction.FiniteBounds.packPsoBlendWord_injective

example : ∀ s : Fin 256,
    Dxmt9Reduction.FiniteBounds.kRenderStateDirtyLut[s.val]'(by
      simp [Dxmt9Reduction.FiniteBounds.kRenderStateDirtyLut]) =
      Dxmt9Reduction.FiniteBounds.renderBitsSwitch s.val :=
  Dxmt9Reduction.FiniteBounds.renderBits_lut_eq_switch
