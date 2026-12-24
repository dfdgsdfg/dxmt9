---- MODULE Metal4CommandAllocatorAndSync ----
EXTENDS Naturals, TLC

CONSTANTS
  AllowInFlightAllocatorReset,
  SignalDrawableAfterPresent,
  AllowPrematureResidencyRemoval,
  UseMaxSignaledWatermark,
  SkipCrossQueueSignal

ASSUME AllowInFlightAllocatorReset \in BOOLEAN
ASSUME SignalDrawableAfterPresent \in BOOLEAN
ASSUME AllowPrematureResidencyRemoval \in BOOLEAN
ASSUME UseMaxSignaledWatermark \in BOOLEAN
ASSUME SkipCrossQueueSignal \in BOOLEAN

Allocators == {1, 2}
MaxSeq == 3

ContiguousWatermark(S) ==
  CHOOSE k \in 0..MaxSeq :
    /\ \A j \in 1..k : j \in S
    /\ (k = MaxSeq \/ (k + 1) \notin S)

MaxWatermark(S) ==
  IF S = {} THEN 0
  ELSE CHOOSE k \in S : \A j \in S : j <= k

VARIABLES
  allocState,          \* [a \in Allocators |-> "Idle" | "Recording" | "Submitted"]
  allocLastSeq,        \* [a \in Allocators |-> 0..MaxSeq]
  completedSet,        \* SUBSET (1..MaxSeq): exact set of CBs completed on GPU (allows out-of-order)
  completedSeq,        \* 0..MaxSeq watermark observed by CPU
  nextSeq,             \* 0..MaxSeq
  activeCbOpen,        \* BOOLEAN
  activeAlloc,         \* 0 or a \in Allocators
  drawableState,       \* "Idle" | "Acquired" | "Waited" | "Committed" | "Signaled" | "Presented"
  drawableWaited,      \* BOOLEAN: set only by WaitForDrawable since AcquireDrawable
  drawableCommitted,   \* BOOLEAN: set only by CommitCb since AcquireDrawable
  drawableSignaled,    \* BOOLEAN
  crossEventSignal,    \* 0..MaxSeq (shared MTLSharedEvent on single MTL4CommandQueue)
  producerWriteSeq,    \* 0..MaxSeq (data written by producer CB)
  consumerWaitedVal,   \* 0..MaxSeq
  consumerReadSeq,     \* 0..MaxSeq (data read after consumer wait)
  resState,            \* "Absent" | "Resident" | "Deferred"
  resRetireSeq,        \* 0..MaxSeq
  resBoundInRecording, \* BOOLEAN
  resInFlightMaxSeq    \* 0..MaxSeq

vars == <<
  allocState, allocLastSeq, completedSet, completedSeq, nextSeq,
  activeCbOpen, activeAlloc, drawableState, drawableWaited, drawableCommitted, drawableSignaled,
  crossEventSignal, producerWriteSeq, consumerWaitedVal, consumerReadSeq,
  resState, resRetireSeq, resBoundInRecording, resInFlightMaxSeq
>>

resVars == <<resState, resRetireSeq, resBoundInRecording, resInFlightMaxSeq>>

Init ==
  /\ allocState = [a \in Allocators |-> "Idle"]
  /\ allocLastSeq = [a \in Allocators |-> 0]
  /\ completedSet = {}
  /\ completedSeq = 0
  /\ nextSeq = 0
  /\ activeCbOpen = FALSE
  /\ activeAlloc = 0
  /\ drawableState = "Idle"
  /\ drawableWaited = FALSE
  /\ drawableCommitted = FALSE
  /\ drawableSignaled = FALSE
  /\ crossEventSignal = 0
  /\ producerWriteSeq = 0
  /\ consumerWaitedVal = 0
  /\ consumerReadSeq = 0
  /\ resState = "Absent"
  /\ resRetireSeq = 0
  /\ resBoundInRecording = FALSE
  /\ resInFlightMaxSeq = 0

BeginCb(a) ==
  /\ ~activeCbOpen
  /\ nextSeq < MaxSeq
  /\ \/ allocState[a] = "Idle"
     \/ /\ allocState[a] = "Submitted"
        /\ \/ allocLastSeq[a] <= completedSeq
           \/ AllowInFlightAllocatorReset
  /\ allocState' = [allocState EXCEPT ![a] = "Recording"]
  /\ activeCbOpen' = TRUE
  /\ activeAlloc' = a
  /\ UNCHANGED <<allocLastSeq, completedSet, completedSeq, nextSeq,
                 drawableState, drawableWaited, drawableCommitted, drawableSignaled,
                 crossEventSignal, producerWriteSeq, consumerWaitedVal, consumerReadSeq,
                 resVars>>

AcquireDrawable ==
  /\ drawableState = "Idle"
  /\ drawableState' = "Acquired"
  /\ drawableWaited' = FALSE
  /\ drawableCommitted' = FALSE
  /\ drawableSignaled' = FALSE
  /\ UNCHANGED <<allocState, allocLastSeq, completedSet, completedSeq, nextSeq,
                 activeCbOpen, activeAlloc,
                 crossEventSignal, producerWriteSeq, consumerWaitedVal, consumerReadSeq,
                 resVars>>

WaitForDrawable ==
  /\ drawableState = "Acquired"
  /\ drawableState' = "Waited"
  /\ drawableWaited' = TRUE
  /\ UNCHANGED <<allocState, allocLastSeq, completedSet, completedSeq, nextSeq,
                 activeCbOpen, activeAlloc, drawableCommitted, drawableSignaled,
                 crossEventSignal, producerWriteSeq, consumerWaitedVal, consumerReadSeq,
                 resVars>>

CommitCb ==
  /\ activeCbOpen
  /\ nextSeq < MaxSeq
  /\ LET s == nextSeq + 1 IN
     /\ nextSeq' = s
     /\ allocState' = [allocState EXCEPT ![activeAlloc] = "Submitted"]
     /\ allocLastSeq' = [allocLastSeq EXCEPT ![activeAlloc] = s]
     /\ activeCbOpen' = FALSE
     /\ activeAlloc' = 0
     /\ producerWriteSeq' = s
     /\ crossEventSignal' = IF SkipCrossQueueSignal THEN crossEventSignal ELSE s
     /\ drawableState' = IF drawableState = "Waited" THEN "Committed" ELSE drawableState
     /\ drawableCommitted' = IF drawableState = "Waited" THEN TRUE ELSE drawableCommitted
     /\ resInFlightMaxSeq' = IF resBoundInRecording THEN s ELSE resInFlightMaxSeq
     /\ resBoundInRecording' = FALSE
     /\ UNCHANGED <<completedSet, completedSeq, drawableWaited, drawableSignaled,
                    consumerWaitedVal, consumerReadSeq, resState, resRetireSeq>>

SignalDrawable ==
  /\ drawableState = "Committed"
  /\ drawableState' = "Signaled"
  /\ drawableSignaled' = TRUE
  /\ UNCHANGED <<allocState, allocLastSeq, completedSet, completedSeq, nextSeq,
                 activeCbOpen, activeAlloc, drawableWaited, drawableCommitted,
                 crossEventSignal, producerWriteSeq, consumerWaitedVal, consumerReadSeq,
                 resVars>>

PresentDrawable ==
  /\ IF SignalDrawableAfterPresent
     THEN drawableState = "Committed"
     ELSE drawableState = "Signaled"
  /\ drawableState' = "Presented"
  /\ UNCHANGED <<allocState, allocLastSeq, completedSet, completedSeq, nextSeq,
                 activeCbOpen, activeAlloc, drawableWaited, drawableCommitted, drawableSignaled,
                 crossEventSignal, producerWriteSeq, consumerWaitedVal, consumerReadSeq,
                 resVars>>

GpuCompleteAny(s) ==
  /\ s \in 1..nextSeq
  /\ s \notin completedSet
  /\ LET nextSet == completedSet \cup {s} IN
     /\ completedSet' = nextSet
     /\ completedSeq' = IF UseMaxSignaledWatermark
                        THEN MaxWatermark(nextSet)
                        ELSE ContiguousWatermark(nextSet)
  /\ UNCHANGED <<allocState, allocLastSeq, nextSeq,
                 activeCbOpen, activeAlloc, drawableState, drawableWaited, drawableCommitted, drawableSignaled,
                 crossEventSignal, producerWriteSeq, consumerWaitedVal, consumerReadSeq,
                 resVars>>

CrossQueueWaitAndRead ==
  /\ producerWriteSeq > consumerReadSeq
  /\ consumerWaitedVal' = crossEventSignal
  /\ consumerReadSeq' = producerWriteSeq
  /\ UNCHANGED <<allocState, allocLastSeq, completedSet, completedSeq, nextSeq,
                 activeCbOpen, activeAlloc, drawableState, drawableWaited, drawableCommitted, drawableSignaled,
                 crossEventSignal, producerWriteSeq, resVars>>

ResidencyAdd ==
  /\ resState \in {"Absent", "Deferred"}
  /\ resState' = "Resident"
  /\ resRetireSeq' = 0
  /\ UNCHANGED <<allocState, allocLastSeq, completedSet, completedSeq, nextSeq,
                 activeCbOpen, activeAlloc, drawableState, drawableWaited, drawableCommitted, drawableSignaled,
                 crossEventSignal, producerWriteSeq, consumerWaitedVal, consumerReadSeq,
                 resBoundInRecording, resInFlightMaxSeq>>

EncodeWithResidentAlloc ==
  /\ activeCbOpen
  /\ resState = "Resident"
  /\ ~resBoundInRecording
  /\ resBoundInRecording' = TRUE
  /\ UNCHANGED <<allocState, allocLastSeq, completedSet, completedSeq, nextSeq,
                 activeCbOpen, activeAlloc, drawableState, drawableWaited, drawableCommitted, drawableSignaled,
                 crossEventSignal, producerWriteSeq, consumerWaitedVal, consumerReadSeq,
                 resState, resRetireSeq, resInFlightMaxSeq>>

ResidencyRemove ==
  /\ resState = "Resident"
  /\ LET retireW == nextSeq + (IF activeCbOpen THEN 1 ELSE 0) IN
     IF AllowPrematureResidencyRemoval
     THEN /\ resState' = "Absent"
          /\ resRetireSeq' = 0
     ELSE /\ resState' = "Deferred"
          /\ resRetireSeq' = IF retireW <= MaxSeq THEN retireW ELSE MaxSeq
  /\ UNCHANGED <<allocState, allocLastSeq, completedSet, completedSeq, nextSeq,
                 activeCbOpen, activeAlloc, drawableState, drawableWaited, drawableCommitted, drawableSignaled,
                 crossEventSignal, producerWriteSeq, consumerWaitedVal, consumerReadSeq,
                 resBoundInRecording, resInFlightMaxSeq>>

ResidencyCommitDrain ==
  /\ resState = "Deferred"
  /\ resRetireSeq <= completedSeq
  /\ resState' = "Absent"
  /\ resRetireSeq' = 0
  /\ UNCHANGED <<allocState, allocLastSeq, completedSet, completedSeq, nextSeq,
                 activeCbOpen, activeAlloc, drawableState, drawableWaited, drawableCommitted, drawableSignaled,
                 crossEventSignal, producerWriteSeq, consumerWaitedVal, consumerReadSeq,
                 resBoundInRecording, resInFlightMaxSeq>>

Done ==
  /\ nextSeq = MaxSeq
  /\ completedSet = 1..MaxSeq
  /\ UNCHANGED vars

Next ==
  \/ \E a \in Allocators : BeginCb(a)
  \/ AcquireDrawable
  \/ WaitForDrawable
  \/ CommitCb
  \/ SignalDrawable
  \/ PresentDrawable
  \/ \E s \in 1..MaxSeq : GpuCompleteAny(s)
  \/ CrossQueueWaitAndRead
  \/ ResidencyAdd
  \/ EncodeWithResidentAlloc
  \/ ResidencyRemove
  \/ ResidencyCommitDrain
  \/ Done

Spec == Init /\ [][Next]_vars

TypeOK ==
  /\ activeCbOpen \in BOOLEAN
  /\ activeAlloc \in ({0} \cup Allocators)
  /\ completedSet \subseteq (1..MaxSeq)
  /\ completedSeq \in 0..MaxSeq
  /\ nextSeq \in 0..MaxSeq
  /\ drawableState \in {"Idle", "Acquired", "Waited", "Committed", "Signaled", "Presented"}
  /\ drawableWaited \in BOOLEAN
  /\ drawableCommitted \in BOOLEAN
  /\ drawableSignaled \in BOOLEAN
  /\ crossEventSignal \in 0..MaxSeq
  /\ producerWriteSeq \in 0..MaxSeq
  /\ consumerWaitedVal \in 0..MaxSeq
  /\ consumerReadSeq \in 0..MaxSeq
  /\ resState \in {"Absent", "Resident", "Deferred"}
  /\ resRetireSeq \in 0..MaxSeq
  /\ resBoundInRecording \in BOOLEAN
  /\ resInFlightMaxSeq \in 0..MaxSeq

NoAllocatorResetWhileInFlight ==
  \A a \in Allocators :
    (allocState[a] = "Recording" /\ allocLastSeq[a] > 0) => allocLastSeq[a] \in completedSet
DrawableSyncOrdering ==
  /\ (drawableState \in {"Committed", "Signaled", "Presented"}) => drawableWaited
  /\ (drawableState \in {"Signaled", "Presented"}) => (drawableCommitted /\ drawableSignaled)
  /\ (drawableState = "Presented") => drawableSignaled
CrossQueueEventOrdering ==
  consumerReadSeq <= consumerWaitedVal /\ consumerWaitedVal <= crossEventSignal
NoResidencyEvictWhileInFlight ==
  (resState = "Absent") =>
    (~resBoundInRecording /\ (resInFlightMaxSeq = 0 \/ resInFlightMaxSeq \in completedSet))

====
