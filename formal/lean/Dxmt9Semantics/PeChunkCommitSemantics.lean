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


/-! ## IEEE-754 Half-to-Float Bit Conversion (x87-free i686 arithmetic) -/

def halfToFloatExp32 (exp5 mant10 clzMant : Nat) : Nat :=
  if exp5 == 0 then
    if mant10 == 0 then 0 else 113 - (clzMant - 21)
  else if exp5 == 31 then
    255
  else
    exp5 + 112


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


end Dxmt9Semantics.PeRecorder
