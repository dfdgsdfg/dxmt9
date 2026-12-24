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

end Dxmt9Semantics.PeRecorder
