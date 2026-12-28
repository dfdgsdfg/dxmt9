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

end Dxmt9Semantics.PeRecorder
