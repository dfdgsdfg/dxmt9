namespace Dxmt9Query

/-!
# Tier 2b: Query Lifecycle, Replay Receipt & Occlusion Accumulation (R-VERIF-14.1)

Pure Lean 4 formalization of `src/dxmt9/metal/dxmt9_query_replay_receipt.hpp`
(`classifyReplayReceipt`) and pass-split occlusion sample conservation.
-/

inductive ReplayReceiptState where
  | pending
  | ready
  | superseded
  | failed
  deriving Repr, DecidableEq, BEq

def ReplayReceiptState.toNat : ReplayReceiptState → Nat
  | .pending => 0
  | .ready => 1
  | .superseded => 2
  | .failed => 3

/-- Exact mirror of `dxmt9::query::classifyReplayReceipt`. -/
def classifyReplayReceipt (captured admitted replayed : Nat) (terminal : Bool) :
    ReplayReceiptState :=
  if terminal || captured > admitted || replayed > admitted then
    .failed
  else if captured != admitted then
    .superseded
  else if replayed ≥ captured then
    .ready
  else
    .pending

theorem classifyReplayReceipt_ready_iff (captured admitted replayed : Nat) (terminal : Bool) :
    classifyReplayReceipt captured admitted replayed terminal = .ready ↔
      terminal = false ∧ captured = admitted ∧ replayed = captured := by
  unfold classifyReplayReceipt
  by_cases hfail : (terminal || decide (captured > admitted) || decide (replayed > admitted)) = true
  · simp only [hfail, ↓reduceIte, reduceCtorEq, false_iff, not_and]
    intro ht hca hrc
    simp only [Bool.or_eq_true, decide_eq_true_eq, ht, Bool.false_or] at hfail
    omega
  · have hfailF : (terminal || decide (captured > admitted) || decide (replayed > admitted)) = false := by
      cases hv : (terminal || decide (captured > admitted) || decide (replayed > admitted)) <;> simp_all
    simp only [hfailF, Bool.false_eq_true, ↓reduceIte]
    simp only [Bool.or_eq_false_iff, decide_eq_false_iff_not] at hfailF
    by_cases hne : captured ≠ admitted
    · have hneT : (captured != admitted) = true := bne_iff_ne.mpr hne
      simp only [hneT, ↓reduceIte, reduceCtorEq, false_iff, not_and]
      intro _ hca; exact absurd hca hne
    · have hca : captured = admitted := Classical.byContradiction hne
      have hneF : (captured != admitted) = false := by simp [hca]
      simp only [hneF, Bool.false_eq_true, ↓reduceIte]
      by_cases hrc : replayed ≥ captured
      · have hreq : replayed = captured := by omega
        simp [hfailF.1.1, hca, hreq]
      · simp only [hrc, ↓reduceIte, reduceCtorEq, false_iff, not_and]
        intro _ _ heq; omega

theorem classifyReplayReceipt_terminal_failed (captured admitted replayed : Nat) :
    classifyReplayReceipt captured admitted replayed true = .failed := by
  simp [classifyReplayReceipt]

theorem classifyReplayReceipt_superseded_of_newer_issue {captured admitted replayed : Nat}
    (hLt : captured < admitted) (hRep : replayed ≤ admitted) :
    classifyReplayReceipt captured admitted replayed false = .superseded := by
  unfold classifyReplayReceipt
  have h1 : (false || decide (captured > admitted) || decide (replayed > admitted)) = false := by
    simp only [Bool.false_or, Bool.or_eq_false_iff, decide_eq_false_iff_not]; omega
  have h2 : (captured != admitted) = true := bne_iff_ne.mpr (by omega)
  simp only [h1, Bool.false_eq_true, ↓reduceIte, h2]

/-- Occlusion sample conservation across arbitrary pass-split list partitions. -/
def sumSamples (xs : List Nat) : Nat :=
  xs.foldl (· + ·) 0

private theorem foldl_add_shift (xs : List Nat) (acc : Nat) :
    xs.foldl (· + ·) acc = acc + xs.foldl (· + ·) 0 := by
  induction xs generalizing acc with
  | nil => simp
  | cons x rest ih =>
    simp only [List.foldl_cons, Nat.zero_add]
    rw [ih (acc + x), ih x]
    omega

theorem sumSamples_append (xs ys : List Nat) :
    sumSamples (xs ++ ys) = sumSamples xs + sumSamples ys := by
  unfold sumSamples
  rw [List.foldl_append, foldl_add_shift]

/-! ### PE Query Stall Tracker & Occlusion Hint Budget (`src/d3d9/pe/d3d9_pe_query_stall.hpp`) -/

inductive PeQueryStallPolicy where
  | disabled
  | eventAdaptive
  | occlusionRecent
  deriving Repr, DecidableEq, BEq

def PeQueryStallPolicy.fromNat : Nat → PeQueryStallPolicy
  | 1 => .eventAdaptive
  | 2 => .occlusionRecent
  | _ => .disabled

def kEventStallThreshold : Nat := 16
def kMask64 : Nat := 0xffffffffffffffff

def popcountBits : Nat → Nat → Nat
  | 0, _ => 0
  | n + 1, x => (x &&& 1) + popcountBits n (x >>> 1)

def popcount32 (x : Nat) : Nat :=
  popcountBits 32 x

structure PeQueryStallState where
  policy : PeQueryStallPolicy := .disabled
  stallMask : Nat := 0
  latched : Bool := false
  deriving Repr, DecidableEq, BEq

/-- Exact mirror of `dxmt9::d3d9::pe::PeQueryStallTracker::onEnd`. -/
def peQueryStallOnEnd (s : PeQueryStallState) (epochChanged : Bool) :
    PeQueryStallState × Bool :=
  if s.policy == .disabled then
    (s, false)
  else
    let mask0 := if epochChanged then 0 else s.stallMask
    let latched0 := if epochChanged then false else s.latched
    let (latched1, hint) :=
      if s.policy == .occlusionRecent then
        (latched0, (mask0 &&& 3) != 0)
      else
        let qualified := latched0 || decide (popcount32 mask0 ≥ kEventStallThreshold)
        (qualified, qualified && (mask0 != 0))
    let mask1 := (mask0 <<< 1) &&& kMask64
    ({ s with stallMask := mask1, latched := latched1 }, hint)

/-- Exact mirror of `dxmt9::d3d9::pe::PeQueryStallTracker::notePending`. -/
def peQueryStallNotePending (s : PeQueryStallState) (flush currentEnd : Bool) :
    PeQueryStallState :=
  if flush && currentEnd && ((s.stallMask &&& 1) == 0) && (s.policy != .disabled) then
    { s with stallMask := s.stallMask ||| 1 }
  else
    s

theorem peQueryStall_disabled_never_hints (s : PeQueryStallState) (epochChanged : Bool)
    (hDis : s.policy = .disabled) :
    (peQueryStallOnEnd s epochChanged).2 = false := by
  unfold peQueryStallOnEnd
  rw [hDis]
  rfl

theorem peQueryStall_epochChange_never_hints (s : PeQueryStallState) :
    (peQueryStallOnEnd s true).2 = false := by
  unfold peQueryStallOnEnd
  cases hp : s.policy <;> simp <;> split <;> simp <;> split <;> simp

theorem peQueryStall_notePending_preserves_older_bits (s : PeQueryStallState)
    (flush currentEnd : Bool) :
    (peQueryStallNotePending s flush currentEnd).stallMask >>> 1 = s.stallMask >>> 1 := by
  unfold peQueryStallNotePending
  split
  · change (s.stallMask ||| 1) >>> 1 = s.stallMask >>> 1
    apply Nat.eq_of_testBit_eq
    intro i
    have h1 : Nat.testBit 1 (i + 1) = false := by
      rw [Nat.testBit_succ]
      simp
    simp [Nat.testBit_shiftRight, Nat.testBit_or, Nat.add_comm, h1]
  · rfl

inductive PeOcclusionBudgetPhase where
  | open_
  | afterEnd
  | afterBegin
  | spent
  deriving Repr, DecidableEq, BEq

structure PeOcclusionHintBudgetState where
  phase : PeOcclusionBudgetPhase := .open_
  epoch : Nat := 0
  deriving Repr, DecidableEq, BEq

def peOcclusionBudgetGroupPending (s : PeOcclusionHintBudgetState) : Bool :=
  s.phase == .afterBegin || s.phase == .afterEnd

def peOcclusionBudgetReadyForDraw (s : PeOcclusionHintBudgetState) : Bool :=
  s.phase == .afterEnd

/-- Exact mirror of `dxmt9::d3d9::pe::PeOcclusionHintBudget::onQualifiedEnd`. -/
def peOcclusionBudgetOnQualifiedEnd (s : PeOcclusionHintBudgetState) (ownsEnd : Bool) (epoch : Nat) :
    PeOcclusionHintBudgetState × Bool :=
  if !ownsEnd || s.phase == .spent then
    (s, false)
  else
    ({ phase := .afterEnd, epoch := epoch }, true)

/-- Exact mirror of `dxmt9::d3d9::pe::PeOcclusionHintBudget::onOcclusionBoundary`. -/
def peOcclusionBudgetOnBoundary (s : PeOcclusionHintBudgetState) (isBegin : Bool) :
    PeOcclusionHintBudgetState :=
  if s.phase == .afterEnd || s.phase == .afterBegin then
    { s with phase := if isBegin then .afterBegin else .afterEnd }
  else
    s

/-- Exact mirror of `dxmt9::d3d9::pe::PeOcclusionHintBudget::beforeDraw`. -/
def peOcclusionBudgetBeforeDraw (s : PeOcclusionHintBudgetState) (live : Bool) (epoch : Nat) :
    PeOcclusionHintBudgetState × Bool :=
  if !peOcclusionBudgetReadyForDraw s then
    (s, false)
  else if !live || s.epoch != epoch then
    ({ s with phase := .open_ }, false)
  else
    ({ s with phase := .spent }, true)

/-- Exact mirror of `dxmt9::d3d9::pe::PeOcclusionHintBudget::onWriterClosed`. -/
def peOcclusionBudgetOnWriterClosed (s : PeOcclusionHintBudgetState) (publishedPresent : Bool) :
    PeOcclusionHintBudgetState :=
  if publishedPresent || s.phase != .spent then
    { s with phase := .open_ }
  else
    s

theorem peOcclusionBudget_spent_blocks_rearm (s : PeOcclusionHintBudgetState)
    (ownsEnd : Bool) (epoch : Nat) (hSpent : s.phase = .spent) :
    peOcclusionBudgetOnQualifiedEnd s ownsEnd epoch = (s, false) := by
  unfold peOcclusionBudgetOnQualifiedEnd
  rw [hSpent]
  cases ownsEnd <;> rfl

/-! ### Flat Scalar Extraction Kernels (`d3d9_query_api_tables.generated.hpp`) -/

structure PeQueryStallStepResult where
  nextMask : Nat := 0
  nextLatched : Bool := false
  hint : Bool := false
  deriving Repr, DecidableEq, BEq

def peQueryStallOnEndDecision (policyOrd : Nat) (stallMask : Nat)
    (latched epochChanged : Bool) (popcountMask0 : Nat) : PeQueryStallStepResult :=
  if policyOrd != 1 && policyOrd != 2 then
    { nextMask := stallMask, nextLatched := latched, hint := false }
  else
    let mask0 := if epochChanged then 0 else stallMask
    let latched0 := if epochChanged then false else latched
    let qualified := latched0 || decide (popcountMask0 ≥ kEventStallThreshold)
    let isOcc := policyOrd == 2
    let latched1 := if isOcc then latched0 else qualified
    let hint := if isOcc then (mask0 &&& 3) != 0 else qualified && (mask0 != 0)
    let mask1 := (mask0 <<< 1) &&& kMask64
    { nextMask := mask1, nextLatched := latched1, hint := hint }

def peQueryStallNotePendingMask (policyOrd : Nat) (stallMask : Nat)
    (flush currentEnd : Bool) : Nat :=
  if flush && currentEnd && ((stallMask &&& 1) == 0) && (policyOrd == 1 || policyOrd == 2) then
    stallMask ||| 1
  else
    stallMask

theorem peQueryStallOnEndDecision_eq (policyOrd : Nat) (stallMask : Nat)
    (latched epochChanged : Bool) :
    let s : PeQueryStallState :=
      { policy := PeQueryStallPolicy.fromNat policyOrd, stallMask := stallMask, latched := latched }
    let mask0 := if epochChanged then 0 else stallMask
    let r := peQueryStallOnEndDecision policyOrd stallMask latched epochChanged (popcount32 mask0)
    (peQueryStallOnEnd s epochChanged) = ({ s with stallMask := r.nextMask, latched := r.nextLatched }, r.hint) := by
  dsimp only
  unfold peQueryStallOnEnd peQueryStallOnEndDecision
  have hdis : (PeQueryStallPolicy.disabled == PeQueryStallPolicy.disabled) = true := rfl
  have hevDis : (PeQueryStallPolicy.eventAdaptive == PeQueryStallPolicy.disabled) = false := rfl
  have hoccDis : (PeQueryStallPolicy.occlusionRecent == PeQueryStallPolicy.disabled) = false := rfl
  have hevOcc : (PeQueryStallPolicy.eventAdaptive == PeQueryStallPolicy.occlusionRecent) = false := rfl
  have hoccOcc : (PeQueryStallPolicy.occlusionRecent == PeQueryStallPolicy.occlusionRecent) = true := rfl
  match policyOrd with
  | 0 => simp [PeQueryStallPolicy.fromNat, hdis]
  | 1 => cases epochChanged <;> simp [PeQueryStallPolicy.fromNat, hevDis, hevOcc]
  | 2 => cases epochChanged <;> simp [PeQueryStallPolicy.fromNat, hoccDis, hoccOcc]
  | n + 3 =>
    simp [PeQueryStallPolicy.fromNat, hdis]

theorem peQueryStallNotePendingMask_eq (policyOrd : Nat) (stallMask : Nat)
    (flush currentEnd : Bool) :
    let s : PeQueryStallState :=
      { policy := PeQueryStallPolicy.fromNat policyOrd, stallMask := stallMask, latched := false }
    (peQueryStallNotePending s flush currentEnd).stallMask =
      peQueryStallNotePendingMask policyOrd stallMask flush currentEnd := by
  have hdisNe : (PeQueryStallPolicy.disabled != PeQueryStallPolicy.disabled) = false := rfl
  have hevNe : (PeQueryStallPolicy.eventAdaptive != PeQueryStallPolicy.disabled) = true := rfl
  have hoccNe : (PeQueryStallPolicy.occlusionRecent != PeQueryStallPolicy.disabled) = true := rfl
  match policyOrd with
  | 0 => simp [peQueryStallNotePending, peQueryStallNotePendingMask, PeQueryStallPolicy.fromNat, hdisNe]
  | 1 => simp [peQueryStallNotePending, peQueryStallNotePendingMask, PeQueryStallPolicy.fromNat, hevNe]; split <;> rfl
  | 2 => simp [peQueryStallNotePending, peQueryStallNotePendingMask, PeQueryStallPolicy.fromNat, hoccNe]; split <;> rfl
  | n + 3 =>
    simp [peQueryStallNotePending, peQueryStallNotePendingMask, PeQueryStallPolicy.fromNat, hdisNe]

structure PeOcclusionBudgetStepResult where
  nextPhase : PeOcclusionBudgetPhase := .open_
  nextEpoch : Nat := 0
  result : Bool := false
  deriving Repr, DecidableEq, BEq

def peOcclusionBudgetGroupPendingPhase (phase : PeOcclusionBudgetPhase) : Bool :=
  phase == .afterBegin || phase == .afterEnd

def peOcclusionBudgetReadyForDrawPhase (phase : PeOcclusionBudgetPhase) : Bool :=
  phase == .afterEnd

def peOcclusionBudgetOnQualifiedEndStep (phase : PeOcclusionBudgetPhase) (curEpoch : Nat)
    (ownsEnd : Bool) (epoch : Nat) : PeOcclusionBudgetStepResult :=
  if !ownsEnd || phase == .spent then
    { nextPhase := phase, nextEpoch := curEpoch, result := false }
  else
    { nextPhase := .afterEnd, nextEpoch := epoch, result := true }

def peOcclusionBudgetOnBoundaryPhase (phase : PeOcclusionBudgetPhase)
    (isBegin : Bool) : PeOcclusionBudgetPhase :=
  if phase == .afterEnd || phase == .afterBegin then
    if isBegin then .afterBegin else .afterEnd
  else
    phase

def peOcclusionBudgetBeforeDrawStep (phase : PeOcclusionBudgetPhase) (curEpoch : Nat)
    (live : Bool) (epoch : Nat) : PeOcclusionBudgetStepResult :=
  if !peOcclusionBudgetReadyForDrawPhase phase then
    { nextPhase := phase, nextEpoch := curEpoch, result := false }
  else if !live || curEpoch != epoch then
    { nextPhase := .open_, nextEpoch := curEpoch, result := false }
  else
    { nextPhase := .spent, nextEpoch := curEpoch, result := true }

def peOcclusionBudgetOnWriterClosedPhase (phase : PeOcclusionBudgetPhase)
    (publishedPresent : Bool) : PeOcclusionBudgetPhase :=
  if publishedPresent || phase != .spent then
    .open_
  else
    phase

theorem peOcclusionBudgetOnQualifiedEndStep_eq (s : PeOcclusionHintBudgetState)
    (ownsEnd : Bool) (epoch : Nat) :
    let r := peOcclusionBudgetOnQualifiedEndStep s.phase s.epoch ownsEnd epoch
    peOcclusionBudgetOnQualifiedEnd s ownsEnd epoch =
      ({ phase := r.nextPhase, epoch := r.nextEpoch }, r.result) := by
  unfold peOcclusionBudgetOnQualifiedEnd peOcclusionBudgetOnQualifiedEndStep
  split <;> rfl

theorem peOcclusionBudgetBeforeDrawStep_eq (s : PeOcclusionHintBudgetState)
    (live : Bool) (epoch : Nat) :
    let r := peOcclusionBudgetBeforeDrawStep s.phase s.epoch live epoch
    peOcclusionBudgetBeforeDraw s live epoch =
      ({ phase := r.nextPhase, epoch := r.nextEpoch }, r.result) := by
  unfold peOcclusionBudgetBeforeDraw peOcclusionBudgetBeforeDrawStep
  unfold peOcclusionBudgetReadyForDraw peOcclusionBudgetReadyForDrawPhase
  split
  · rfl
  · split <;> rfl

/-! ### PE Query Pending-Chunk Pre-Publish & Exact Flush Target (`PeQueryPrePublish.tla`) -/

def kQueryPrePublishMinRecords : Nat := 128

/-- Decide whether a pending `GetData(D3DGETDATA_FLUSH)` poll may pre-publish an
    unrelated pending chunk (without raising `requestedFlushProducerSeq`) so the
    encode worker overlaps encoding it behind in-flight GPU work. -/
def peQueryShouldPrePublishPendingChunk
    (isFlushPoll queryRefInPending pendingHasQueryIssue
     pendingHasPresentOrReadback occlusionGroupPending
     sharedRingActive ringHasFreeSlot ringFailStop : Bool)
    (pendingRecordCount : Nat) : Bool :=
  isFlushPoll && !queryRefInPending && !pendingHasQueryIssue &&
  !pendingHasPresentOrReadback && !occlusionGroupPending &&
  sharedRingActive && ringHasFreeSlot && !ringFailStop &&
  decide (pendingRecordCount ≥ kQueryPrePublishMinRecords)

/-- Exact query flush target: prefer the latest published chunk carrying a query
    issue so pre-published unrelated chunks are never forced into an extra CB commit. -/
def peQueryFlushTargetSeq (lastQueryPublishedSeq currentProducerSeq : Nat) : Nat :=
  if lastQueryPublishedSeq > 0 && lastQueryPublishedSeq ≤ currentProducerSeq then
    lastQueryPublishedSeq
  else
    currentProducerSeq

/-- Track the latest shared-ring producer sequence carrying a query issue.
    A query committed via the fallback non-ring path clears the sequence to 0 so
    a subsequent non-query shared-ring commit cannot cause underflush. -/
def peQueryUpdateLastPublishedSeq (prevLastQuerySeq : Nat)
    (hasQueryIssue usedSharedRing : Bool) (nextProducerSeq : Nat) : Nat :=
  if hasQueryIssue then
    if usedSharedRing then nextProducerSeq else 0
  else
    prevLastQuerySeq

theorem peQueryUpdateLastPublishedSeq_fallback_clears
    (prevLastQuerySeq nextProducerSeq : Nat) :
    peQueryUpdateLastPublishedSeq prevLastQuerySeq true false nextProducerSeq = 0 := rfl

theorem peQueryUpdateLastPublishedSeq_ring_records
    (prevLastQuerySeq nextProducerSeq : Nat) :
    peQueryUpdateLastPublishedSeq prevLastQuerySeq true true nextProducerSeq = nextProducerSeq := rfl

theorem peQueryUpdateLastPublishedSeq_nonQuery_preserves
    (prevLastQuerySeq nextProducerSeq : Nat) (usedSharedRing : Bool) :
    peQueryUpdateLastPublishedSeq prevLastQuerySeq false usedSharedRing nextProducerSeq =
      prevLastQuerySeq := rfl

theorem peQueryShouldPrePublishPendingChunk_nonFlush_false
    (queryRefInPending pendingHasQueryIssue pendingHasPresentOrReadback
     occlusionGroupPending sharedRingActive ringHasFreeSlot ringFailStop : Bool)
    (pendingRecordCount : Nat) :
    peQueryShouldPrePublishPendingChunk false queryRefInPending pendingHasQueryIssue
      pendingHasPresentOrReadback occlusionGroupPending sharedRingActive
      ringHasFreeSlot ringFailStop pendingRecordCount = false := by
  rfl

theorem peQueryShouldPrePublishPendingChunk_blocks_query_or_group_or_barrier
    (isFlushPoll queryRefInPending pendingHasQueryIssue pendingHasPresentOrReadback
     occlusionGroupPending sharedRingActive ringHasFreeSlot ringFailStop : Bool)
    (pendingRecordCount : Nat)
    (hBlocked : queryRefInPending = true ∨ pendingHasQueryIssue = true ∨
                pendingHasPresentOrReadback = true ∨ occlusionGroupPending = true) :
    peQueryShouldPrePublishPendingChunk isFlushPoll queryRefInPending pendingHasQueryIssue
      pendingHasPresentOrReadback occlusionGroupPending sharedRingActive
      ringHasFreeSlot ringFailStop pendingRecordCount = false := by
  unfold peQueryShouldPrePublishPendingChunk
  rcases hBlocked with h | h | h | h <;> simp [h]

theorem peQueryShouldPrePublishPendingChunk_requires_min_records_and_slot
    (isFlushPoll queryRefInPending pendingHasQueryIssue pendingHasPresentOrReadback
     occlusionGroupPending sharedRingActive ringHasFreeSlot ringFailStop : Bool)
    (pendingRecordCount : Nat)
    (hAllow : peQueryShouldPrePublishPendingChunk isFlushPoll queryRefInPending pendingHasQueryIssue
                pendingHasPresentOrReadback occlusionGroupPending sharedRingActive
                ringHasFreeSlot ringFailStop pendingRecordCount = true) :
    isFlushPoll = true ∧ ringHasFreeSlot = true ∧
    pendingRecordCount ≥ kQueryPrePublishMinRecords := by
  unfold peQueryShouldPrePublishPendingChunk at hAllow
  simp only [Bool.and_eq_true, Bool.not_eq_true', decide_eq_true_eq] at hAllow
  exact ⟨hAllow.1.1.1.1.1.1.1.1, hAllow.1.1.2, hAllow.2⟩

theorem peQueryFlushTargetSeq_le_producer (lastQueryPublishedSeq currentProducerSeq : Nat) :
    peQueryFlushTargetSeq lastQueryPublishedSeq currentProducerSeq ≤ currentProducerSeq := by
  unfold peQueryFlushTargetSeq
  split
  · rename_i h
    simp only [Bool.and_eq_true, decide_eq_true_eq] at h
    exact h.2
  · exact Nat.le_refl _

theorem peQueryFlushTargetSeq_exact_when_query_published
    (lastQueryPublishedSeq currentProducerSeq : Nat)
    (hPos : lastQueryPublishedSeq > 0)
    (hLe : lastQueryPublishedSeq ≤ currentProducerSeq) :
    peQueryFlushTargetSeq lastQueryPublishedSeq currentProducerSeq = lastQueryPublishedSeq := by
  unfold peQueryFlushTargetSeq
  simp [hPos, hLe]

/-! ### Zero-Work EVENT Empty-CB Elision (`ZeroWorkEventElision.tla`) -/

/-- Pure predicate gating whether a non-Present tail chunk with zero encoded GPU
    work may elide allocating/committing an empty Metal 4 command buffer and
    instead retire on the completion waterline of `lastSubmittedRealTailSeq`. -/
def canElideZeroWorkTailCb
    (isTail hasPresent stagedPresentPending renderPassOpen activeCbHasEncodedWork
     hasPendingCommitBatch hasDeferredResources hasPendingInitializerUploads
     hasInFlightOrphanBlit hasPendingRingSpans : Bool) : Bool :=
  isTail && !hasPresent && !stagedPresentPending && !renderPassOpen &&
  !activeCbHasEncodedWork && !hasPendingCommitBatch && !hasDeferredResources &&
  !hasPendingInitializerUploads && !hasInFlightOrphanBlit && !hasPendingRingSpans

structure ZeroWorkWaterlineStep where
  canAdvanceNow : Bool := false
  nextCompletedSeq : Nat := 0
  deriving Repr, DecidableEq, BEq

/-- Resolve whether a zero-work chunk `targetSeq` depending on real GPU work
    `depSeq` may advance `completedSeq` now. Terminal failure always fails closed. -/
def resolveZeroWorkWaterlineStep (completedSeq depSeq targetSeq : Nat)
    (terminalFailed : Bool) : ZeroWorkWaterlineStep :=
  if terminalFailed then
    { canAdvanceNow := false, nextCompletedSeq := completedSeq }
  else if completedSeq ≥ depSeq then
    { canAdvanceNow := true,
      nextCompletedSeq := if targetSeq > completedSeq then targetSeq else completedSeq }
  else
    { canAdvanceNow := false, nextCompletedSeq := completedSeq }

theorem canElideZeroWorkTailCb_requires_tail_no_present_no_work
    (isTail hasPresent stagedPresentPending renderPassOpen activeCbHasEncodedWork
     hasPendingCommitBatch hasDeferredResources hasPendingInitializerUploads
     hasInFlightOrphanBlit hasPendingRingSpans : Bool)
    (hElide : canElideZeroWorkTailCb isTail hasPresent stagedPresentPending renderPassOpen
                activeCbHasEncodedWork hasPendingCommitBatch hasDeferredResources
                hasPendingInitializerUploads hasInFlightOrphanBlit hasPendingRingSpans = true) :
    isTail = true ∧ hasPresent = false ∧ stagedPresentPending = false ∧
    renderPassOpen = false ∧ activeCbHasEncodedWork = false := by
  unfold canElideZeroWorkTailCb at hElide
  simp only [Bool.and_eq_true, Bool.not_eq_true'] at hElide
  exact ⟨hElide.1.1.1.1.1.1.1.1.1,
         hElide.1.1.1.1.1.1.1.1.2,
         hElide.1.1.1.1.1.1.1.2,
         hElide.1.1.1.1.1.1.2,
         hElide.1.1.1.1.1.2⟩

theorem canElideZeroWorkTailCb_false_when_initializer_or_orphan_pending
    (isTail hasPresent stagedPresentPending renderPassOpen activeCbHasEncodedWork
     hasPendingCommitBatch hasDeferredResources hasPendingInitializerUploads
     hasInFlightOrphanBlit hasPendingRingSpans : Bool)
    (hPending : hasPendingInitializerUploads = true ∨ hasInFlightOrphanBlit = true) :
    canElideZeroWorkTailCb isTail hasPresent stagedPresentPending renderPassOpen
      activeCbHasEncodedWork hasPendingCommitBatch hasDeferredResources
      hasPendingInitializerUploads hasInFlightOrphanBlit hasPendingRingSpans = false := by
  unfold canElideZeroWorkTailCb
  rcases hPending with h | h <;> simp [h]

theorem resolveZeroWorkWaterlineStep_terminal_never_advances
    (completedSeq depSeq targetSeq : Nat) :
    let r := resolveZeroWorkWaterlineStep completedSeq depSeq targetSeq true
    r.canAdvanceNow = false ∧ r.nextCompletedSeq = completedSeq := by
  simp [resolveZeroWorkWaterlineStep]

theorem resolveZeroWorkWaterlineStep_never_advances_before_dep
    (completedSeq depSeq targetSeq : Nat) (terminalFailed : Bool)
    (hLt : completedSeq < depSeq) :
    let r := resolveZeroWorkWaterlineStep completedSeq depSeq targetSeq terminalFailed
    r.canAdvanceNow = false ∧ r.nextCompletedSeq = completedSeq := by
  unfold resolveZeroWorkWaterlineStep
  cases terminalFailed
  · have hNotGe : ¬(completedSeq ≥ depSeq) := by omega
    simp [hNotGe]
  · simp

theorem resolveZeroWorkWaterlineStep_monotone
    (completedSeq depSeq targetSeq : Nat) (terminalFailed : Bool) :
    (resolveZeroWorkWaterlineStep completedSeq depSeq targetSeq terminalFailed).nextCompletedSeq ≥
      completedSeq := by
  unfold resolveZeroWorkWaterlineStep
  cases terminalFailed
  · by_cases hdep : completedSeq ≥ depSeq
    · simp only [Bool.false_eq_true, ↓reduceIte, hdep]
      by_cases ht : targetSeq > completedSeq <;> simp [ht] <;> omega
    · simp [hdep]
  · simp

end Dxmt9Query
