-- SPDX-License-Identifier: LGPL-2.1-or-later
-- ProgressLedgerSemantics.lean: Pure formal specification for monotonic
-- watermark advancement and fail-stop rebase across DirectEncodeQueue,
-- CommandQueue, and shared PE<->Unix progress rings (Stage 1-B2).

namespace Dxmt9Semantics.ProgressLedger

def advanceWatermarkMonotonic (cur target : Nat) : Nat :=
  if cur >= target then cur else target

structure QueueFailStopRebaseResult where
  newCompletedSeq : Nat
  newPresentCompletedSeq : Nat
  newDirectEncodedSeq : Nat
  newCompletedPresentOrdinal : Nat
  newEncodedOrdinal : Nat
  newNextExecuteOrdinal : Nat
  newSpscHead : Nat
  newSpscTail : Nat
  deriving Repr, DecidableEq

def computeQueueFailStopRebase
    (curCompletedSeq curPresentCompletedSeq curDirectEncodedSeq curCompletedPresentOrd
     lastAdmittedSeq lastAdmittedOrd lastPresentOrd : Nat) : QueueFailStopRebaseResult :=
  { newCompletedSeq := advanceWatermarkMonotonic curCompletedSeq lastAdmittedSeq
  , newPresentCompletedSeq := advanceWatermarkMonotonic curPresentCompletedSeq lastAdmittedSeq
  , newDirectEncodedSeq := advanceWatermarkMonotonic curDirectEncodedSeq lastAdmittedSeq
  , newCompletedPresentOrdinal := advanceWatermarkMonotonic curCompletedPresentOrd lastPresentOrd
  , newEncodedOrdinal := lastAdmittedOrd
  , newNextExecuteOrdinal := lastAdmittedOrd + 1
  , newSpscHead := lastAdmittedOrd
  , newSpscTail := lastAdmittedOrd }

structure SharedRingRebaseResult where
  newConsumerSeq : Nat
  newCompletedProducerSeq : Nat
  newRequestedFlushSeq : Nat
  newCompletedPresentOrdinal : Nat
  newUploadConsumerCursor : Nat
  newConstGpuCompletedCursor : Nat
  deriving Repr, DecidableEq

def computeSharedRingRebase
    (cmdProducerSeq cmdProducerPresentOrd uploadProducerCursor constProducerCursor : Nat) :
    SharedRingRebaseResult :=
  { newConsumerSeq := cmdProducerSeq
  , newCompletedProducerSeq := cmdProducerSeq
  , newRequestedFlushSeq := cmdProducerSeq
  , newCompletedPresentOrdinal := cmdProducerPresentOrd
  , newUploadConsumerCursor := uploadProducerCursor
  , newConstGpuCompletedCursor := constProducerCursor }

theorem advanceWatermarkMonotonic_ge_left (cur target : Nat) :
    cur ≤ advanceWatermarkMonotonic cur target := by
  unfold advanceWatermarkMonotonic
  split <;> omega

theorem advanceWatermarkMonotonic_ge_right (cur target : Nat) :
    target ≤ advanceWatermarkMonotonic cur target := by
  unfold advanceWatermarkMonotonic
  split <;> omega

theorem advanceWatermarkMonotonic_idempotent (cur target : Nat) :
    advanceWatermarkMonotonic (advanceWatermarkMonotonic cur target) target =
      advanceWatermarkMonotonic cur target := by
  by_cases h : cur ≥ target <;> simp [advanceWatermarkMonotonic, h]

theorem computeQueueFailStopRebase_monotonic
    (curCompletedSeq curPresentCompletedSeq curDirectEncodedSeq curCompletedPresentOrd
     lastAdmittedSeq lastAdmittedOrd lastPresentOrd : Nat) :
    let r := computeQueueFailStopRebase
      curCompletedSeq curPresentCompletedSeq curDirectEncodedSeq curCompletedPresentOrd
      lastAdmittedSeq lastAdmittedOrd lastPresentOrd
    curCompletedSeq ≤ r.newCompletedSeq ∧
    lastAdmittedSeq ≤ r.newCompletedSeq ∧
    curPresentCompletedSeq ≤ r.newPresentCompletedSeq ∧
    lastAdmittedSeq ≤ r.newPresentCompletedSeq ∧
    curDirectEncodedSeq ≤ r.newDirectEncodedSeq ∧
    lastAdmittedSeq ≤ r.newDirectEncodedSeq ∧
    curCompletedPresentOrd ≤ r.newCompletedPresentOrdinal ∧
    lastPresentOrd ≤ r.newCompletedPresentOrdinal := by
  dsimp [computeQueueFailStopRebase]
  refine ⟨advanceWatermarkMonotonic_ge_left _ _, advanceWatermarkMonotonic_ge_right _ _,
    advanceWatermarkMonotonic_ge_left _ _, advanceWatermarkMonotonic_ge_right _ _,
    advanceWatermarkMonotonic_ge_left _ _, advanceWatermarkMonotonic_ge_right _ _,
    advanceWatermarkMonotonic_ge_left _ _, advanceWatermarkMonotonic_ge_right _ _⟩

theorem computeQueueFailStopRebase_spsc_drained
    (curCompletedSeq curPresentCompletedSeq curDirectEncodedSeq curCompletedPresentOrd
     lastAdmittedSeq lastAdmittedOrd lastPresentOrd : Nat) :
    let r := computeQueueFailStopRebase
      curCompletedSeq curPresentCompletedSeq curDirectEncodedSeq curCompletedPresentOrd
      lastAdmittedSeq lastAdmittedOrd lastPresentOrd
    r.newSpscHead = r.newSpscTail ∧
    r.newEncodedOrdinal = lastAdmittedOrd ∧
    r.newNextExecuteOrdinal = lastAdmittedOrd + 1 := by
  simp [computeQueueFailStopRebase]

theorem computeQueueFailStopRebase_idempotent_on_same_admitted
    (curCompletedSeq curPresentCompletedSeq curDirectEncodedSeq curCompletedPresentOrd
     lastAdmittedSeq lastAdmittedOrd lastPresentOrd : Nat) :
    let r1 := computeQueueFailStopRebase
      curCompletedSeq curPresentCompletedSeq curDirectEncodedSeq curCompletedPresentOrd
      lastAdmittedSeq lastAdmittedOrd lastPresentOrd
    computeQueueFailStopRebase
      r1.newCompletedSeq r1.newPresentCompletedSeq r1.newDirectEncodedSeq
      r1.newCompletedPresentOrdinal lastAdmittedSeq lastAdmittedOrd lastPresentOrd = r1 := by
  simp [computeQueueFailStopRebase, advanceWatermarkMonotonic_idempotent]

theorem computeSharedRingRebase_drained
    (cmdProducerSeq cmdProducerPresentOrd uploadProducerCursor constProducerCursor : Nat) :
    let r := computeSharedRingRebase
      cmdProducerSeq cmdProducerPresentOrd uploadProducerCursor constProducerCursor
    r.newConsumerSeq = cmdProducerSeq ∧
    r.newCompletedProducerSeq = cmdProducerSeq ∧
    r.newRequestedFlushSeq = cmdProducerSeq ∧
    r.newCompletedPresentOrdinal = cmdProducerPresentOrd ∧
    r.newUploadConsumerCursor = uploadProducerCursor ∧
    r.newConstGpuCompletedCursor = constProducerCursor := by
  simp [computeSharedRingRebase]

end Dxmt9Semantics.ProgressLedger
