---- MODULE SharedCommandRingDoorbell ----
(*
 * Safety model for Eventless Shared Command Ring Doorbell & Dekker Wakeup
 * (D9CSharedCommandRingHeader + DirectEncodeQueue::dequeueNext + ingestPendingSharedCommandSlots).
 *
 * Models:
 *  - Producer (PE): strictly FIFO slot publishing (idx = producerSeq % NumSlots)
 *    with Dekker sleep check (skip bridge doorbell when worker is awake; ring
 *    doorbell when consumerSleeping = TRUE or on explicit barriers).
 *  - Consumer (Worker): FIFO ingest of [consumerSeq .. producerSeq), plus
 *    3-phase Dekker sleep handshake (SawEmpty -> ArmSleep -> RecheckOrSleep)
 *    before sleeping on condition variable.
 *  - GPU retire: drains encodeQueue and returns slotState[idx] -> "Free".
 *  - Barrier: buffer discard / query / Present / retainer-epoch advance, which
 *    must ingest pending slots [consumerSeq .. producerSeq) before proceeding.
 *
 * Counterexamples:
 *  - EnableDekkerRecheck = FALSE: misses publish between SawEmpty and ArmSleep
 *    -> NoLostWakeup violated.
 *  - RequireBarrierIngest = FALSE: barrier proceeds with consumerSeq < producerSeq
 *    -> NoBarrierBypass violated.
 *)
EXTENDS Naturals, Sequences

CONSTANTS EnableDekkerRecheck, RequireBarrierIngest
ASSUME EnableDekkerRecheck \in BOOLEAN
ASSUME RequireBarrierIngest \in BOOLEAN

NumSlots == 2
MaxSeq == 4
MaxQueue == 2
Slots == 0..(NumSlots - 1)

VARIABLES
  slotState,
  slotSeq,
  producerSeq,
  consumerSeq,
  consumerSleeping,
  doorbellPending,
  encodeQueue,
  workerPc,
  lastIngestedSeq,
  barrierSawGap

vars == <<slotState, slotSeq, producerSeq, consumerSeq, consumerSleeping,
          doorbellPending, encodeQueue, workerPc, lastIngestedSeq, barrierSawGap>>

Init ==
  /\ slotState = [s \in Slots |-> "Free"]
  /\ slotSeq = [s \in Slots |-> 0]
  /\ producerSeq = 0
  /\ consumerSeq = 0
  /\ consumerSleeping = FALSE
  /\ doorbellPending = FALSE
  /\ encodeQueue = <<>>
  /\ workerPc = "Idle"
  /\ lastIngestedSeq = 0
  /\ barrierSawGap = FALSE

TypeOK ==
  /\ slotState \in [Slots -> {"Free", "Published", "Ingested"}]
  /\ slotSeq \in [Slots -> 0..MaxSeq]
  /\ producerSeq \in 0..MaxSeq
  /\ consumerSeq \in 0..MaxSeq
  /\ consumerSeq <= producerSeq
  /\ consumerSleeping \in BOOLEAN
  /\ doorbellPending \in BOOLEAN
  /\ Len(encodeQueue) <= MaxQueue
  /\ workerPc \in {"Idle", "SawEmpty", "ArmSleep", "Sleeping"}
  /\ lastIngestedSeq \in 0..MaxSeq
  /\ barrierSawGap \in BOOLEAN

PePublish ==
  /\ producerSeq < MaxSeq
  /\ LET nextSeq == producerSeq + 1
         idx == producerSeq % NumSlots
     IN /\ slotState[idx] = "Free"
        /\ slotState' = [slotState EXCEPT ![idx] = "Published"]
        /\ slotSeq' = [slotSeq EXCEPT ![idx] = nextSeq]
        /\ producerSeq' = nextSeq
        /\ doorbellPending' = (doorbellPending \/ consumerSleeping)
        /\ UNCHANGED <<consumerSeq, consumerSleeping, encodeQueue, workerPc,
                       lastIngestedSeq, barrierSawGap>>

WorkerIngest ==
  /\ workerPc = "Idle"
  /\ consumerSeq < producerSeq
  /\ Len(encodeQueue) < MaxQueue
  /\ LET nextSeq == consumerSeq + 1
         idx == consumerSeq % NumSlots
     IN /\ slotState[idx] = "Published"
        /\ slotSeq[idx] = nextSeq
        /\ slotState' = [slotState EXCEPT ![idx] = "Ingested"]
        /\ consumerSeq' = nextSeq
        /\ lastIngestedSeq' = nextSeq
        /\ encodeQueue' = Append(encodeQueue, <<idx, nextSeq>>)
        /\ UNCHANGED <<slotSeq, producerSeq, consumerSleeping, doorbellPending,
                       workerPc, barrierSawGap>>

WorkerSeeEmpty ==
  /\ workerPc = "Idle"
  /\ Len(encodeQueue) = 0
  /\ consumerSeq = producerSeq
  /\ workerPc' = "SawEmpty"
  /\ UNCHANGED <<slotState, slotSeq, producerSeq, consumerSeq, consumerSleeping,
                 doorbellPending, encodeQueue, lastIngestedSeq, barrierSawGap>>

WorkerArmSleep ==
  /\ workerPc = "SawEmpty"
  /\ consumerSleeping' = TRUE
  /\ workerPc' = "ArmSleep"
  /\ UNCHANGED <<slotState, slotSeq, producerSeq, consumerSeq, doorbellPending,
                 encodeQueue, lastIngestedSeq, barrierSawGap>>

WorkerRecheckOrSleep ==
  /\ workerPc = "ArmSleep"
  /\ IF EnableDekkerRecheck /\ producerSeq > consumerSeq
       THEN /\ consumerSleeping' = FALSE
            /\ workerPc' = "Idle"
       ELSE /\ consumerSleeping' = consumerSleeping
            /\ workerPc' = "Sleeping"
  /\ UNCHANGED <<slotState, slotSeq, producerSeq, consumerSeq, doorbellPending,
                 encodeQueue, lastIngestedSeq, barrierSawGap>>

WorkerWake ==
  /\ workerPc = "Sleeping"
  /\ doorbellPending
  /\ consumerSleeping' = FALSE
  /\ doorbellPending' = FALSE
  /\ workerPc' = "Idle"
  /\ UNCHANGED <<slotState, slotSeq, producerSeq, consumerSeq, encodeQueue,
                 lastIngestedSeq, barrierSawGap>>

GpuRetire ==
  /\ Len(encodeQueue) > 0
  /\ LET head == Head(encodeQueue)
         idx == head[1]
         seq == head[2]
     IN /\ slotState[idx] = "Ingested"
        /\ slotSeq[idx] = seq
        /\ slotState' = [slotState EXCEPT ![idx] = "Free"]
        /\ encodeQueue' = Tail(encodeQueue)
        /\ UNCHANGED <<slotSeq, producerSeq, consumerSeq, consumerSleeping,
                       doorbellPending, workerPc, lastIngestedSeq, barrierSawGap>>

BarrierAction ==
  /\ RequireBarrierIngest => (consumerSeq = producerSeq)
  /\ barrierSawGap' = (barrierSawGap \/ (consumerSeq < producerSeq))
  /\ UNCHANGED <<slotState, slotSeq, producerSeq, consumerSeq, consumerSleeping,
                 doorbellPending, encodeQueue, workerPc, lastIngestedSeq>>

Next ==
  \/ PePublish
  \/ WorkerIngest
  \/ WorkerSeeEmpty
  \/ WorkerArmSleep
  \/ WorkerRecheckOrSleep
  \/ WorkerWake
  \/ GpuRetire
  \/ BarrierAction

Spec == Init /\ [][Next]_vars

StrictFifoIngestion ==
  /\ lastIngestedSeq = consumerSeq
  /\ \A i \in 1..Len(encodeQueue) :
       LET item == encodeQueue[i]
       IN /\ slotState[item[1]] = "Ingested"
          /\ slotSeq[item[1]] = item[2]
          /\ (i > 1 => item[2] = encodeQueue[i - 1][2] + 1)

NoOverwriteUnretiredSlot ==
  \A i \in 1..Len(encodeQueue), j \in 1..Len(encodeQueue) :
    i # j => encodeQueue[i][1] # encodeQueue[j][1]

NoLostWakeup ==
  ~(workerPc = "Sleeping" /\ producerSeq > consumerSeq /\ ~doorbellPending)

NoBarrierBypass == ~barrierSawGap

Safety ==
  /\ TypeOK
  /\ StrictFifoIngestion
  /\ NoOverwriteUnretiredSlot
  /\ NoLostWakeup
  /\ NoBarrierBypass
====
