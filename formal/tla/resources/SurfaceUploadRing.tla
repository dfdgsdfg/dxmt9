---- MODULE SurfaceUploadRing ----
(*
 * Safety model for DXMT9 Phase 2 Epic 3: Surface/Texture Lock Upload Offload Ring.
 *
 * Models:
 *  - PE-side per-subresource lock (`subState = "Locked"`) acquiring a low-4GB
 *    shadow allocation from the bounded pool (`poolUsed <= MaxBudget`).
 *  - Zero-copy unlock offload (`PeUnlockOffload`) transferring shadow ownership
 *    from PE to the queued `DirectTextureUploadTask` ("Task") on the FIFO
 *    DirectEncodeQueue, advancing `cpuEpoch[s]` without blocking PE.
 *  - Subsequent re-lock of the same subresource (`PeLock`) waiting until
 *    `subState[s] = "Idle"` (WaitSubresource barrier) before acquiring a shadow.
 *  - Strict FIFO execution on the encode worker so every `Draw` sees
 *    `gpuEpoch[s] >= ver` (`NoStaleDrawRead`).
 *  - Fail-stop / shutdown draining of unexecuted tasks with RAII cleanup
 *    (`ShutdownUnblocksWaiters`, `NoShadowLeakAfterDrain`).
 *
 * Counterexamples:
 *  - SkipLockWait = TRUE: skips WaitSubresource on re-lock -> PE mutates
 *    subresource concurrently with in-flight offload task ->
 *    `NoConcurrentSubresourceAccess` violated.
 *  - SkipRaiiCleanup = TRUE: fail-stop drains queue without RAII task destructor
 *    cleanup -> leaks shadow block / leaves `subState = "UploadQueued"` ->
 *    `ShutdownUnblocksWaiters` violated.
 *)
EXTENDS Naturals, Sequences

CONSTANTS
  Subs,
  MaxBudget,
  MaxVersion,
  MaxQueue,
  SkipLockWait,
  SkipRaiiCleanup

ASSUME MaxBudget \in Nat /\ MaxBudget >= 1
ASSUME MaxVersion \in Nat /\ MaxVersion >= 1
ASSUME MaxQueue \in Nat /\ MaxQueue >= 1
ASSUME SkipLockWait \in BOOLEAN
ASSUME SkipRaiiCleanup \in BOOLEAN

VARIABLES
  subState,
  cpuEpoch,
  gpuEpoch,
  shadowOwner,
  poolUsed,
  queue,
  failStop,
  drawnOk,
  peLocked

vars == <<subState, cpuEpoch, gpuEpoch, shadowOwner, poolUsed, queue,
          failStop, drawnOk, peLocked>>

TypeInvariant ==
  /\ subState \in [Subs -> {"Idle", "Locked", "UploadQueued"}]
  /\ cpuEpoch \in [Subs -> 0..MaxVersion]
  /\ gpuEpoch \in [Subs -> 0..MaxVersion]
  /\ shadowOwner \in [Subs -> {"Pool", "PE", "Task"}]
  /\ poolUsed \in 0..MaxBudget
  /\ Len(queue) <= MaxQueue
  /\ failStop \in BOOLEAN
  /\ drawnOk \in BOOLEAN
  /\ peLocked \in [Subs -> BOOLEAN]

Init ==
  /\ subState = [s \in Subs |-> "Idle"]
  /\ cpuEpoch = [s \in Subs |-> 0]
  /\ gpuEpoch = [s \in Subs |-> 0]
  /\ shadowOwner = [s \in Subs |-> "Pool"]
  /\ poolUsed = 0
  /\ queue = <<>>
  /\ failStop = FALSE
  /\ drawnOk = TRUE
  /\ peLocked = [s \in Subs |-> FALSE]

PeLock(s) ==
  /\ s \in Subs
  /\ ~failStop
  /\ subState[s] # "Locked"
  /\ \/ /\ subState[s] = "Idle"
        /\ poolUsed < MaxBudget
        /\ subState' = [subState EXCEPT ![s] = "Locked"]
        /\ shadowOwner' = [shadowOwner EXCEPT ![s] = "PE"]
        /\ poolUsed' = poolUsed + 1
        /\ peLocked' = [peLocked EXCEPT ![s] = TRUE]
     \/ /\ SkipLockWait
        /\ subState[s] = "UploadQueued"
        \* Injected bug: PE acquires a second concurrent access while an offload task owns s.
        /\ peLocked' = [peLocked EXCEPT ![s] = TRUE]
        /\ UNCHANGED <<subState, shadowOwner, poolUsed>>
  /\ UNCHANGED <<cpuEpoch, gpuEpoch, queue, failStop, drawnOk>>

PeUnlockOffload(s) ==
  /\ s \in Subs
  /\ ~failStop
  /\ subState[s] = "Locked"
  /\ Len(queue) < MaxQueue
  /\ cpuEpoch[s] < MaxVersion
  /\ shadowOwner[s] = "PE"
  /\ subState' = [subState EXCEPT ![s] = "UploadQueued"]
  /\ shadowOwner' = [shadowOwner EXCEPT ![s] = "Task"]
  /\ cpuEpoch' = [cpuEpoch EXCEPT ![s] = @ + 1]
  /\ queue' = Append(queue, [kind |-> "Upload", sub |-> s, ver |-> cpuEpoch[s] + 1])
  /\ peLocked' = [peLocked EXCEPT ![s] = FALSE]
  /\ UNCHANGED <<gpuEpoch, poolUsed, failStop, drawnOk>>

PeEnqueueDraw(s) ==
  /\ s \in Subs
  /\ ~failStop
  /\ subState[s] # "Locked"
  /\ Len(queue) < MaxQueue
  /\ queue' = Append(queue, [kind |-> "Draw", sub |-> s, ver |-> cpuEpoch[s]])
  /\ UNCHANGED <<subState, cpuEpoch, gpuEpoch, shadowOwner, poolUsed, failStop,
                 drawnOk, peLocked>>

WorkerExecuteHead ==
  /\ ~failStop
  /\ Len(queue) > 0
  /\ LET h == Head(queue) IN
     /\ queue' = Tail(queue)
     /\ IF h.kind = "Upload" THEN
          /\ gpuEpoch' = [gpuEpoch EXCEPT ![h.sub] = h.ver]
          /\ IF shadowOwner[h.sub] = "Task" THEN
               /\ shadowOwner' = [shadowOwner EXCEPT ![h.sub] = "Pool"]
               /\ poolUsed' = poolUsed - 1
             ELSE
               UNCHANGED <<shadowOwner, poolUsed>>
          /\ IF subState[h.sub] = "UploadQueued" THEN
               subState' = [subState EXCEPT ![h.sub] = "Idle"]
             ELSE
               UNCHANGED subState
          /\ UNCHANGED drawnOk
        ELSE
          /\ IF gpuEpoch[h.sub] < h.ver THEN
               drawnOk' = FALSE
             ELSE
               UNCHANGED drawnOk
          /\ UNCHANGED <<subState, gpuEpoch, shadowOwner, poolUsed>>
  /\ UNCHANGED <<cpuEpoch, failStop, peLocked>>

EnterFailStop ==
  /\ ~failStop
  /\ failStop' = TRUE
  /\ UNCHANGED <<subState, cpuEpoch, gpuEpoch, shadowOwner, poolUsed, queue,
                 drawnOk, peLocked>>

DrainOnFailStop ==
  /\ failStop
  /\ Len(queue) > 0
  /\ LET h == Head(queue) IN
     /\ queue' = Tail(queue)
     /\ IF h.kind = "Upload" /\ ~SkipRaiiCleanup THEN
          /\ IF shadowOwner[h.sub] = "Task" THEN
               /\ shadowOwner' = [shadowOwner EXCEPT ![h.sub] = "Pool"]
               /\ poolUsed' = poolUsed - 1
             ELSE
               UNCHANGED <<shadowOwner, poolUsed>>
          /\ IF subState[h.sub] = "UploadQueued" THEN
               subState' = [subState EXCEPT ![h.sub] = "Idle"]
             ELSE
               UNCHANGED subState
        ELSE
          UNCHANGED <<subState, shadowOwner, poolUsed>>
  /\ UNCHANGED <<cpuEpoch, gpuEpoch, failStop, drawnOk, peLocked>>

PeAbortLockedOnFailStop(s) ==
  /\ s \in Subs
  /\ failStop
  /\ subState[s] = "Locked"
  /\ subState' = [subState EXCEPT ![s] = "Idle"]
  /\ IF shadowOwner[s] = "PE" THEN
       /\ shadowOwner' = [shadowOwner EXCEPT ![s] = "Pool"]
       /\ poolUsed' = poolUsed - 1
     ELSE
       UNCHANGED <<shadowOwner, poolUsed>>
  /\ peLocked' = [peLocked EXCEPT ![s] = FALSE]
  /\ UNCHANGED <<cpuEpoch, gpuEpoch, queue, failStop, drawnOk>>

TerminalStutter ==
  /\ failStop
  /\ queue = <<>>
  /\ \A s \in Subs : subState[s] # "Locked"
  /\ UNCHANGED vars

Next ==
  \/ \E s \in Subs : PeLock(s)
  \/ \E s \in Subs : PeUnlockOffload(s)
  \/ \E s \in Subs : PeEnqueueDraw(s)
  \/ WorkerExecuteHead
  \/ EnterFailStop
  \/ DrainOnFailStop
  \/ \E s \in Subs : PeAbortLockedOnFailStop(s)
  \/ TerminalStutter

Spec == Init /\ [][Next]_vars

NoStaleDrawRead == drawnOk = TRUE

NoConcurrentSubresourceAccess ==
  \A s \in Subs : ~(peLocked[s] /\ (subState[s] = "UploadQueued" \/ shadowOwner[s] = "Task"))

BoundedLow4GBBudget == poolUsed <= MaxBudget

NoShadowLeakAfterDrain ==
  (queue = <<>> /\ \A s \in Subs : subState[s] = "Idle") =>
    (poolUsed = 0 /\ \A s \in Subs : shadowOwner[s] = "Pool")

ShutdownUnblocksWaiters ==
  (failStop /\ queue = <<>>) => \A s \in Subs : subState[s] # "UploadQueued"

====
