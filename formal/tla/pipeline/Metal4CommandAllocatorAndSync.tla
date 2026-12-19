---- MODULE Metal4CommandAllocatorAndSync ----
EXTENDS Naturals, TLC

CONSTANTS
  AllowInFlightAllocatorReset,
  SignalDrawableAfterPresent,
  AllowPrematureResidencyRemoval,
  UseMaxSignaledWatermark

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
  crossEventSignal,    \* 0..MaxSeq (shared MTLSharedEvent on single MTL4CommandQueue)
  consumerWaitedVal,   \* 0..MaxSeq
  resState,            \* "Absent" | "Resident" | "Deferred"
  resRetireSeq,        \* 0..MaxSeq
  resBoundInRecording, \* BOOLEAN
  resInFlightMaxSeq,   \* 0..MaxSeq
  allocatorFault,      \* BOOLEAN
  drawableFault,       \* BOOLEAN
  crossQueueFault,     \* BOOLEAN
  residencyFault       \* BOOLEAN

vars == <<
  allocState, allocLastSeq, completedSet, completedSeq, nextSeq,
  activeCbOpen, activeAlloc, drawableState,
  crossEventSignal, consumerWaitedVal,
  resState, resRetireSeq, resBoundInRecording, resInFlightMaxSeq,
  allocatorFault, drawableFault, crossQueueFault, residencyFault
>>

resVars == <<resState, resRetireSeq, resBoundInRecording, resInFlightMaxSeq, residencyFault>>

Init ==
  /\ allocState = [a \in Allocators |-> "Idle"]
  /\ allocLastSeq = [a \in Allocators |-> 0]
  /\ completedSet = {}
  /\ completedSeq = 0
  /\ nextSeq = 0
  /\ activeCbOpen = FALSE
  /\ activeAlloc = 0
  /\ drawableState = "Idle"
  /\ crossEventSignal = 0
  /\ consumerWaitedVal = 0
  /\ resState = "Absent"
  /\ resRetireSeq = 0
  /\ resBoundInRecording = FALSE
  /\ resInFlightMaxSeq = 0
  /\ allocatorFault = FALSE
  /\ drawableFault = FALSE
  /\ crossQueueFault = FALSE
  /\ residencyFault = FALSE

BeginCb(a) ==
  /\ ~activeCbOpen
  /\ nextSeq < MaxSeq
  /\ \/ allocState[a] = "Idle"
     \/ /\ allocState[a] = "Submitted"
        /\ \/ allocLastSeq[a] <= completedSeq
           \/ AllowInFlightAllocatorReset
  /\ IF allocState[a] = "Submitted" /\ allocLastSeq[a] \notin completedSet
     THEN allocatorFault' = TRUE
     ELSE UNCHANGED allocatorFault
  /\ allocState' = [allocState EXCEPT ![a] = "Recording"]
  /\ activeCbOpen' = TRUE
  /\ activeAlloc' = a
  /\ UNCHANGED <<allocLastSeq, completedSet, completedSeq, nextSeq, drawableState,
                 crossEventSignal, consumerWaitedVal, drawableFault, crossQueueFault, resVars>>

AcquireDrawable ==
  /\ drawableState = "Idle"
  /\ drawableState' = "Acquired"
  /\ UNCHANGED <<allocState, allocLastSeq, completedSet, completedSeq, nextSeq,
                 activeCbOpen, activeAlloc, crossEventSignal, consumerWaitedVal,
                 allocatorFault, drawableFault, crossQueueFault, resVars>>

WaitForDrawable ==
  /\ drawableState = "Acquired"
  /\ drawableState' = "Waited"
  /\ UNCHANGED <<allocState, allocLastSeq, completedSet, completedSeq, nextSeq,
                 activeCbOpen, activeAlloc, crossEventSignal, consumerWaitedVal,
                 allocatorFault, drawableFault, crossQueueFault, resVars>>

CommitCb ==
  /\ activeCbOpen
  /\ nextSeq < MaxSeq
  /\ LET s == nextSeq + 1 IN
     /\ nextSeq' = s
     /\ allocState' = [allocState EXCEPT ![activeAlloc] = "Submitted"]
     /\ allocLastSeq' = [allocLastSeq EXCEPT ![activeAlloc] = s]
     /\ activeCbOpen' = FALSE
     /\ activeAlloc' = 0
     /\ crossEventSignal' = s
     /\ drawableState' = IF drawableState = "Waited" THEN "Committed" ELSE drawableState
     /\ resInFlightMaxSeq' = IF resBoundInRecording THEN s ELSE resInFlightMaxSeq
     /\ resBoundInRecording' = FALSE
     /\ UNCHANGED <<completedSet, completedSeq, consumerWaitedVal,
                    resState, resRetireSeq,
                    allocatorFault, drawableFault, crossQueueFault, residencyFault>>

SignalDrawable ==
  /\ drawableState = "Committed"
  /\ drawableState' = "Signaled"
  /\ UNCHANGED <<allocState, allocLastSeq, completedSet, completedSeq, nextSeq,
                 activeCbOpen, activeAlloc, crossEventSignal, consumerWaitedVal,
                 allocatorFault, drawableFault, crossQueueFault, resVars>>

PresentDrawable ==
  /\ IF SignalDrawableAfterPresent
     THEN /\ drawableState = "Committed"
          /\ drawableFault' = TRUE
          /\ drawableState' = "Presented"
     ELSE /\ drawableState = "Signaled"
          /\ UNCHANGED drawableFault
          /\ drawableState' = "Presented"
  /\ UNCHANGED <<allocState, allocLastSeq, completedSet, completedSeq, nextSeq,
                 activeCbOpen, activeAlloc, crossEventSignal, consumerWaitedVal,
                 allocatorFault, crossQueueFault, resVars>>

GpuCompleteAny(s) ==
  /\ s \in 1..nextSeq
  /\ s \notin completedSet
  /\ LET nextSet == completedSet \cup {s} IN
     /\ completedSet' = nextSet
     /\ completedSeq' = IF UseMaxSignaledWatermark
                        THEN MaxWatermark(nextSet)
                        ELSE ContiguousWatermark(nextSet)
  /\ UNCHANGED <<allocState, allocLastSeq, nextSeq,
                 activeCbOpen, activeAlloc, drawableState,
                 crossEventSignal, consumerWaitedVal,
                 allocatorFault, drawableFault, crossQueueFault, resVars>>

CrossQueueWaitAndRead ==
  /\ crossEventSignal > 0
  /\ consumerWaitedVal < crossEventSignal
  /\ consumerWaitedVal' = crossEventSignal
  /\ IF consumerWaitedVal' < crossEventSignal THEN crossQueueFault' = TRUE ELSE UNCHANGED crossQueueFault
  /\ UNCHANGED <<allocState, allocLastSeq, completedSet, completedSeq, nextSeq,
                 activeCbOpen, activeAlloc, drawableState, crossEventSignal,
                 allocatorFault, drawableFault, resVars>>

ResidencyAdd ==
  /\ resState \in {"Absent", "Deferred"}
  /\ resState' = "Resident"
  /\ resRetireSeq' = 0
  /\ UNCHANGED <<allocState, allocLastSeq, completedSet, completedSeq, nextSeq,
                 activeCbOpen, activeAlloc, drawableState,
                 crossEventSignal, consumerWaitedVal,
                 resBoundInRecording, resInFlightMaxSeq,
                 allocatorFault, drawableFault, crossQueueFault, residencyFault>>

EncodeWithResidentAlloc ==
  /\ activeCbOpen
  /\ resState = "Resident"
  /\ ~resBoundInRecording
  /\ resBoundInRecording' = TRUE
  /\ UNCHANGED <<allocState, allocLastSeq, completedSet, completedSeq, nextSeq,
                 activeCbOpen, activeAlloc, drawableState,
                 crossEventSignal, consumerWaitedVal,
                 resState, resRetireSeq, resInFlightMaxSeq,
                 allocatorFault, drawableFault, crossQueueFault, residencyFault>>

ResidencyRemove ==
  /\ resState = "Resident"
  /\ LET retireW == nextSeq + (IF activeCbOpen THEN 1 ELSE 0)
         anyInFlight == resInFlightMaxSeq > 0 /\ resInFlightMaxSeq \notin completedSet IN
     IF AllowPrematureResidencyRemoval
     THEN /\ resState' = "Absent"
          /\ resRetireSeq' = 0
          /\ residencyFault' = (residencyFault \/ resBoundInRecording \/ anyInFlight)
     ELSE /\ resState' = "Deferred"
          /\ resRetireSeq' = IF retireW <= MaxSeq THEN retireW ELSE MaxSeq
          /\ UNCHANGED residencyFault
  /\ UNCHANGED <<allocState, allocLastSeq, completedSet, completedSeq, nextSeq,
                 activeCbOpen, activeAlloc, drawableState,
                 crossEventSignal, consumerWaitedVal,
                 resBoundInRecording, resInFlightMaxSeq,
                 allocatorFault, drawableFault, crossQueueFault>>

ResidencyCommitDrain ==
  /\ resState = "Deferred"
  /\ resRetireSeq <= completedSeq
  /\ LET anyInFlight == resInFlightMaxSeq > 0 /\ resInFlightMaxSeq \notin completedSet IN
     /\ resState' = "Absent"
     /\ resRetireSeq' = 0
     /\ residencyFault' = (residencyFault \/ resBoundInRecording \/ anyInFlight)
  /\ UNCHANGED <<allocState, allocLastSeq, completedSet, completedSeq, nextSeq,
                 activeCbOpen, activeAlloc, drawableState,
                 crossEventSignal, consumerWaitedVal,
                 resBoundInRecording, resInFlightMaxSeq,
                 allocatorFault, drawableFault, crossQueueFault>>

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
  /\ resState \in {"Absent", "Resident", "Deferred"}
  /\ resRetireSeq \in 0..MaxSeq
  /\ resBoundInRecording \in BOOLEAN
  /\ resInFlightMaxSeq \in 0..MaxSeq

NoAllocatorResetWhileInFlight == ~allocatorFault
DrawableSyncOrdering == ~drawableFault
CrossQueueEventOrdering == ~crossQueueFault
NoResidencyEvictWhileInFlight == ~residencyFault

====
