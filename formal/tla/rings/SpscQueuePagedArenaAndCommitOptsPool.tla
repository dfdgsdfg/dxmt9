---- MODULE SpscQueuePagedArenaAndCommitOptsPool ----
EXTENDS Naturals

\* Formal safety model for DXMT9 Phase 1 lock-free/zero-alloc subsystems:
\*  1) Lock-free SPSC DirectEncodeQueue (`dxmt9_direct_encode_queue.hpp/.cpp`):
\*     - Producer publishes `spscTail` (release) and checks `consumerWaitingAtomic_`
\*       (seq_cst Dekker check) to wake a sleeping consumer.
\*     - Consumer marks `consumerWaitingAtomic_ = true` (seq_cst) and re-checks
\*       `spscHead < spscTail` before blocking so no wakeup is ever lost.
\*  2) Paged Lock-Free Generation-Tagged HandleArena (`dxmt9_resource_pool.hpp`):
\*     - Writers initialize slot `record` before release-storing `Slot::tag` with
\*       `liveBit = 1` so wait-free `find()` / `findCached()` readers never observe
\*       an uninitialized record or stale generation ABA.
\*  3) Reusable Pooled MTL4CommitOptions + Feedback Block (`dxmt9_metal4_backend.mm`):
\*     - A pooled `feedbackCommitOptions_[idx]` slot is only acquired when its
\*       `feedbackPool_[idx].inUse` bit transitions `0 -> 1` and is only released
\*       back to `0` after the GPU feedback handler completes its callback.

CONSTANTS
  MaxSteps,
  FaultSkipDekkerWakeup,
  FaultPublishBeforeInit,
  FaultReuseInFlightCommitOpts

ASSUME MaxSteps \in Nat /\ MaxSteps >= 1
ASSUME FaultSkipDekkerWakeup \in BOOLEAN
ASSUME FaultPublishBeforeInit \in BOOLEAN
ASSUME FaultReuseInFlightCommitOpts \in BOOLEAN

OptSlots == {1, 2}

VARIABLES
  spscHead,
  spscTail,
  prodPendingNotify,
  consState,
  consumerSleeping,
  slotInit,
  slotLive,
  slotGen,
  optInFlight,
  optOwners,
  stepCount,
  uninitReadFault,
  commitOptsOverwriteFault

vars == <<spscHead, spscTail, prodPendingNotify, consState, consumerSleeping,
          slotInit, slotLive, slotGen, optInFlight, optOwners, stepCount,
          uninitReadFault, commitOptsOverwriteFault>>

TypeInvariant ==
  /\ spscHead \in 0..MaxSteps
  /\ spscTail \in 0..MaxSteps
  /\ spscHead <= spscTail
  /\ prodPendingNotify \in BOOLEAN
  /\ consState \in {"Active", "Checking", "Asleep"}
  /\ consumerSleeping \in BOOLEAN
  /\ slotInit \in BOOLEAN
  /\ slotLive \in BOOLEAN
  /\ slotGen \in 1..3
  /\ optInFlight \in [OptSlots -> BOOLEAN]
  /\ optOwners \in [OptSlots -> 0..2]
  /\ stepCount \in 0..MaxSteps
  /\ uninitReadFault \in BOOLEAN
  /\ commitOptsOverwriteFault \in BOOLEAN

Init ==
  /\ spscHead = 0
  /\ spscTail = 0
  /\ prodPendingNotify = FALSE
  /\ consState = "Active"
  /\ consumerSleeping = FALSE
  /\ slotInit = FALSE
  /\ slotLive = FALSE
  /\ slotGen = 1
  /\ optInFlight = [s \in OptSlots |-> FALSE]
  /\ optOwners = [s \in OptSlots |-> 0]
  /\ stepCount = 0
  /\ uninitReadFault = FALSE
  /\ commitOptsOverwriteFault = FALSE

\* 1) Lock-free SPSC producer & consumer Dekker protocol.
SpscProducerPublish ==
  /\ stepCount < MaxSteps
  /\ ~prodPendingNotify
  /\ spscTail - spscHead < 2
  /\ spscTail < MaxSteps
  /\ spscTail' = spscTail + 1
  /\ prodPendingNotify' = TRUE
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<spscHead, consState, consumerSleeping, slotInit, slotLive,
                 slotGen, optInFlight, optOwners, uninitReadFault, commitOptsOverwriteFault>>

SpscProducerNotifyCheck ==
  /\ stepCount < MaxSteps
  /\ prodPendingNotify
  /\ prodPendingNotify' = FALSE
  /\ IF consumerSleeping /\ ~FaultSkipDekkerWakeup THEN
       /\ consState' = "Active"
       /\ consumerSleeping' = FALSE
     ELSE
       /\ UNCHANGED <<consState, consumerSleeping>>
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<spscHead, spscTail, slotInit, slotLive, slotGen,
                 optInFlight, optOwners, uninitReadFault, commitOptsOverwriteFault>>

SpscConsumerPrepareSleep ==
  /\ stepCount < MaxSteps
  /\ consState = "Active"
  /\ spscHead = spscTail
  /\ consState' = "Checking"
  /\ consumerSleeping' = TRUE
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<spscHead, spscTail, prodPendingNotify, slotInit, slotLive,
                 slotGen, optInFlight, optOwners, uninitReadFault, commitOptsOverwriteFault>>

SpscConsumerDekkerRecheck ==
  /\ stepCount < MaxSteps
  /\ consState = "Checking"
  /\ IF spscHead < spscTail THEN
       /\ consState' = "Active"
       /\ consumerSleeping' = FALSE
     ELSE
       /\ consState' = "Asleep"
       /\ UNCHANGED consumerSleeping
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<spscHead, spscTail, prodPendingNotify, slotInit, slotLive,
                 slotGen, optInFlight, optOwners, uninitReadFault, commitOptsOverwriteFault>>

SpscConsumerDequeue ==
  /\ stepCount < MaxSteps
  /\ consState = "Active"
  /\ spscHead < spscTail
  /\ spscHead' = spscHead + 1
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<spscTail, prodPendingNotify, consState, consumerSleeping,
                 slotInit, slotLive, slotGen, optInFlight, optOwners,
                 uninitReadFault, commitOptsOverwriteFault>>

\* 2) Paged Lock-Free HandleArena publish-after-init vs fault.
ArenaInsertSlot ==
  /\ stepCount < MaxSteps
  /\ ~slotLive
  /\ ~slotInit
  /\ IF FaultPublishBeforeInit THEN
       \* Fault: publishes liveBit=1 before initializing record payload.
       /\ slotLive' = TRUE
       /\ UNCHANGED slotInit
     ELSE
       /\ slotInit' = TRUE
       /\ slotLive' = TRUE
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<spscHead, spscTail, prodPendingNotify, consState,
                 consumerSleeping, slotGen, optInFlight, optOwners,
                 uninitReadFault, commitOptsOverwriteFault>>

ArenaLockFreeFind ==
  /\ stepCount < MaxSteps
  /\ slotLive
  /\ uninitReadFault' = (uninitReadFault \/ ~slotInit)
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<spscHead, spscTail, prodPendingNotify, consState,
                 consumerSleeping, slotInit, slotLive, slotGen,
                 optInFlight, optOwners, commitOptsOverwriteFault>>

ArenaRetireAndBumpGen ==
  /\ stepCount < MaxSteps
  /\ slotLive
  /\ slotInit
  /\ slotLive' = FALSE
  /\ slotInit' = FALSE
  /\ slotGen' = IF slotGen < 3 THEN slotGen + 1 ELSE 1
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<spscHead, spscTail, prodPendingNotify, consState,
                 consumerSleeping, optInFlight, optOwners,
                 uninitReadFault, commitOptsOverwriteFault>>

\* 3) Pooled MTL4CommitOptions + Feedback Block lifecycle.
CommitAcquireOpts(s) ==
  /\ stepCount < MaxSteps
  /\ IF ~optInFlight[s] THEN
       /\ optInFlight' = [optInFlight EXCEPT ![s] = TRUE]
       /\ optOwners' = [optOwners EXCEPT ![s] = optOwners[s] + 1]
       /\ UNCHANGED commitOptsOverwriteFault
     ELSE IF FaultReuseInFlightCommitOpts /\ optOwners[s] < 2 THEN
       /\ optOwners' = [optOwners EXCEPT ![s] = optOwners[s] + 1]
       /\ commitOptsOverwriteFault' = TRUE
       /\ UNCHANGED optInFlight
     ELSE
       FALSE
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<spscHead, spscTail, prodPendingNotify, consState,
                 consumerSleeping, slotInit, slotLive, slotGen,
                 uninitReadFault>>

FeedbackReleaseOpts(s) ==
  /\ stepCount < MaxSteps
  /\ optInFlight[s]
  /\ optInFlight' = [optInFlight EXCEPT ![s] = FALSE]
  /\ optOwners' = [optOwners EXCEPT ![s] = IF optOwners[s] > 0 THEN optOwners[s] - 1 ELSE 0]
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<spscHead, spscTail, prodPendingNotify, consState,
                 consumerSleeping, slotInit, slotLive, slotGen,
                 uninitReadFault, commitOptsOverwriteFault>>

DoneStutter ==
  /\ stepCount = MaxSteps
  /\ UNCHANGED vars

Next ==
  \/ SpscProducerPublish
  \/ SpscProducerNotifyCheck
  \/ SpscConsumerPrepareSleep
  \/ SpscConsumerDekkerRecheck
  \/ SpscConsumerDequeue
  \/ ArenaInsertSlot
  \/ ArenaLockFreeFind
  \/ ArenaRetireAndBumpGen
  \/ \E s \in OptSlots : CommitAcquireOpts(s)
  \/ \E s \in OptSlots : FeedbackReleaseOpts(s)
  \/ DoneStutter

Spec == Init /\ [][Next]_vars

\* Safety Invariants
NoLostConsumerWakeup ==
  ~(consState = "Asleep" /\ ~prodPendingNotify /\ spscHead < spscTail)

NoUninitializedRead ==
  ~uninitReadFault

NoInFlightCommitOptsOverwrite ==
  \A s \in OptSlots : optOwners[s] <= 1

====
