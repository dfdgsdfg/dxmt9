---- MODULE SharedCommandRingDoorbell ----
(*
 * Safety model for Eventless Shared Command Ring Doorbell, Dekker Wakeup,
 * and Zero-Crossing Query Flush (D9CSharedCommandRingHeader +
 * DirectEncodeQueue::dequeueNext/dequeueNextWireChunkForDeferred +
 * ingestPendingSharedCommandSlots).
 *
 * Models:
 *  - Producer (PE): strictly FIFO slot publishing (idx = producerSeq % NumSlots)
 *    with Dekker sleep check (skip bridge doorbell when worker is awake; ring
 *    doorbell when consumerSleeping = TRUE or on explicit barriers), plus
 *    zero-crossing flush requests (requestedFlushSeq := producerSeq, ringing
 *    doorbell only if consumerSleeping = TRUE).
 *  - Consumer (Worker): FIFO ingest of [consumerSeq .. producerSeq), copies
 *    slot payload into encodeQueue and immediately releases slotState[idx] ->
 *    "Free" (so PE may reuse the slot for chunk NumSlots+1 before GPU retires
 *    chunk 1), tracks deferred open CB, acknowledges flush once
 *    consumerSeq >= requestedFlushSeq, and executes the 3-phase Dekker sleep
 *    handshake (SawEmpty -> ArmSleep -> RecheckOrSleep) checking BOTH
 *    producerSeq > consumerSeq AND requestedFlushSeq > ackFlushSeq before
 *    sleeping on condition variable.
 *  - GPU retire: drains encodeQueue in FIFO order and advances completedSeq
 *    without touching ring slots.
 *  - Barrier: buffer discard / query / Present / retainer-epoch advance, which
 *    must ingest pending slots [consumerSeq .. producerSeq) before proceeding.
 *
 * Counterexamples:
 *  - EnableDekkerRecheck = FALSE: misses publish between SawEmpty and ArmSleep
 *    -> NoLostWakeup violated.
 *  - EnableFlushDekkerRecheck = FALSE: misses zero-crossing flush request
 *    between SawEmpty and ArmSleep while deferred CB is open
 *    -> NoLostFlushWakeup violated.
 *  - RequireBarrierIngest = FALSE: barrier proceeds with consumerSeq < producerSeq
 *    -> NoBarrierBypass violated.
 *  - Reachability control: NoThirdPublishBeforeGpuRetire violated when PE
 *    publishes chunk NumSlots+1 while completedSeq = 0.
 *)
EXTENDS Naturals, Sequences

CONSTANTS EnableDekkerRecheck, EnableFlushDekkerRecheck, RequireBarrierIngest,
          EnableOpenPassLongTimeout
ASSUME EnableDekkerRecheck \in BOOLEAN
ASSUME EnableFlushDekkerRecheck \in BOOLEAN
ASSUME RequireBarrierIngest \in BOOLEAN
ASSUME EnableOpenPassLongTimeout \in BOOLEAN

NumSlots == 2
MaxSeq == 4
MaxQueue == 3
Slots == 0..(NumSlots - 1)

VARIABLES
  slotState,
  slotSeq,
  producerSeq,
  consumerSeq,
  completedSeq,
  consumerSleeping,
  doorbellPending,
  encodeQueue,
  workerPc,
  lastIngestedSeq,
  barrierSawGap,
  requestedFlushSeq,
  ackFlushSeq,
  deferredOpen,
  deferredPassOpen,
  waitPhase,
  prematureOpenPassSplit,
  backpressured,
  explicitFlushReq

vars == <<slotState, slotSeq, producerSeq, consumerSeq, completedSeq,
          consumerSleeping, doorbellPending, encodeQueue, workerPc,
          lastIngestedSeq, barrierSawGap, requestedFlushSeq, ackFlushSeq,
          deferredOpen, deferredPassOpen, waitPhase, prematureOpenPassSplit,
          backpressured, explicitFlushReq>>

Init ==
  /\ slotState = [s \in Slots |-> "Free"]
  /\ slotSeq = [s \in Slots |-> 0]
  /\ producerSeq = 0
  /\ consumerSeq = 0
  /\ completedSeq = 0
  /\ consumerSleeping = FALSE
  /\ doorbellPending = FALSE
  /\ encodeQueue = <<>>
  /\ workerPc = "Idle"
  /\ lastIngestedSeq = 0
  /\ barrierSawGap = FALSE
  /\ requestedFlushSeq = 0
  /\ ackFlushSeq = 0
  /\ deferredOpen = FALSE
  /\ deferredPassOpen = FALSE
  /\ waitPhase = "None"
  /\ prematureOpenPassSplit = FALSE
  /\ backpressured = FALSE
  /\ explicitFlushReq = FALSE

TypeOK ==
  /\ slotState \in [Slots -> {"Free", "Published"}]
  /\ slotSeq \in [Slots -> 0..MaxSeq]
  /\ producerSeq \in 0..MaxSeq
  /\ consumerSeq \in 0..MaxSeq
  /\ completedSeq \in 0..MaxSeq
  /\ completedSeq <= consumerSeq
  /\ consumerSeq <= producerSeq
  /\ consumerSleeping \in BOOLEAN
  /\ doorbellPending \in BOOLEAN
  /\ Len(encodeQueue) <= MaxQueue
  /\ workerPc \in {"Idle", "Backpressured", "SawEmpty", "ArmSleep", "Sleeping"}
  /\ lastIngestedSeq \in 0..MaxSeq
  /\ barrierSawGap \in BOOLEAN
  /\ requestedFlushSeq \in 0..MaxSeq
  /\ ackFlushSeq \in 0..MaxSeq
  /\ requestedFlushSeq <= producerSeq
  /\ ackFlushSeq <= requestedFlushSeq
  /\ deferredOpen \in BOOLEAN
  /\ deferredPassOpen \in BOOLEAN
  /\ waitPhase \in {"None", "Short", "Long"}
  /\ prematureOpenPassSplit \in BOOLEAN
  /\ backpressured \in BOOLEAN
  /\ explicitFlushReq \in BOOLEAN
  /\ ~deferredOpen => (~deferredPassOpen /\ waitPhase = "None")

PePublish ==
  /\ producerSeq < MaxSeq
  /\ LET nextSeq == producerSeq + 1
         idx == producerSeq % NumSlots
     IN /\ slotState[idx] = "Free"
        /\ slotState' = [slotState EXCEPT ![idx] = "Published"]
        /\ slotSeq' = [slotSeq EXCEPT ![idx] = nextSeq]
        /\ producerSeq' = nextSeq
        /\ doorbellPending' = (doorbellPending \/ consumerSleeping)
        /\ UNCHANGED <<consumerSeq, completedSeq, consumerSleeping, encodeQueue,
                       workerPc, lastIngestedSeq, barrierSawGap, requestedFlushSeq,
                       ackFlushSeq, deferredOpen, deferredPassOpen, waitPhase,
                       prematureOpenPassSplit, backpressured, explicitFlushReq>>

PeRequestFlush ==
  /\ producerSeq > requestedFlushSeq
  /\ requestedFlushSeq' = producerSeq
  /\ explicitFlushReq' = TRUE
  /\ doorbellPending' = (doorbellPending \/ consumerSleeping)
  /\ UNCHANGED <<slotState, slotSeq, producerSeq, consumerSeq, completedSeq,
                 consumerSleeping, encodeQueue, workerPc, lastIngestedSeq,
                 barrierSawGap, ackFlushSeq, deferredOpen, deferredPassOpen,
                 waitPhase, prematureOpenPassSplit, backpressured>>

WorkerIngest ==
  /\ workerPc = "Idle"
  /\ consumerSeq < producerSeq
  /\ Len(encodeQueue) < MaxQueue
  /\ LET nextSeq == consumerSeq + 1
         idx == consumerSeq % NumSlots
     IN /\ slotState[idx] = "Published"
        /\ slotSeq[idx] = nextSeq
        /\ encodeQueue' = Append(encodeQueue, [seq |-> nextSeq, copiedSeq |-> slotSeq[idx]])
        /\ slotState' = [slotState EXCEPT ![idx] = "Free"]
        /\ consumerSeq' = nextSeq
        /\ lastIngestedSeq' = nextSeq
        /\ deferredOpen' = TRUE
        /\ deferredPassOpen' \in BOOLEAN
        /\ waitPhase' = "None"
        /\ backpressured' = FALSE
        /\ UNCHANGED <<slotSeq, producerSeq, completedSeq, consumerSleeping,
                       doorbellPending, workerPc, barrierSawGap, requestedFlushSeq,
                       ackFlushSeq, prematureOpenPassSplit, explicitFlushReq>>

\* H3: When pending shared commands exist but encodeQueue is full, skip spin,
\* enter Backpressured state, and wait until GpuRetire frees space.
WorkerIngestBackpressure ==
  /\ workerPc = "Idle"
  /\ consumerSeq < producerSeq
  /\ Len(encodeQueue) = MaxQueue
  /\ ~backpressured
  /\ backpressured' = TRUE
  /\ workerPc' = "Backpressured"
  /\ UNCHANGED <<slotState, slotSeq, producerSeq, consumerSeq, completedSeq,
                 consumerSleeping, doorbellPending, encodeQueue,
                 lastIngestedSeq, barrierSawGap, requestedFlushSeq, ackFlushSeq,
                 deferredOpen, deferredPassOpen, waitPhase, prematureOpenPassSplit,
                 explicitFlushReq>>

WorkerBackpressureWake ==
  /\ workerPc = "Backpressured"
  /\ Len(encodeQueue) < MaxQueue
  /\ backpressured' = FALSE
  /\ workerPc' = "Idle"
  /\ UNCHANGED <<slotState, slotSeq, producerSeq, consumerSeq, completedSeq,
                 consumerSleeping, doorbellPending, encodeQueue,
                 lastIngestedSeq, barrierSawGap, requestedFlushSeq, ackFlushSeq,
                 deferredOpen, deferredPassOpen, waitPhase, prematureOpenPassSplit,
                 explicitFlushReq>>

WorkerSyncFlush ==
  /\ workerPc = "Idle"
  /\ requestedFlushSeq > ackFlushSeq
  /\ consumerSeq >= requestedFlushSeq
  /\ ackFlushSeq' = requestedFlushSeq
  /\ explicitFlushReq' = FALSE
  /\ deferredOpen' = FALSE
  /\ deferredPassOpen' = FALSE
  /\ waitPhase' = "None"
  /\ UNCHANGED <<slotState, slotSeq, producerSeq, consumerSeq, completedSeq,
                 consumerSleeping, doorbellPending, encodeQueue, workerPc,
                 lastIngestedSeq, barrierSawGap, requestedFlushSeq,
                 prematureOpenPassSplit, backpressured>>

WorkerSeeEmpty ==
  /\ workerPc = "Idle"
  /\ consumerSeq = producerSeq
  /\ ~(deferredOpen /\ requestedFlushSeq > ackFlushSeq)
  /\ workerPc' = "SawEmpty"
  /\ UNCHANGED <<slotState, slotSeq, producerSeq, consumerSeq, completedSeq,
                 consumerSleeping, doorbellPending, encodeQueue, lastIngestedSeq,
                 barrierSawGap, requestedFlushSeq, ackFlushSeq, deferredOpen,
                 deferredPassOpen, waitPhase, prematureOpenPassSplit,
                 backpressured, explicitFlushReq>>

WorkerArmSleep ==
  /\ workerPc = "SawEmpty"
  /\ consumerSleeping' = TRUE
  /\ workerPc' = "ArmSleep"
  /\ UNCHANGED <<slotState, slotSeq, producerSeq, consumerSeq, completedSeq,
                 doorbellPending, encodeQueue, lastIngestedSeq, barrierSawGap,
                 requestedFlushSeq, ackFlushSeq, deferredOpen, deferredPassOpen,
                 waitPhase, prematureOpenPassSplit, backpressured, explicitFlushReq>>

WorkerRecheckOrSleep ==
  /\ workerPc = "ArmSleep"
  /\ IF (EnableDekkerRecheck /\ producerSeq > consumerSeq) \/
        (EnableFlushDekkerRecheck /\ deferredOpen /\ requestedFlushSeq > ackFlushSeq)
       THEN /\ consumerSleeping' = FALSE
            /\ workerPc' = "Idle"
       ELSE /\ consumerSleeping' = consumerSleeping
            /\ workerPc' = "Sleeping"
  /\ UNCHANGED <<slotState, slotSeq, producerSeq, consumerSeq, completedSeq,
                 doorbellPending, encodeQueue, lastIngestedSeq, barrierSawGap,
                 requestedFlushSeq, ackFlushSeq, deferredOpen, deferredPassOpen,
                 waitPhase, prematureOpenPassSplit, backpressured, explicitFlushReq>>

WorkerWake ==
  /\ workerPc = "Sleeping"
  /\ doorbellPending
  /\ consumerSleeping' = FALSE
  /\ doorbellPending' = FALSE
  /\ workerPc' = "Idle"
  /\ waitPhase' = "None"
  /\ UNCHANGED <<slotState, slotSeq, producerSeq, consumerSeq, completedSeq,
                 encodeQueue, lastIngestedSeq, barrierSawGap, requestedFlushSeq,
                 ackFlushSeq, deferredOpen, deferredPassOpen, prematureOpenPassSplit,
                 backpressured, explicitFlushReq>>

WorkerTimeoutAdvance ==
  /\ workerPc = "Sleeping"
  /\ deferredOpen
  /\ waitPhase \in {"None", "Short"}
  /\ waitPhase' = IF waitPhase = "None" THEN "Short" ELSE "Long"
  /\ UNCHANGED <<slotState, slotSeq, producerSeq, consumerSeq, completedSeq,
                 consumerSleeping, doorbellPending, encodeQueue, workerPc,
                 lastIngestedSeq, barrierSawGap, requestedFlushSeq, ackFlushSeq,
                 deferredOpen, deferredPassOpen, prematureOpenPassSplit,
                 backpressured, explicitFlushReq>>

WorkerTimeoutFlush ==
  /\ workerPc = "Sleeping"
  /\ deferredOpen
  /\ ( (~deferredPassOpen /\ waitPhase \in {"Short", "Long"})
    \/ (deferredPassOpen /\ (waitPhase = "Long" \/ (~EnableOpenPassLongTimeout /\ waitPhase = "Short"))) )
  /\ deferredOpen' = FALSE
  /\ deferredPassOpen' = FALSE
  /\ waitPhase' = "None"
  /\ consumerSleeping' = FALSE
  /\ workerPc' = "Idle"
  /\ prematureOpenPassSplit' = (prematureOpenPassSplit \/ (deferredPassOpen /\ waitPhase = "Short"))
  /\ UNCHANGED <<slotState, slotSeq, producerSeq, consumerSeq, completedSeq,
                 doorbellPending, encodeQueue, lastIngestedSeq, barrierSawGap,
                 requestedFlushSeq, ackFlushSeq, backpressured, explicitFlushReq>>

GpuRetire ==
  /\ Len(encodeQueue) > 0
  /\ LET head == Head(encodeQueue)
     IN /\ head.seq = completedSeq + 1
        /\ completedSeq' = head.seq
        /\ encodeQueue' = Tail(encodeQueue)
        /\ UNCHANGED <<slotState, slotSeq, producerSeq, consumerSeq,
                       consumerSleeping, doorbellPending, workerPc,
                       lastIngestedSeq, barrierSawGap, requestedFlushSeq,
                       ackFlushSeq, deferredOpen, deferredPassOpen, waitPhase,
                       prematureOpenPassSplit, backpressured, explicitFlushReq>>

BarrierAction ==
  /\ RequireBarrierIngest => (consumerSeq = producerSeq)
  /\ barrierSawGap' = (barrierSawGap \/ (consumerSeq < producerSeq))
  /\ UNCHANGED <<slotState, slotSeq, producerSeq, consumerSeq, completedSeq,
                 consumerSleeping, doorbellPending, encodeQueue, workerPc,
                 lastIngestedSeq, requestedFlushSeq, ackFlushSeq, deferredOpen,
                 deferredPassOpen, waitPhase, prematureOpenPassSplit,
                 backpressured, explicitFlushReq>>

Next ==
  \/ PePublish
  \/ PeRequestFlush
  \/ WorkerIngest
  \/ WorkerIngestBackpressure
  \/ WorkerBackpressureWake
  \/ WorkerSyncFlush
  \/ WorkerSeeEmpty
  \/ WorkerArmSleep
  \/ WorkerRecheckOrSleep
  \/ WorkerWake
  \/ WorkerTimeoutAdvance
  \/ WorkerTimeoutFlush
  \/ GpuRetire
  \/ BarrierAction

Spec == Init /\ [][Next]_vars

StrictFifoIngestion ==
  /\ lastIngestedSeq = consumerSeq
  /\ completedSeq + Len(encodeQueue) = consumerSeq
  /\ \A i \in 1..Len(encodeQueue) :
       /\ encodeQueue[i].seq = completedSeq + i
       /\ encodeQueue[i].copiedSeq = encodeQueue[i].seq

NoOverwriteUnretiredSlot ==
  /\ producerSeq - consumerSeq <= NumSlots
  /\ \A k \in (consumerSeq + 1)..producerSeq :
       LET s == (k - 1) % NumSlots
       IN slotState[s] = "Published" /\ slotSeq[s] = k

NoThirdPublishBeforeGpuRetire ==
  ~(producerSeq >= NumSlots + 1 /\ completedSeq = 0)

NoLostWakeup ==
  ~(workerPc = "Sleeping" /\ producerSeq > consumerSeq /\ ~doorbellPending)

NoLostFlushWakeup ==
  ~(workerPc = "Sleeping" /\ deferredOpen /\ requestedFlushSeq > ackFlushSeq /\ ~doorbellPending)

NoBarrierBypass == ~barrierSawGap

NoPrematureOpenPassSplit == ~prematureOpenPassSplit

BackpressureMatchesState ==
  (workerPc = "Backpressured") <=> backpressured

Safety ==
  /\ TypeOK
  /\ StrictFifoIngestion
  /\ NoOverwriteUnretiredSlot
  /\ NoLostWakeup
  /\ NoLostFlushWakeup
  /\ NoBarrierBypass
  /\ NoPrematureOpenPassSplit
  /\ BackpressureMatchesState

FairSpec ==
  /\ Spec
  /\ WF_vars(WorkerIngest)
  /\ WF_vars(WorkerBackpressureWake)
  /\ WF_vars(WorkerSyncFlush)
  /\ WF_vars(WorkerSeeEmpty)
  /\ WF_vars(WorkerArmSleep)
  /\ WF_vars(WorkerRecheckOrSleep)
  /\ WF_vars(WorkerWake)
  /\ WF_vars(WorkerTimeoutAdvance)
  /\ WF_vars(WorkerTimeoutFlush)
  /\ WF_vars(GpuRetire)

PublishedEventuallyIngested ==
  \A n \in 1..MaxSeq : (producerSeq >= n) ~> (consumerSeq >= n)

FlushEventuallyAcked ==
  \A n \in 1..MaxSeq :
    (deferredOpen /\ requestedFlushSeq >= n) ~> (~deferredOpen \/ ackFlushSeq >= n)

DeferredEventuallyFlushed ==
  deferredOpen ~> ~deferredOpen
====
