---- MODULE Metal4CommandAllocatorAndSync ----
EXTENDS Naturals, TLC

CONSTANTS
  AllowInFlightAllocatorReset,
  SignalDrawableAfterPresent

Allocators == {1, 2}
MaxSeq == 3

VARIABLES
  allocState,       \* [a \in Allocators |-> "Idle" | "Recording" | "Submitted"]
  allocLastSeq,     \* [a \in Allocators |-> 0..MaxSeq]
  completedSeq,     \* 0..MaxSeq via MTLSharedEvent
  nextSeq,          \* 0..MaxSeq
  activeCbOpen,     \* BOOLEAN
  activeAlloc,      \* 0 or a \in Allocators
  drawableState,    \* "Idle" | "Acquired" | "Waited" | "Committed" | "Signaled" | "Presented"
  crossEventSignal, \* 0..MaxSeq (shared MTLSharedEvent on single MTL4CommandQueue)
  consumerWaitedVal,\* 0..MaxSeq
  allocatorFault,   \* BOOLEAN
  drawableFault,    \* BOOLEAN
  crossQueueFault   \* BOOLEAN

vars == <<
  allocState, allocLastSeq, completedSeq, nextSeq,
  activeCbOpen, activeAlloc, drawableState,
  crossEventSignal, consumerWaitedVal,
  allocatorFault, drawableFault, crossQueueFault
>>

Init ==
  /\ allocState = [a \in Allocators |-> "Idle"]
  /\ allocLastSeq = [a \in Allocators |-> 0]
  /\ completedSeq = 0
  /\ nextSeq = 0
  /\ activeCbOpen = FALSE
  /\ activeAlloc = 0
  /\ drawableState = "Idle"
  /\ crossEventSignal = 0
  /\ consumerWaitedVal = 0
  /\ allocatorFault = FALSE
  /\ drawableFault = FALSE
  /\ crossQueueFault = FALSE

BeginCb(a) ==
  /\ ~activeCbOpen
  /\ nextSeq < MaxSeq
  /\ \/ allocState[a] = "Idle"
     \/ /\ allocState[a] = "Submitted"
        /\ \/ allocLastSeq[a] <= completedSeq
           \/ AllowInFlightAllocatorReset
  /\ IF allocState[a] = "Submitted" /\ allocLastSeq[a] > completedSeq
     THEN allocatorFault' = TRUE
     ELSE UNCHANGED allocatorFault
  /\ allocState' = [allocState EXCEPT ![a] = "Recording"]
  /\ activeCbOpen' = TRUE
  /\ activeAlloc' = a
  /\ UNCHANGED <<allocLastSeq, completedSeq, nextSeq, drawableState,
                 crossEventSignal, consumerWaitedVal, drawableFault, crossQueueFault>>

AcquireDrawable ==
  /\ drawableState = "Idle"
  /\ drawableState' = "Acquired"
  /\ UNCHANGED <<allocState, allocLastSeq, completedSeq, nextSeq,
                 activeCbOpen, activeAlloc, crossEventSignal, consumerWaitedVal,
                 allocatorFault, drawableFault, crossQueueFault>>

WaitForDrawable ==
  /\ drawableState = "Acquired"
  /\ drawableState' = "Waited"
  /\ UNCHANGED <<allocState, allocLastSeq, completedSeq, nextSeq,
                 activeCbOpen, activeAlloc, crossEventSignal, consumerWaitedVal,
                 allocatorFault, drawableFault, crossQueueFault>>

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
     /\ UNCHANGED <<completedSeq, consumerWaitedVal,
                    allocatorFault, drawableFault, crossQueueFault>>

SignalDrawable ==
  /\ drawableState = "Committed"
  /\ drawableState' = "Signaled"
  /\ UNCHANGED <<allocState, allocLastSeq, completedSeq, nextSeq,
                 activeCbOpen, activeAlloc, crossEventSignal, consumerWaitedVal,
                 allocatorFault, drawableFault, crossQueueFault>>

PresentDrawable ==
  /\ IF SignalDrawableAfterPresent
     THEN /\ drawableState = "Committed"
          /\ drawableFault' = TRUE
          /\ drawableState' = "Presented"
     ELSE /\ drawableState = "Signaled"
          /\ UNCHANGED drawableFault
          /\ drawableState' = "Presented"
  /\ UNCHANGED <<allocState, allocLastSeq, completedSeq, nextSeq,
                 activeCbOpen, activeAlloc, crossEventSignal, consumerWaitedVal,
                 allocatorFault, crossQueueFault>>

GpuCompleteOne ==
  /\ completedSeq < nextSeq
  /\ completedSeq' = completedSeq + 1
  /\ UNCHANGED <<allocState, allocLastSeq, nextSeq,
                 activeCbOpen, activeAlloc, drawableState,
                 crossEventSignal, consumerWaitedVal,
                 allocatorFault, drawableFault, crossQueueFault>>

CrossQueueWaitAndRead ==
  /\ crossEventSignal > 0
  /\ consumerWaitedVal < crossEventSignal
  /\ consumerWaitedVal' = crossEventSignal
  /\ IF consumerWaitedVal' < crossEventSignal THEN crossQueueFault' = TRUE ELSE UNCHANGED crossQueueFault
  /\ UNCHANGED <<allocState, allocLastSeq, completedSeq, nextSeq,
                 activeCbOpen, activeAlloc, drawableState, crossEventSignal,
                 allocatorFault, drawableFault>>

Done ==
  /\ nextSeq = MaxSeq
  /\ completedSeq = MaxSeq
  /\ UNCHANGED vars

Next ==
  \/ \E a \in Allocators : BeginCb(a)
  \/ AcquireDrawable
  \/ WaitForDrawable
  \/ CommitCb
  \/ SignalDrawable
  \/ PresentDrawable
  \/ GpuCompleteOne
  \/ CrossQueueWaitAndRead
  \/ Done

Spec == Init /\ [][Next]_vars

TypeOK ==
  /\ activeCbOpen \in BOOLEAN
  /\ activeAlloc \in ({0} \cup Allocators)
  /\ completedSeq \in 0..MaxSeq
  /\ nextSeq \in 0..MaxSeq
  /\ drawableState \in {"Idle", "Acquired", "Waited", "Committed", "Signaled", "Presented"}

NoAllocatorResetWhileInFlight == ~allocatorFault
DrawableSyncOrdering == ~drawableFault
CrossQueueEventOrdering == ~crossQueueFault

====
