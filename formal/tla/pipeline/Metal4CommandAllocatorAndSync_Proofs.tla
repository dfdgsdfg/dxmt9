---- MODULE Metal4CommandAllocatorAndSync_Proofs ----
(*
 * TLAPS inductive safety proof for Metal4CommandAllocatorAndSync.tla.
 * Proves all five safety invariants hold when all five fault-injection
 * flags are FALSE (Allocators = {1, 2}, MaxSeq = 3).
 *
 * TLC continues to own the five named negative control configurations.
 *)
EXTENDS Metal4CommandAllocatorAndSync, TLAPS

Safety ==
  /\ TypeOK
  /\ NoAllocatorResetWhileInFlight
  /\ DrawableSyncOrdering
  /\ CrossQueueEventOrdering
  /\ NoResidencyEvictWhileInFlight

IndInv ==
  /\ Safety
  /\ allocState \in [Allocators -> {"Idle", "Recording", "Submitted"}]
  /\ allocLastSeq \in [Allocators -> 0 .. MaxSeq]
  /\ activeCbOpen <=> activeAlloc \in Allocators
  /\ activeCbOpen => (nextSeq < MaxSeq /\ allocState[activeAlloc] = "Recording")
  /\ \A a \in Allocators : allocState[a] = "Recording" => (activeCbOpen /\ a = activeAlloc)
  /\ \A a \in Allocators : allocState[a] = "Idle" => allocLastSeq[a] = 0
  /\ \A a \in Allocators : allocLastSeq[a] <= nextSeq
  /\ \A x \in completedSet : x <= nextSeq
  /\ completedSeq <= nextSeq
  /\ \A j \in 1 .. completedSeq : j \in completedSet
  /\ crossEventSignal = nextSeq
  /\ producerWriteSeq = nextSeq
  /\ drawableState \in {"Waited", "Committed", "Signaled", "Presented"} => drawableWaited
  /\ drawableState \in {"Committed", "Signaled", "Presented"} => drawableCommitted
  /\ drawableState \in {"Signaled", "Presented"} => drawableSignaled
  /\ resBoundInRecording => (activeCbOpen /\ resState \in {"Resident", "Deferred"})
  /\ resInFlightMaxSeq <= nextSeq
  /\ resState = "Deferred" =>
       (resInFlightMaxSeq <= resRetireSeq /\ (resBoundInRecording => nextSeq < resRetireSeq))

LEMMA ContiguousWatermarkProps ==
  ASSUME NEW S, S \subseteq (1 .. MaxSeq)
  PROVE  /\ ContiguousWatermark(S) \in 0 .. MaxSeq
         /\ \A j \in 1 .. ContiguousWatermark(S) : j \in S
<1> DEFINE P(k) == /\ k \in 0 .. MaxSeq
                   /\ \A j \in 1 .. k : j \in S
                   /\ (k = MaxSeq \/ (k + 1) \notin S)
<1>1. \E k \in 0 .. MaxSeq : P(k)
  <2>1. CASE 1 \notin S
    <3>1. P(0) BY <2>1 DEF MaxSeq
    <3>2. QED BY <3>1
  <2>2. CASE 1 \in S /\ 2 \notin S
    <3>1. P(1) BY <2>2 DEF MaxSeq
    <3>2. QED BY <3>1
  <2>3. CASE 1 \in S /\ 2 \in S /\ 3 \notin S
    <3>1. P(2) BY <2>3 DEF MaxSeq
    <3>2. QED BY <3>1
  <2>4. CASE 1 \in S /\ 2 \in S /\ 3 \in S
    <3>1. P(3) BY <2>4 DEF MaxSeq
    <3>2. QED BY <3>1
  <2>5. QED
    BY <2>1, <2>2, <2>3, <2>4
<1>2. P(ContiguousWatermark(S))
  BY <1>1 DEF ContiguousWatermark
<1>3. QED
  BY <1>2

LEMMA InitImpliesIndInv ==
  Init => IndInv
<1> SUFFICES ASSUME Init PROVE IndInv
  OBVIOUS
<1>1. TypeOK
  <2>1. /\ completedSet \subseteq (1 .. MaxSeq)
        /\ completedSeq \in 0 .. MaxSeq
        /\ nextSeq \in 0 .. MaxSeq
        /\ activeAlloc \in ({0} \cup Allocators)
        /\ crossEventSignal \in 0 .. MaxSeq
        /\ producerWriteSeq \in 0 .. MaxSeq
        /\ consumerWaitedVal \in 0 .. MaxSeq
        /\ consumerReadSeq \in 0 .. MaxSeq
        /\ resRetireSeq \in 0 .. MaxSeq
        /\ resInFlightMaxSeq \in 0 .. MaxSeq
    BY DEF Init, Allocators, MaxSeq
  <2>2. /\ activeCbOpen \in BOOLEAN
        /\ drawableWaited \in BOOLEAN
        /\ drawableCommitted \in BOOLEAN
        /\ drawableSignaled \in BOOLEAN
        /\ resBoundInRecording \in BOOLEAN
        /\ drawableState \in {"Idle", "Acquired", "Waited", "Committed", "Signaled", "Presented"}
        /\ resState \in {"Absent", "Resident", "Deferred"}
    BY Isa DEF Init
  <2>3. QED
    BY <2>1, <2>2 DEF TypeOK
<1>2. QED
  BY <1>1
     DEF Init, IndInv, Safety, Allocators, MaxSeq,
         NoAllocatorResetWhileInFlight, DrawableSyncOrdering,
         CrossQueueEventOrdering, NoResidencyEvictWhileInFlight

LEMMA NextPreservesIndInv ==
  ASSUME AllowInFlightAllocatorReset = FALSE,
         SignalDrawableAfterPresent = FALSE,
         AllowPrematureResidencyRemoval = FALSE,
         UseMaxSignaledWatermark = FALSE,
         SkipCrossQueueSignal = FALSE
  PROVE  IndInv /\ [Next]_vars => IndInv'
<1> SUFFICES ASSUME IndInv, [Next]_vars
             PROVE  IndInv'
  OBVIOUS
<1>1. CASE \E a \in Allocators : BeginCb(a)
  <2>a. PICK a \in Allocators : BeginCb(a)
    BY <1>1
  <2>1. QED
    BY <2>a, SMT
       DEF BeginCb, IndInv, Safety, TypeOK, Allocators, MaxSeq, resVars,
           NoAllocatorResetWhileInFlight, DrawableSyncOrdering,
           CrossQueueEventOrdering, NoResidencyEvictWhileInFlight
<1>2. CASE AcquireDrawable
  <2>0. /\ drawableWaited' \in BOOLEAN
        /\ drawableCommitted' \in BOOLEAN
        /\ drawableSignaled' \in BOOLEAN
    BY <1>2, Zenon DEF AcquireDrawable
  <2>1. TypeOK'
    BY <1>2, <2>0, SMT DEF AcquireDrawable, IndInv, Safety, TypeOK, resVars
  <2>2. QED
    BY <1>2, <2>1, SMT
       DEF AcquireDrawable, IndInv, Safety, Allocators, MaxSeq, resVars,
           NoAllocatorResetWhileInFlight, DrawableSyncOrdering,
           CrossQueueEventOrdering, NoResidencyEvictWhileInFlight
<1>3. CASE WaitForDrawable
  BY <1>3, SMT
     DEF WaitForDrawable, IndInv, Safety, TypeOK, Allocators, MaxSeq, resVars,
         NoAllocatorResetWhileInFlight, DrawableSyncOrdering,
         CrossQueueEventOrdering, NoResidencyEvictWhileInFlight
<1>4. CASE CommitCb
  <2>0. /\ nextSeq' = nextSeq + 1
        /\ allocState' = [allocState EXCEPT ![activeAlloc] = "Submitted"]
        /\ allocLastSeq' = [allocLastSeq EXCEPT ![activeAlloc] = nextSeq + 1]
        /\ activeCbOpen' = FALSE
        /\ activeAlloc' = 0
        /\ producerWriteSeq' = nextSeq + 1
        /\ crossEventSignal' = nextSeq + 1
        /\ drawableState' = IF drawableState = "Waited" THEN "Committed" ELSE drawableState
        /\ drawableCommitted' = IF drawableState = "Waited" THEN TRUE ELSE drawableCommitted
        /\ resInFlightMaxSeq' = IF resBoundInRecording THEN nextSeq + 1 ELSE resInFlightMaxSeq
        /\ resBoundInRecording' = FALSE
        /\ UNCHANGED <<completedSet, completedSeq, drawableWaited, drawableSignaled,
                       consumerWaitedVal, consumerReadSeq, resState, resRetireSeq>>
    BY <1>4 DEF CommitCb
  <2>1a0. /\ activeCbOpen' \in BOOLEAN
          /\ resBoundInRecording' \in BOOLEAN
    BY <2>0, Zenon
  <2>1e. /\ drawableWaited' = drawableWaited
         /\ drawableCommitted' = IF drawableState = "Waited" THEN TRUE ELSE drawableCommitted
         /\ drawableSignaled' = drawableSignaled
         /\ drawableState' = IF drawableState = "Waited" THEN "Committed" ELSE drawableState
         /\ resState' = resState
    BY <2>0
  <2>1t. /\ drawableWaited \in BOOLEAN
         /\ drawableCommitted \in BOOLEAN
         /\ drawableSignaled \in BOOLEAN
         /\ drawableState \in {"Idle", "Acquired", "Waited", "Committed", "Signaled", "Presented"}
         /\ resState \in {"Absent", "Resident", "Deferred"}
    BY DEF IndInv, Safety, TypeOK
  <2>1a1. /\ drawableWaited' \in BOOLEAN
          /\ drawableCommitted' \in BOOLEAN /\ drawableSignaled' \in BOOLEAN
          /\ drawableState' \in {"Idle", "Acquired", "Waited", "Committed", "Signaled", "Presented"}
          /\ resState' \in {"Absent", "Resident", "Deferred"}
    BY <2>1e, <2>1t, Zenon
  <2>1a. /\ activeCbOpen' \in BOOLEAN /\ drawableWaited' \in BOOLEAN
         /\ drawableCommitted' \in BOOLEAN /\ drawableSignaled' \in BOOLEAN
         /\ resBoundInRecording' \in BOOLEAN
         /\ drawableState' \in {"Idle", "Acquired", "Waited", "Committed", "Signaled", "Presented"}
         /\ resState' \in {"Absent", "Resident", "Deferred"}
    BY <2>1a0, <2>1a1
  <2>1b. /\ activeAlloc' \in ({0} \cup Allocators)
         /\ completedSet' \subseteq (1 .. MaxSeq)
         /\ completedSeq' \in 0 .. MaxSeq /\ nextSeq' \in 0 .. MaxSeq
         /\ crossEventSignal' \in 0 .. MaxSeq /\ producerWriteSeq' \in 0 .. MaxSeq
         /\ consumerWaitedVal' \in 0 .. MaxSeq /\ consumerReadSeq' \in 0 .. MaxSeq
         /\ resRetireSeq' \in 0 .. MaxSeq /\ resInFlightMaxSeq' \in 0 .. MaxSeq
         /\ allocState' \in [Allocators -> {"Idle", "Recording", "Submitted"}]
         /\ allocLastSeq' \in [Allocators -> 0 .. MaxSeq]
    BY <1>4, <2>0, SMT DEF CommitCb, IndInv, Safety, TypeOK, Allocators, MaxSeq
  <2>1. TypeOK'
    BY <2>1a, <2>1b DEF TypeOK
  <2>2. /\ NoAllocatorResetWhileInFlight'
        /\ DrawableSyncOrdering'
        /\ CrossQueueEventOrdering'
        /\ NoResidencyEvictWhileInFlight'
    BY <1>4, <2>0, <2>1, <2>1b, SMT
       DEF CommitCb, IndInv, Safety, TypeOK, Allocators, MaxSeq,
           NoAllocatorResetWhileInFlight, DrawableSyncOrdering,
           CrossQueueEventOrdering, NoResidencyEvictWhileInFlight
  <2>2b. Safety'
    BY <2>1, <2>2 DEF Safety
  <2>2c. /\ (activeCbOpen' <=> activeAlloc' \in Allocators)
         /\ (activeCbOpen' => (nextSeq' < MaxSeq /\ allocState'[activeAlloc'] = "Recording"))
         /\ (\A a \in Allocators : allocState'[a] = "Recording" => (activeCbOpen' /\ a = activeAlloc'))
         /\ (\A a \in Allocators : allocState'[a] = "Idle" => allocLastSeq'[a] = 0)
         /\ (\A a \in Allocators : allocLastSeq'[a] <= nextSeq')
         /\ (\A x \in completedSet' : x <= nextSeq')
         /\ completedSeq' <= nextSeq'
         /\ (\A j \in 1 .. completedSeq' : j \in completedSet')
         /\ crossEventSignal' = nextSeq'
         /\ producerWriteSeq' = nextSeq'
    BY <2>0, <2>1b, SMT DEF IndInv, Safety, TypeOK, Allocators, MaxSeq
  <2>2d. /\ (drawableState' \in {"Waited", "Committed", "Signaled", "Presented"} => drawableWaited')
         /\ (drawableState' \in {"Committed", "Signaled", "Presented"} => drawableCommitted')
         /\ (drawableState' \in {"Signaled", "Presented"} => drawableSignaled')
         /\ (resBoundInRecording' => (activeCbOpen' /\ resState' \in {"Resident", "Deferred"}))
         /\ resInFlightMaxSeq' <= nextSeq'
         /\ (resState' = "Deferred" =>
               (resInFlightMaxSeq' <= resRetireSeq' /\ (resBoundInRecording' => nextSeq' < resRetireSeq')))
    BY <2>0, <2>1b, SMT DEF IndInv, Safety, TypeOK, MaxSeq
  <2>3. QED
    BY <1>4, <2>1b, <2>2b, <2>2c, <2>2d DEF IndInv
<1>5. CASE SignalDrawable
  BY <1>5, SMT
     DEF SignalDrawable, IndInv, Safety, TypeOK, Allocators, MaxSeq, resVars,
         NoAllocatorResetWhileInFlight, DrawableSyncOrdering,
         CrossQueueEventOrdering, NoResidencyEvictWhileInFlight
<1>6. CASE PresentDrawable
  BY <1>6, SMT
     DEF PresentDrawable, IndInv, Safety, TypeOK, Allocators, MaxSeq, resVars,
         NoAllocatorResetWhileInFlight, DrawableSyncOrdering,
         CrossQueueEventOrdering, NoResidencyEvictWhileInFlight
<1>7. CASE \E s \in 1 .. MaxSeq : GpuCompleteAny(s)
  <2>a. PICK s \in 1 .. MaxSeq : GpuCompleteAny(s)
    BY <1>7
  <2>1. completedSet' \subseteq (1 .. MaxSeq)
    BY <2>a DEF GpuCompleteAny, IndInv, Safety, TypeOK
  <2>2. /\ ContiguousWatermark(completedSet') \in 0 .. MaxSeq
        /\ \A j \in 1 .. ContiguousWatermark(completedSet') : j \in completedSet'
    BY <2>1, ContiguousWatermarkProps, Isa
  <2>3. completedSeq' <= nextSeq'
    <3>1. completedSeq' = ContiguousWatermark(completedSet')
      BY <2>a DEF GpuCompleteAny
    <3>2. \A x \in completedSet' : x <= nextSeq
      BY <2>a DEF GpuCompleteAny, IndInv
    <3>3. QED
      BY <2>a, <2>2, <3>1, <3>2 DEF GpuCompleteAny, IndInv, Safety, TypeOK, MaxSeq
  <2>4. QED
    BY <2>a, <2>1, <2>2, <2>3, SMT
       DEF GpuCompleteAny, IndInv, Safety, TypeOK, Allocators, MaxSeq, resVars,
           NoAllocatorResetWhileInFlight, DrawableSyncOrdering,
           CrossQueueEventOrdering, NoResidencyEvictWhileInFlight
<1>8. CASE CrossQueueWaitAndRead
  BY <1>8, SMT
     DEF CrossQueueWaitAndRead, IndInv, Safety, TypeOK, Allocators, MaxSeq, resVars,
         NoAllocatorResetWhileInFlight, DrawableSyncOrdering,
         CrossQueueEventOrdering, NoResidencyEvictWhileInFlight
<1>9. CASE ResidencyAdd
  BY <1>9, SMT
     DEF ResidencyAdd, IndInv, Safety, TypeOK, Allocators, MaxSeq,
         NoAllocatorResetWhileInFlight, DrawableSyncOrdering,
         CrossQueueEventOrdering, NoResidencyEvictWhileInFlight
<1>10. CASE EncodeWithResidentAlloc
  BY <1>10, SMT
     DEF EncodeWithResidentAlloc, IndInv, Safety, TypeOK, Allocators, MaxSeq,
         NoAllocatorResetWhileInFlight, DrawableSyncOrdering,
         CrossQueueEventOrdering, NoResidencyEvictWhileInFlight
<1>11. CASE ResidencyRemove
  BY <1>11, SMT
     DEF ResidencyRemove, IndInv, Safety, TypeOK, Allocators, MaxSeq,
         NoAllocatorResetWhileInFlight, DrawableSyncOrdering,
         CrossQueueEventOrdering, NoResidencyEvictWhileInFlight
<1>12. CASE ResidencyCommitDrain
  BY <1>12, SMT
     DEF ResidencyCommitDrain, IndInv, Safety, TypeOK, Allocators, MaxSeq,
         NoAllocatorResetWhileInFlight, DrawableSyncOrdering,
         CrossQueueEventOrdering, NoResidencyEvictWhileInFlight
<1>13. CASE Done
  BY <1>13, SMT
     DEF Done, vars, IndInv, Safety, TypeOK, Allocators, MaxSeq, resVars,
         NoAllocatorResetWhileInFlight, DrawableSyncOrdering,
         CrossQueueEventOrdering, NoResidencyEvictWhileInFlight
<1>14. CASE UNCHANGED vars
  BY <1>14, SMT
     DEF vars, IndInv, Safety, TypeOK, Allocators, MaxSeq, resVars,
         NoAllocatorResetWhileInFlight, DrawableSyncOrdering,
         CrossQueueEventOrdering, NoResidencyEvictWhileInFlight
<1>15. QED
  BY <1>1, <1>2, <1>3, <1>4, <1>5, <1>6, <1>7, <1>8, <1>9, <1>10, <1>11, <1>12, <1>13, <1>14
     DEF Next

THEOREM NormalSafety ==
  ASSUME AllowInFlightAllocatorReset = FALSE,
         SignalDrawableAfterPresent = FALSE,
         AllowPrematureResidencyRemoval = FALSE,
         UseMaxSignaledWatermark = FALSE,
         SkipCrossQueueSignal = FALSE
  PROVE  Spec => []Safety
<1>1. Init => IndInv
  BY InitImpliesIndInv
<1>2. IndInv /\ [Next]_vars => IndInv'
  BY NextPreservesIndInv
<1>3. IndInv => Safety
  BY DEF IndInv
<1>4. QED
  BY <1>1, <1>2, <1>3, PTL DEF Spec

====
