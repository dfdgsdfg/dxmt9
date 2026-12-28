/-!
  # PE Memory-Order Effect Lattice & Non-Volatile Fast Planes
  (`PeMemoryEffect`, `F-REC-1.5`, `F-REC-1.7`, `F-REC-1.9`)
-/

namespace Dxmt9Semantics.PeRecorder

-- ============================================================================
-- PE Memory-Order & Effect Lattice (`Pure ⊑ RingPayload ⊑ ImmutableOnce ⊑ ReleasePublish ⊑ ConcurrentRmw`)
-- ============================================================================

inductive PeMemoryEffect where
  | pure
  | ringPayload
  | immutableOnce
  | releasePublish
  | concurrentRmw
  deriving DecidableEq, Repr

def effectRank : PeMemoryEffect → Nat
  | .pure => 0
  | .ringPayload => 1
  | .immutableOnce => 2
  | .releasePublish => 3
  | .concurrentRmw => 4

def effectLe (a b : PeMemoryEffect) : Bool :=
  decide (effectRank a ≤ effectRank b)

def effectJoin (a b : PeMemoryEffect) : PeMemoryEffect :=
  if effectRank a ≤ effectRank b then b else a

def effectAllowsTextNv (e : PeMemoryEffect) : Bool :=
  effectLe e .ringPayload

inductive ImmutableOnceSlot where
  | unpub
  | pub (addr : Nat)
  deriving DecidableEq, Repr

def publishOnce (s : ImmutableOnceSlot) (addr : Nat) : ImmutableOnceSlot :=
  match s with
  | .unpub => if addr == 0 then .unpub else .pub addr
  | .pub existing => .pub existing

def loadRelaxed : ImmutableOnceSlot → Option Nat
  | .unpub => none
  | .pub a => some a

structure SpscRingVisibility where
  head : Nat
  tail : Nat
  reservedTail : Nat
  payloadValid : Bool
  deriving DecidableEq, Repr

def stepRingPayloadWrite (s : SpscRingVisibility) : SpscRingVisibility :=
  { s with payloadValid := true }

def stepReleasePublish (s : SpscRingVisibility) : SpscRingVisibility :=
  { s with tail := s.reservedTail }

def buggyPublishBeforePayload (s : SpscRingVisibility) : SpscRingVisibility :=
  { s with tail := s.reservedTail, payloadValid := false }

theorem pe_effect_semilattice_laws (a b c : PeMemoryEffect) :
    effectJoin (effectJoin a b) c = effectJoin a (effectJoin b c) ∧
    effectJoin a b = effectJoin b a ∧
    effectJoin a a = a ∧
    effectJoin .pure a = a ∧
    effectLe a a = true ∧
    (effectLe a b = true → effectLe b a = true → a = b) ∧
    (effectLe a b = true → effectLe b c = true → effectLe a c = true) ∧
    effectLe a (effectJoin a b) = true ∧
    (effectLe a c = true → effectLe b c = true → effectLe (effectJoin a b) c = true) := by
  cases a <;> cases b <;> cases c <;> decide

theorem pe_effect_textnv_downward_closed (a b : PeMemoryEffect) :
    (effectAllowsTextNv a = true ∧ effectAllowsTextNv b = true ↔
      effectAllowsTextNv (effectJoin a b) = true) ∧
    (effectLe a b = true → effectAllowsTextNv b = true → effectAllowsTextNv a = true) ∧
    effectAllowsTextNv .immutableOnce = false ∧
    effectAllowsTextNv .releasePublish = false ∧
    effectAllowsTextNv .concurrentRmw = false := by
  cases a <;> cases b <;> decide

theorem immutable_once_relaxed_load_sound (c : Nat) (hNe : c ≠ 0) :
    let s1 := publishOnce .unpub c
    let s2 := publishOnce s1 c
    s2 = s1 ∧
    loadRelaxed s1 = some c ∧
    loadRelaxed .unpub = none ∧
    (∀ v, loadRelaxed s1 = some v → v = c) := by
  have hBeq : (c == 0) = false := beq_false_of_ne hNe
  simp only [publishOnce, loadRelaxed, hBeq, Bool.false_eq_true, ↓reduceIte]
  exact ⟨trivial, trivial, trivial, fun _ hv => Option.some.inj hv.symm⟩

theorem ring_payload_release_bracket_sound (head tail reservedTail : Nat)
    (hLe1 : head ≤ tail) (hLe2 : tail ≤ reservedTail) :
    let s0 : SpscRingVisibility := ⟨head, tail, reservedTail, false⟩
    let s1 := stepRingPayloadWrite s0
    let s2 := stepReleasePublish s1
    s1.head = head ∧
    s1.tail = tail ∧
    s2.head ≤ s2.tail ∧
    s2.tail = reservedTail ∧
    s2.payloadValid = true := by
  dsimp only [stepRingPayloadWrite, stepReleasePublish]
  exact ⟨rfl, rfl, Nat.le_trans hLe1 hLe2, rfl, rfl⟩

theorem buggy_ring_publish_before_payload_refuted :
    let s0 : SpscRingVisibility := ⟨0, 4, 8, false⟩
    (buggyPublishBeforePayload s0).tail = 8 ∧
    (buggyPublishBeforePayload s0).payloadValid = false ∧
    (stepReleasePublish (stepRingPayloadWrite s0)).payloadValid = true := by
  decide

theorem buggy_textnv_admits_concurrent_rmw_refuted :
    effectAllowsTextNv (effectJoin .pure .concurrentRmw) = false ∧
    effectAllowsTextNv (effectJoin .ringPayload .releasePublish) = false := by
  decide


/-! ## F-REC-1.5: `appendDrawRecordFast` `RingPayload` vs. `Commit` Separation

Separates non-volatile UMA/UP staging and draw-record serialization
(`eff ⊑ ringPayload`, placed in `.textnv`) from atomic ring observation and
`__ATOMIC_RELEASE` cursor publication (`Commit`, kept in `.text`), ensuring
failed admissions roll back `writeCursor` without advancing
`publishedCursor`. -/

inductive DrawFastPhase where
  | idle
  | stagedUma
  | payloadSerialized
  | committed
  | rolledBack
  deriving DecidableEq, Repr

structure DrawFastSplitState where
  phase : DrawFastPhase
  savedUmaCursor : Nat
  writeCursor : Nat
  publishedCursor : Nat
  umaPayloadWritten : Bool
  recordPayloadWritten : Bool
  recordAdmitted : Bool
  chunkRecords : Nat
  maxEffectInTextNv : PeMemoryEffect
  deriving DecidableEq, Repr

def initDrawFastSplit (baseCursor records : Nat) : DrawFastSplitState :=
  { phase := .idle
    savedUmaCursor := baseCursor
    writeCursor := baseCursor
    publishedCursor := baseCursor
    umaPayloadWritten := false
    recordPayloadWritten := false
    recordAdmitted := false
    chunkRecords := records
    maxEffectInTextNv := .pure }

def stepDrawStageUmaPayload (s : DrawFastSplitState) (bytes : Nat) : DrawFastSplitState :=
  { s with
      phase := .stagedUma
      writeCursor := s.writeCursor + bytes
      umaPayloadWritten := true
      maxEffectInTextNv := effectJoin s.maxEffectInTextNv .ringPayload }

def stepDrawSerializePayload (s : DrawFastSplitState) (admitOk : Bool) : DrawFastSplitState :=
  { s with
      phase := .payloadSerialized
      recordPayloadWritten := admitOk
      recordAdmitted := admitOk
      maxEffectInTextNv := effectJoin s.maxEffectInTextNv .ringPayload }

def stepDrawCommitRelease (s : DrawFastSplitState) : DrawFastSplitState :=
  if s.recordAdmitted then
    { s with
        phase := .committed
        publishedCursor := s.writeCursor
        chunkRecords := s.chunkRecords + 1 }
  else
    { s with
        phase := .rolledBack
        writeCursor := s.savedUmaCursor }

def buggyDrawPublishBeforeAdmit (s : DrawFastSplitState) : DrawFastSplitState :=
  { s with publishedCursor := s.writeCursor }

theorem draw_fast_ring_payload_admits_textnv (baseCursor bytes records : Nat) (admitOk : Bool) :
    let s0 := initDrawFastSplit baseCursor records
    let s1 := stepDrawStageUmaPayload s0 bytes
    let s2 := stepDrawSerializePayload s1 admitOk
    effectAllowsTextNv s1.maxEffectInTextNv = true ∧
    effectAllowsTextNv s2.maxEffectInTextNv = true ∧
    s1.publishedCursor = baseCursor ∧
    s2.publishedCursor = baseCursor := by
  exact ⟨rfl, rfl, rfl, rfl⟩

theorem draw_fast_commit_release_bracket_sound (baseCursor bytes records : Nat) :
    let s0 := initDrawFastSplit baseCursor records
    let s1 := stepDrawStageUmaPayload s0 bytes
    let s2 := stepDrawSerializePayload s1 true
    let s3 := stepDrawCommitRelease s2
    s3.phase = .committed ∧
    s3.publishedCursor = baseCursor + bytes ∧
    baseCursor ≤ s3.publishedCursor ∧
    s3.umaPayloadWritten = true ∧
    s3.recordPayloadWritten = true ∧
    s3.recordAdmitted = true ∧
    s3.chunkRecords = records + 1 := by
  exact ⟨rfl, rfl, Nat.le_add_right baseCursor bytes, rfl, rfl, rfl, rfl⟩

theorem draw_fast_rollback_preserves_published_cursor (baseCursor bytes records : Nat) :
    let s0 := initDrawFastSplit baseCursor records
    let s1 := stepDrawStageUmaPayload s0 bytes
    let s2 := stepDrawSerializePayload s1 false
    let s3 := stepDrawCommitRelease s2
    s3.phase = .rolledBack ∧
    s3.writeCursor = baseCursor ∧
    s3.publishedCursor = baseCursor ∧
    s3.chunkRecords = records := by
  exact ⟨rfl, rfl, rfl, rfl⟩

theorem buggy_draw_publish_before_admit_refuted :
    let s0 := initDrawFastSplit 16 2
    let s1 := stepDrawStageUmaPayload s0 64
    let sBad := buggyDrawPublishBeforeAdmit s1
    let sGood := stepDrawCommitRelease (stepDrawSerializePayload s1 false)
    sBad.publishedCursor = 80 ∧
    sBad.recordAdmitted = false ∧
    sGood.publishedCursor = 16 := by
  decide


/-! ## F-REC-1.7: Unified Non-Volatile Fast Plane (`PeNonVolatilePlane`)

Generalizes `F-REC-1.5` into a single two-plane effect boundary shared across
`BufferLock`, `SemanticAppend`, `DrawUP`, and `StateBlockApply`:
- Plane 1 (`.textnv`, `eff ⊑ RingPayload`) stages pure/local/ring-payload work
  and returns a typed POD verdict (`committedLocal`, `needsCommit`, or
  `needsFallback`) without executing atomics, fences, or host escapes.
- Plane 2 (`.text`, `SyncWrite | HostEscape`) performs release publication,
  slab-switch commit, capacity flush/retry, COM refcount swaps, and cold
  fallbacks strictly outside `.textnv`. -/

inductive NvPlaneDomain where
  | bufferLock
  | semanticAppend
  | drawUp
  | stateBlockApply
  deriving DecidableEq, Repr

inductive NvPlaneVerdict where
  | committedLocal
  | needsCommit
  | needsFallback
  deriving DecidableEq, Repr

structure NvPlaneState where
  domain : NvPlaneDomain
  maxNvEffect : PeMemoryEffect
  localVersion : Nat
  publishedVersion : Nat
  lockCount : Nat
  ownerRecords : Nat
  activeSlab : Nat
  pendingRelease : Bool
  pendingPublish : Bool
  deriving DecidableEq, Repr

def initNvPlaneState (domain : NvPlaneDomain) (baseVersion lockCount ownerRecords slab : Nat) :
    NvPlaneState :=
  { domain := domain
    maxNvEffect := .pure
    localVersion := baseVersion
    publishedVersion := baseVersion
    lockCount := lockCount
    ownerRecords := ownerRecords
    activeSlab := slab
    pendingRelease := false
    pendingPublish := false }

def canRotateDirectSlab (slabLastUseSeq gpuCompletedSeq : Nat) : Bool :=
  decide (slabLastUseSeq ≤ gpuCompletedSeq)

def stepNvStage (s : NvPlaneState) (verdict : NvPlaneVerdict) (requiresRelease : Bool) :
    NvPlaneState :=
  match verdict with
  | .committedLocal =>
      { s with
          maxNvEffect := effectJoin s.maxNvEffect .ringPayload
          localVersion := s.localVersion + 1
          pendingRelease := false
          pendingPublish := false }
  | .needsCommit =>
      { s with
          maxNvEffect := effectJoin s.maxNvEffect .ringPayload
          localVersion := s.localVersion + 1
          pendingRelease := requiresRelease
          pendingPublish := true }
  | .needsFallback =>
      { s with maxNvEffect := effectJoin s.maxNvEffect .pure }

def stepSyncCommit (s : NvPlaneState) (commitOk : Bool) : NvPlaneState :=
  if commitOk then
    { s with
        publishedVersion := s.localVersion
        pendingRelease := false
        pendingPublish := false }
  else
    { s with
        localVersion := s.publishedVersion
        pendingRelease := false
        pendingPublish := false }

def buggyNvStagePublishesDirectly (s : NvPlaneState) : NvPlaneState :=
  { s with
      localVersion := s.localVersion + 1
      publishedVersion := s.localVersion + 1
      pendingRelease := true
      pendingPublish := false }

theorem nv_plane_stage_effect_bound
    (domain : NvPlaneDomain) (base lockCnt recs slab : Nat)
    (verdict : NvPlaneVerdict) (reqRel : Bool) :
    let s0 := initNvPlaneState domain base lockCnt recs slab
    let s1 := stepNvStage s0 verdict reqRel
    effectAllowsTextNv s1.maxNvEffect = true ∧
    s1.publishedVersion = base := by
  cases verdict <;> exact ⟨rfl, rfl⟩

theorem nv_plane_fallback_preserves_visible_state
    (domain : NvPlaneDomain) (base lockCnt recs slab : Nat) (reqRel : Bool) :
    let s0 := initNvPlaneState domain base lockCnt recs slab
    let s1 := stepNvStage s0 .needsFallback reqRel
    s1.localVersion = s0.localVersion ∧
    s1.publishedVersion = s0.publishedVersion ∧
    s1.lockCount = s0.lockCount ∧
    s1.ownerRecords = s0.ownerRecords ∧
    s1.activeSlab = s0.activeSlab ∧
    s1.pendingRelease = false ∧
    s1.pendingPublish = false := by
  exact ⟨rfl, rfl, rfl, rfl, rfl, rfl, rfl⟩

theorem nv_plane_commit_bracket_sound
    (domain : NvPlaneDomain) (base lockCnt recs slab : Nat) (reqRel : Bool) :
    let s0 := initNvPlaneState domain base lockCnt recs slab
    let s1 := stepNvStage s0 .needsCommit reqRel
    let s2 := stepSyncCommit s1 true
    effectAllowsTextNv s1.maxNvEffect = true ∧
    s1.publishedVersion = base ∧
    s1.pendingPublish = true ∧
    s2.publishedVersion = base + 1 ∧
    base ≤ s2.publishedVersion ∧
    s2.pendingRelease = false ∧
    s2.pendingPublish = false := by
  exact ⟨rfl, rfl, rfl, rfl, Nat.le_add_right base 1, rfl, rfl⟩

theorem nv_plane_commit_rollback_sound
    (domain : NvPlaneDomain) (base lockCnt recs slab : Nat) (reqRel : Bool) :
    let s0 := initNvPlaneState domain base lockCnt recs slab
    let s1 := stepNvStage s0 .needsCommit reqRel
    let s2 := stepSyncCommit s1 false
    s2.localVersion = base ∧
    s2.publishedVersion = base ∧
    s2.pendingRelease = false ∧
    s2.pendingPublish = false := by
  exact ⟨rfl, rfl, rfl, rfl⟩

theorem nv_plane_slab_rotation_and_buggy_publish_refuted
    (lastUse gpuDone : Nat) :
    (canRotateDirectSlab lastUse gpuDone = true ↔ lastUse ≤ gpuDone) ∧
    (let s0 := initNvPlaneState .bufferLock 4 1 0 0
     let sBad := buggyNvStagePublishesDirectly s0
     sBad.publishedVersion = 5 ∧ sBad.pendingRelease = true) := by
  refine ⟨by simp [canRotateDirectSlab], ?_⟩
  decide


/-! ## F-REC-1.9: Non-Volatile In-Chunk Draw Plane & Cached UMA Sub-Allocator (`PeDrawFastPlaneAndUmaCache`)

Models steady-state in-chunk regular draws and non-atomic cached UMA const-ring
allocations in Plane 1 (`.textnv`, `eff ⊑ RingPayload`), handing off empty-chunk
slot attachment, prefix/capacity flush, wide constant splitting, atomic
`gpuCompletedCursor`/`failStop` refreshes, and `sharedUp` `__ATOMIC_RELEASE`
publication to Plane 2 (`.text`). -/

structure DrawFastPlaneState where
  writeCursor : Nat
  savedUmaCursor : Nat
  cachedCompleted : Nat
  gpuCompleted : Nat
  capacity : Nat
  publishedCursor : Nat
  chunkRecords : Nat
  isUp : Bool
  maxNvEffect : PeMemoryEffect
  atomicOps : Nat
  verdict : NvPlaneVerdict
  deriving DecidableEq, Repr

def canAllocCachedUmaNv (s : DrawFastPlaneState) (span : Nat) : Bool :=
  decide (s.writeCursor + span ≤ s.cachedCompleted + s.capacity)

def stepDrawPlane1Nv (s : DrawFastPlaneState) (span : Nat) (admitOk : Bool) :
    DrawFastPlaneState :=
  if s.chunkRecords == 0 then
    { s with verdict := .needsFallback, atomicOps := 0 }
  else if !canAllocCachedUmaNv s span then
    { s with verdict := .needsFallback, atomicOps := 0 }
  else
    let nextWrite := s.writeCursor + span
    if !admitOk then
      { s with
          writeCursor := s.savedUmaCursor
          maxNvEffect := effectJoin s.maxNvEffect .ringPayload
          atomicOps := 0
          verdict := .needsFallback }
    else if s.isUp then
      { s with
          writeCursor := nextWrite
          maxNvEffect := effectJoin s.maxNvEffect .ringPayload
          atomicOps := 0
          verdict := .needsCommit }
    else
      { s with
          writeCursor := nextWrite
          chunkRecords := s.chunkRecords + 1
          maxNvEffect := effectJoin s.maxNvEffect .ringPayload
          atomicOps := 0
          verdict := .committedLocal }

def stepDrawPlane2CommitUpRelease (s : DrawFastPlaneState) : DrawFastPlaneState :=
  { s with
      publishedCursor := s.writeCursor
      chunkRecords := s.chunkRecords + 1
      atomicOps := 1
      verdict := .committedLocal }

def buggyDrawFastPlaneSkipRollback (s : DrawFastPlaneState) (span : Nat) : DrawFastPlaneState :=
  { s with
      writeCursor := s.writeCursor + span
      verdict := .needsFallback }

theorem draw_fast_plane_cached_uma_sound (s : DrawFastPlaneState) (span : Nat)
    (hCacheLeGpu : s.cachedCompleted ≤ s.gpuCompleted)
    (hHit : canAllocCachedUmaNv s span = true)
    (hNv : effectAllowsTextNv s.maxNvEffect = true) :
    s.writeCursor + span ≤ s.gpuCompleted + s.capacity ∧
    effectAllowsTextNv (effectJoin s.maxNvEffect .ringPayload) = true ∧
    (stepDrawPlane1Nv s span true).atomicOps = 0 := by
  simp only [canAllocCachedUmaNv, decide_eq_true_eq] at hHit
  have hJoin := ((pe_effect_textnv_downward_closed s.maxNvEffect .ringPayload).1).mp ⟨hNv, rfl⟩
  refine ⟨by omega, hJoin, ?_⟩
  unfold stepDrawPlane1Nv
  by_cases hC : (s.chunkRecords == 0) = true <;>
    by_cases hU : s.isUp = true <;>
    simp [hC, hU, canAllocCachedUmaNv, decide_eq_true hHit]

theorem draw_fast_plane_in_chunk_commit_local_sound (s : DrawFastPlaneState) (span : Nat)
    (hNonEmpty : 0 < s.chunkRecords)
    (hNotUp : s.isUp = false)
    (hHit : canAllocCachedUmaNv s span = true)
    (hNv : effectAllowsTextNv s.maxNvEffect = true) :
    let s1 := stepDrawPlane1Nv s span true
    s1.verdict = .committedLocal ∧
    effectAllowsTextNv s1.maxNvEffect = true ∧
    s1.atomicOps = 0 ∧
    s1.chunkRecords = s.chunkRecords + 1 ∧
    s1.publishedCursor = s.publishedCursor := by
  have hNe : (s.chunkRecords == 0) = false := beq_false_of_ne (by omega)
  have hJoin := ((pe_effect_textnv_downward_closed s.maxNvEffect .ringPayload).1).mp ⟨hNv, rfl⟩
  simp only [stepDrawPlane1Nv, hNe, Bool.false_eq_true, ↓reduceIte, hHit, Bool.not_true,
    hNotUp, hJoin, and_self]

theorem draw_fast_plane_fallback_rolls_back_uma_cursor (s : DrawFastPlaneState) (span : Nat)
    (hNonEmpty : 0 < s.chunkRecords)
    (hHit : canAllocCachedUmaNv s span = true) :
    let s1 := stepDrawPlane1Nv s span false
    s1.verdict = .needsFallback ∧
    s1.writeCursor = s.savedUmaCursor ∧
    s1.publishedCursor = s.publishedCursor ∧
    s1.chunkRecords = s.chunkRecords := by
  have hNe : (s.chunkRecords == 0) = false := beq_false_of_ne (by omega)
  simp only [stepDrawPlane1Nv, hNe, Bool.false_eq_true, ↓reduceIte, hHit, Bool.not_true,
    Bool.not_false, and_self]

theorem draw_fast_plane_shared_up_requires_plane2_release (s : DrawFastPlaneState) (span : Nat)
    (hNonEmpty : 0 < s.chunkRecords)
    (hUp : s.isUp = true)
    (hHit : canAllocCachedUmaNv s span = true) :
    let s1 := stepDrawPlane1Nv s span true
    let s2 := stepDrawPlane2CommitUpRelease s1
    s1.verdict = .needsCommit ∧
    s1.publishedCursor = s.publishedCursor ∧
    s2.publishedCursor = s.writeCursor + span ∧
    s2.chunkRecords = s.chunkRecords + 1 := by
  have hNe : (s.chunkRecords == 0) = false := beq_false_of_ne (by omega)
  simp only [stepDrawPlane1Nv, stepDrawPlane2CommitUpRelease, hNe, Bool.false_eq_true,
    ↓reduceIte, hHit, Bool.not_true, hUp, and_self]

theorem buggy_draw_fast_plane_stale_cached_gt_gpu_or_skip_rollback_refuted :
    let sStale : DrawFastPlaneState := {
      writeCursor := 2
      savedUmaCursor := 2
      cachedCompleted := 2
      gpuCompleted := 0
      capacity := 2
      publishedCursor := 2
      chunkRecords := 1
      isUp := false
      maxNvEffect := .ringPayload
      atomicOps := 0
      verdict := .committedLocal
    }
    let sBadRb := buggyDrawFastPlaneSkipRollback sStale 1
    canAllocCachedUmaNv sStale 1 = true ∧
    sStale.writeCursor + 1 > sStale.gpuCompleted + sStale.capacity ∧
    sBadRb.verdict = .needsFallback ∧
    sBadRb.writeCursor ≠ sStale.savedUmaCursor := by
  decide


end Dxmt9Semantics.PeRecorder
