/-!
  # Wave 2: 5-State PE Chunk Commit FSM (`PeChunkCommitFsm`)

  Pure `Init`/`Std` Lean 4 formalization replacing the legacy 11-phase
  `RecorderChunkTransactionPhase` and dead `Capture*`/`DrainAlias`/`DrainParent`
  ceremony with a closed 5-state FSM:
  `Idle | Collecting | Sealed | Retryable | Poisoned`.
-/

namespace Dxmt9Semantics.PeRecorder

inductive PeChunkCommitPhase where
  | Idle
  | Collecting
  | Sealed
  | Retryable
  | Poisoned
  deriving DecidableEq, Repr

inductive PeChunkCommitEvent where
  | BeginChunk
  | EmitAccepted
  | EmitRolledBackEmpty
  | EmitRolledBackNonEmpty
  | SealAccepted
  | SealFailed
  | BridgePreFailed
  | ReopenRetry
  | BridgeAccepted
  | BridgeEffectUnknown
  | Poison
  | Discard
  deriving DecidableEq, Repr

structure PeChunkCommitStep where
  valid : Bool
  next  : PeChunkCommitPhase
  deriving DecidableEq, Repr

def stepPeChunkCommit (phase : PeChunkCommitPhase) (ev : PeChunkCommitEvent) :
    PeChunkCommitStep :=
  match ev with
  | .Discard => { valid := true, next := .Idle }
  | .Poison =>
    match phase with
    | .Idle => { valid := false, next := .Idle }
    | .Collecting => { valid := true, next := .Poisoned }
    | .Sealed => { valid := true, next := .Poisoned }
    | .Retryable => { valid := true, next := .Poisoned }
    | .Poisoned => { valid := true, next := .Poisoned }
  | .BeginChunk =>
    match phase with
    | .Idle => { valid := true, next := .Collecting }
    | .Collecting => { valid := false, next := .Collecting }
    | .Sealed => { valid := false, next := .Sealed }
    | .Retryable => { valid := false, next := .Retryable }
    | .Poisoned => { valid := false, next := .Poisoned }
  | .EmitAccepted =>
    match phase with
    | .Collecting => { valid := true, next := .Collecting }
    | .Idle => { valid := false, next := .Idle }
    | .Sealed => { valid := false, next := .Sealed }
    | .Retryable => { valid := false, next := .Retryable }
    | .Poisoned => { valid := false, next := .Poisoned }
  | .EmitRolledBackEmpty =>
    match phase with
    | .Collecting => { valid := true, next := .Collecting }
    | .Idle => { valid := false, next := .Idle }
    | .Sealed => { valid := false, next := .Sealed }
    | .Retryable => { valid := false, next := .Retryable }
    | .Poisoned => { valid := false, next := .Poisoned }
  | .EmitRolledBackNonEmpty =>
    match phase with
    | .Collecting => { valid := true, next := .Collecting }
    | .Idle => { valid := false, next := .Idle }
    | .Sealed => { valid := false, next := .Sealed }
    | .Retryable => { valid := false, next := .Retryable }
    | .Poisoned => { valid := false, next := .Poisoned }
  | .SealAccepted =>
    match phase with
    | .Collecting => { valid := true, next := .Sealed }
    | .Retryable => { valid := true, next := .Sealed }
    | .Idle => { valid := false, next := .Idle }
    | .Sealed => { valid := false, next := .Sealed }
    | .Poisoned => { valid := false, next := .Poisoned }
  | .SealFailed =>
    match phase with
    | .Collecting => { valid := true, next := .Retryable }
    | .Retryable => { valid := true, next := .Retryable }
    | .Idle => { valid := false, next := .Idle }
    | .Sealed => { valid := false, next := .Sealed }
    | .Poisoned => { valid := false, next := .Poisoned }
  | .BridgePreFailed =>
    match phase with
    | .Sealed => { valid := true, next := .Retryable }
    | .Idle => { valid := false, next := .Idle }
    | .Collecting => { valid := false, next := .Collecting }
    | .Retryable => { valid := false, next := .Retryable }
    | .Poisoned => { valid := false, next := .Poisoned }
  | .ReopenRetry =>
    match phase with
    | .Retryable => { valid := true, next := .Collecting }
    | .Idle => { valid := false, next := .Idle }
    | .Collecting => { valid := false, next := .Collecting }
    | .Sealed => { valid := false, next := .Sealed }
    | .Poisoned => { valid := false, next := .Poisoned }
  | .BridgeAccepted =>
    match phase with
    | .Sealed => { valid := true, next := .Idle }
    | .Idle => { valid := false, next := .Idle }
    | .Collecting => { valid := false, next := .Collecting }
    | .Retryable => { valid := false, next := .Retryable }
    | .Poisoned => { valid := false, next := .Poisoned }
  | .BridgeEffectUnknown =>
    match phase with
    | .Sealed => { valid := true, next := .Poisoned }
    | .Idle => { valid := false, next := .Idle }
    | .Collecting => { valid := false, next := .Collecting }
    | .Retryable => { valid := false, next := .Retryable }
    | .Poisoned => { valid := false, next := .Poisoned }

theorem poisoned_only_cleared_by_discard (ev : PeChunkCommitEvent)
    (hNotDiscard : ev ≠ .Discard) (hNotPoison : ev ≠ .Poison) :
    (stepPeChunkCommit .Poisoned ev).valid = false ∧
    (stepPeChunkCommit .Poisoned ev).next = .Poisoned := by
  cases ev <;> simp_all [stepPeChunkCommit]

theorem bridge_effect_unknown_always_poisons :
    stepPeChunkCommit .Sealed .BridgeEffectUnknown = { valid := true, next := .Poisoned } := by
  decide

theorem bridge_pre_failed_is_retryable_not_poisoned :
    stepPeChunkCommit .Sealed .BridgePreFailed = { valid := true, next := .Retryable } := by
  decide

theorem bridge_accepted_returns_idle :
    stepPeChunkCommit .Sealed .BridgeAccepted = { valid := true, next := .Idle } := by
  decide

/-- Axis 3 (`pePerfElapsedNs`): 64-bit Euclidean split avoiding 80-bit x87 `long double`
    on `i686` computes the exact same integer quotient as `(delta * nsPerSec) / freq`. -/
theorem pe_perf_elapsed_ns_split_exact (delta freq nsPerSec : Nat) (hFreq : 0 < freq) :
    (delta / freq) * nsPerSec + ((delta % freq) * nsPerSec) / freq =
      (delta * nsPerSec) / freq := by
  have hSplit : delta * nsPerSec = (delta % freq) * nsPerSec + freq * ((delta / freq) * nsPerSec) := by
    have h := Nat.div_add_mod delta freq
    calc
      delta * nsPerSec = (freq * (delta / freq) + delta % freq) * nsPerSec := by rw [h]
      _ = freq * (delta / freq) * nsPerSec + (delta % freq) * nsPerSec := Nat.add_mul ..
      _ = (delta % freq) * nsPerSec + freq * ((delta / freq) * nsPerSec) := by
        rw [Nat.add_comm, Nat.mul_assoc]
  rw [hSplit, Nat.add_mul_div_left _ _ hFreq]
  exact Nat.add_comm _ _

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

/-! ## F-REC-1.4: Single Top-Level ST/MT Synchronization Boundary (spec-proved)

Refines `F-REC-1.3` by proving that routing every public PE entry point
(`deviceOp`, `createOp`, `childOp`) through a single top-level boundary keeps
ST mode lock-free (`lockDepth = 0`), keeps MT mode strictly single-depth
(`lockDepth = 1`) on a non-recursive mutex, preserves `legacyGuardSatisfied`
without touching the leaf `resourceRegistryMutex_` depth, and refutes nested
internal re-acquisition. -/

inductive SyncBoundaryMode where
  | st
  | mt
  deriving DecidableEq, Repr

inductive CoreCallKind where
  | deviceOp
  | createOp
  | childOp
  deriving DecidableEq, Repr

structure SyncBoundaryState where
  mode : SyncBoundaryMode
  lockDepth : Nat
  reentryCount : Nat
  registryDepth : Nat
  topLevelActive : Bool
  deriving DecidableEq, Repr

def initSyncBoundary (mode : SyncBoundaryMode) : SyncBoundaryState :=
  { mode := mode
    lockDepth := 0
    reentryCount := 0
    registryDepth := 0
    topLevelActive := false }

def stepSyncEnter (s : SyncBoundaryState) (_k : CoreCallKind) : SyncBoundaryState :=
  if s.topLevelActive then
    { s with reentryCount := s.reentryCount + 1 }
  else
    match s.mode with
    | .st => { s with topLevelActive := true }
    | .mt => { s with topLevelActive := true, lockDepth := s.lockDepth + 1 }

def stepSyncLeave (s : SyncBoundaryState) : SyncBoundaryState :=
  if s.topLevelActive then
    match s.mode with
    | .st => { s with topLevelActive := false }
    | .mt => { s with topLevelActive := false, lockDepth := s.lockDepth - 1 }
  else
    s

def buggyInternalReacquire (s : SyncBoundaryState) : SyncBoundaryState :=
  match s.mode with
  | .st => { s with reentryCount := s.reentryCount + 1 }
  | .mt => { s with lockDepth := s.lockDepth + 1, reentryCount := s.reentryCount + 1 }

def legacyGuardSatisfied (s : SyncBoundaryState) : Bool :=
  match s.mode with
  | .st => s.lockDepth == 0 && s.reentryCount == 0
  | .mt =>
      if s.topLevelActive then
        s.lockDepth == 1 && s.reentryCount == 0
      else
        s.lockDepth == 0 && s.reentryCount == 0

theorem top_level_st_zero_lock_and_zero_reentry (k : CoreCallKind) :
    let s0 := initSyncBoundary .st
    let s1 := stepSyncEnter s0 k
    let s2 := stepSyncLeave s1
    s1.topLevelActive = true ∧
    s1.lockDepth = 0 ∧
    s1.reentryCount = 0 ∧
    s2 = s0 := by
  cases k <;> exact ⟨rfl, rfl, rfl, rfl⟩

theorem top_level_mt_exact_single_depth_no_reentry (k : CoreCallKind) :
    let s0 := initSyncBoundary .mt
    let s1 := stepSyncEnter s0 k
    let s2 := stepSyncLeave s1
    s1.topLevelActive = true ∧
    s1.lockDepth = 1 ∧
    s1.reentryCount = 0 ∧
    s2 = s0 := by
  cases k <;> exact ⟨rfl, rfl, rfl, rfl⟩

theorem top_level_boundary_refines_legacy_guard
    (mode : SyncBoundaryMode) (k : CoreCallKind) (reg : Nat) :
    let s0 := { initSyncBoundary mode with registryDepth := reg }
    let s1 := stepSyncEnter s0 k
    let s2 := stepSyncLeave s1
    legacyGuardSatisfied s0 = true ∧
    legacyGuardSatisfied s1 = true ∧
    legacyGuardSatisfied s2 = true ∧
    s1.registryDepth = reg ∧
    s2.registryDepth = reg := by
  cases mode <;> cases k <;> simp [initSyncBoundary, stepSyncEnter, stepSyncLeave,
    legacyGuardSatisfied]

theorem buggy_internal_core_reacquire_deadlocks_nonrecursive_refuted :
    let s1 := stepSyncEnter (initSyncBoundary .mt) .childOp
    let sBad := buggyInternalReacquire s1
    sBad.lockDepth = 2 ∧
    sBad.reentryCount = 1 ∧
    legacyGuardSatisfied sBad = false := by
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

/-! ## Cached Child Lock Mode & IEEE-754 Half-to-Float Bit Conversion

Proves that caching the immutable `recorderLockRequired_` flag on child COM
wrappers preserves ST zero-lock / MT single-depth semantics (`F-REC-1.4`), and
that pure bit-manipulation binary16→binary32 exponent mapping produces exact
IEEE-754 ranges without `std::ldexp` / x87 instructions. -/

def halfToFloatExp32 (exp5 mant10 clzMant : Nat) : Nat :=
  if exp5 == 0 then
    if mant10 == 0 then 0 else 113 - (clzMant - 21)
  else if exp5 == 31 then
    255
  else
    exp5 + 112

theorem child_cached_lock_mode_sound (mode : SyncBoundaryMode) :
    let lockRequired := mode == .mt
    let s0 := initSyncBoundary mode
    let s1 := stepSyncEnter s0 .childOp
    let s2 := stepSyncLeave s1
    legacyGuardSatisfied s0 = true ∧
    legacyGuardSatisfied s1 = true ∧
    legacyGuardSatisfied s2 = true ∧
    (lockRequired = false → s1.lockDepth = 0 ∧ s1.reentryCount = 0) ∧
    (lockRequired = true → s1.lockDepth = 1 ∧ s1.reentryCount = 0) := by
  cases mode <;> simp [initSyncBoundary, stepSyncEnter, stepSyncLeave, legacyGuardSatisfied]

theorem vertex_half_to_float_ieee_bits_sound
    (exp5 mant10 clzMant : Nat) :
    (exp5 = 0 ∧ mant10 = 0 → halfToFloatExp32 exp5 mant10 clzMant = 0) ∧
    (exp5 = 0 ∧ 1 ≤ mant10 ∧ 22 ≤ clzMant ∧ clzMant ≤ 31 →
      103 ≤ halfToFloatExp32 exp5 mant10 clzMant ∧
      halfToFloatExp32 exp5 mant10 clzMant ≤ 112) ∧
    (1 ≤ exp5 ∧ exp5 ≤ 30 →
      113 ≤ halfToFloatExp32 exp5 mant10 clzMant ∧
      halfToFloatExp32 exp5 mant10 clzMant ≤ 142) ∧
    (exp5 = 31 → halfToFloatExp32 exp5 mant10 clzMant = 255) := by
  refine ⟨?_, ?_, ?_, ?_⟩
  · rintro ⟨rfl, rfl⟩; rfl
  · rintro ⟨rfl, hMant, hLo, hHi⟩
    have hNe : mant10 ≠ 0 := by omega
    simp only [halfToFloatExp32, beq_self_eq_true, ↓reduceIte, beq_false_of_ne hNe,
      Bool.false_eq_true]
    omega
  · rintro ⟨hLo, hHi⟩
    have hNe0 : exp5 ≠ 0 := by omega
    have hNe31 : exp5 ≠ 31 := by omega
    simp only [halfToFloatExp32, beq_false_of_ne hNe0, beq_false_of_ne hNe31,
      Bool.false_eq_true, ↓reduceIte]
    omega
  · rintro rfl; rfl

/-! ## F-REC-1.6: Unified `PeVtableRegistry` & Immutable ST/MT Dual-Vtable Dispatch

Proves that construction-time immutable ST/MT vtable selection is a bijection
matching `SyncBoundaryMode`, keeps ST pure/payload hot entries within
`.textnv` (`effectAllowsTextNv = true`), preserves `F-REC-1.4`'s
`legacyGuardSatisfied` across device/create/child calls, guarantees monotonic
once-only publication in `PeVtableRegistry`, and refutes dispatching `stVtable`
under MT mode. -/

inductive VtableDispatchKind where
  | stVtable
  | mtVtable
  deriving DecidableEq, Repr

def selectDeviceVtable (mode : SyncBoundaryMode) : VtableDispatchKind :=
  match mode with
  | .st => .stVtable
  | .mt => .mtVtable

def vtableDispatchEffect (v : VtableDispatchKind) : PeMemoryEffect :=
  match v with
  | .stVtable => .ringPayload
  | .mtVtable => .concurrentRmw

def publishVtableSlot (cur next : Nat) : Nat :=
  if cur == 0 then next else cur

def vtableMatchesMode (mode : SyncBoundaryMode) (v : VtableDispatchKind) : Bool :=
  selectDeviceVtable mode == v

theorem dual_vtable_selection_bijection (m1 m2 : SyncBoundaryMode) :
    (selectDeviceVtable m1 = selectDeviceVtable m2 ↔ m1 = m2) ∧
    (∀ v : VtableDispatchKind, ∃ m : SyncBoundaryMode, selectDeviceVtable m = v) := by
  refine ⟨by cases m1 <;> cases m2 <;> decide, ?_⟩
  intro v
  cases v
  · exact ⟨.st, rfl⟩
  · exact ⟨.mt, rfl⟩

theorem dual_vtable_st_is_non_volatile :
    effectAllowsTextNv (vtableDispatchEffect (selectDeviceVtable .st)) = true ∧
    effectAllowsTextNv (vtableDispatchEffect (selectDeviceVtable .mt)) = false := by
  decide

theorem dual_vtable_dispatch_preserves_sync_boundary
    (mode : SyncBoundaryMode) (k : CoreCallKind) :
    let v := selectDeviceVtable mode
    let s0 := initSyncBoundary mode
    let s1 := stepSyncEnter s0 k
    let s2 := stepSyncLeave s1
    vtableMatchesMode mode v = true ∧
    legacyGuardSatisfied s0 = true ∧
    legacyGuardSatisfied s1 = true ∧
    legacyGuardSatisfied s2 = true ∧
    (v = .stVtable → s1.lockDepth = 0 ∧ s1.reentryCount = 0) ∧
    (v = .mtVtable → s1.lockDepth = 1 ∧ s1.reentryCount = 0) := by
  cases mode <;> cases k <;> simp [selectDeviceVtable, vtableMatchesMode, initSyncBoundary,
    stepSyncEnter, stepSyncLeave, legacyGuardSatisfied]

theorem vtable_registry_slot_monotonic (cur a b : Nat) (ha : a ≠ 0) :
    let s1 := publishVtableSlot 0 a
    let s2 := publishVtableSlot s1 b
    publishVtableSlot cur 0 = cur ∧
    s1 = a ∧
    s2 = s1 := by
  have hNe : (a == 0) = false := beq_false_of_ne ha
  refine ⟨?_, ?_, ?_⟩
  · by_cases h : cur = 0 <;> simp [publishVtableSlot, h]
  · simp [publishVtableSlot]
  · simp [publishVtableSlot, hNe]

theorem buggy_st_vtable_under_mt_mode_refuted :
    vtableMatchesMode .mt .stVtable = false ∧
    vtableMatchesMode .st .mtVtable = false ∧
    vtableDispatchEffect .stVtable ≠ vtableDispatchEffect .mtVtable := by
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

end Dxmt9Semantics.PeRecorder
