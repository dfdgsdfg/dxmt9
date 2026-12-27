---- MODULE AsyncLatestFrameRing_Proofs ----
(*
 * Unbounded TLAPS inductive safety proof for AsyncLatestFrameRing.tla.
 * Proves that with all four fault-injection flags FALSE, all twelve safety
 * invariants hold for all SLOT_COUNT >= 2, MAX_SERIAL >= 2, MAX_GEN >= 1,
 * and ANCHOR_PIN_ENABLED \in BOOLEAN.
 *
 * TLC continues to own liveness properties and the four named negative
 * control configurations.
 *)
EXTENDS AsyncLatestFrameRing, FiniteSetTheorems, TLAPS

Safety ==
  /\ TypeOK
  /\ SinglePresentingSlot
  /\ SingleReadySlot
  /\ SinglePrevAnchorSlot
  /\ NoRecycleWhilePresenting
  /\ NoRecycleWhileAnchor
  /\ AnchorDistinctFromPresentingAndReady
  /\ AnchorStrictlyPrecedesReady
  /\ AnchorClearedOnStop
  /\ LatestSerialMonotone
  /\ GenerationMismatchNeverPresented
  /\ NoLostSlots

IndInv ==
  /\ Safety
  /\ \A s \in Slots : (slotState[s] = "Presenting") <=> (s = presentingSlot)
  /\ \A s \in Slots : (slotState[s] = "ReadyLatest") <=> (s = readySlot)
  /\ \A s \in Slots : (slotState[s] = "PrevAnchor") <=> (s = prevAnchorSlot)
  /\ \A s \in Slots : slotGen[s] <= currentGen
  /\ latestPublishedSerial < nextSerial
  /\ \A s \in Slots : slotState[s] # "Free" => slotSerial[s] < nextSerial
  /\ readySlot # 0 =>
       (slotSerial[readySlot] = latestPublishedSerial /\
        slotGen[readySlot] = currentGen /\ ~stopped)
  /\ presentingSlot # 0 => slotSerial[presentingSlot] <= latestPublishedSerial
  /\ (presentingSlot # 0 /\ readySlot # 0) =>
       slotSerial[presentingSlot] < slotSerial[readySlot]
  /\ prevAnchorSlot # 0 =>
       (slotSerial[prevAnchorSlot] <= latestPublishedSerial /\
        slotGen[prevAnchorSlot] = currentGen /\ ~stopped)
  /\ (prevAnchorSlot # 0 /\ presentingSlot # 0 /\ slotGen[presentingSlot] = currentGen) =>
       slotSerial[prevAnchorSlot] < slotSerial[presentingSlot]

LEMMA CardLe1OfEq ==
  ASSUME NEW S,
         \A a, b \in S : a = b
  PROVE  Cardinality(S) <= 1
<1>1. CASE S = {}
  BY <1>1, FS_EmptySet
<1>2. CASE S # {}
  <2>1. PICK x \in S : TRUE
    BY <1>2
  <2>2. S = {x}
    BY <2>1
  <2>3. Cardinality(S) = 1
    BY <2>2, FS_Singleton
  <2>4. QED
    BY <2>3
<1>3. QED
  BY <1>1, <1>2

LEMMA CardLe1FromPtr ==
  ASSUME NEW stateFn,
         NEW st,
         NEW ptr,
         \A s \in Slots : (stateFn[s] = st) <=> (s = ptr)
  PROVE  Cardinality({s \in Slots : stateFn[s] = st}) <= 1
<1>1. \A a, b \in {s \in Slots : stateFn[s] = st} : a = b
  OBVIOUS
<1>2. QED
  BY <1>1, CardLe1OfEq

LEMMA InitImpliesIndInv ==
  ASSUME SLOT_COUNT \in Nat, SLOT_COUNT >= 2,
         MAX_SERIAL \in Nat, MAX_SERIAL >= 2,
         MAX_GEN \in Nat, MAX_GEN >= 1,
         ANCHOR_PIN_ENABLED \in BOOLEAN
  PROVE  Init => IndInv
<1> SUFFICES ASSUME Init PROVE IndInv
  OBVIOUS
<1>1. TypeOK
  <2>1. /\ slotState \in [Slots -> SlotStates]
        /\ slotSerial \in [Slots -> 0 .. MAX_SERIAL]
        /\ slotGen \in [Slots -> 1 .. MAX_GEN]
    BY DEF Init, Slots, SlotStates
  <2>2. /\ readySlot \in SlotOrNone
        /\ presentingSlot \in SlotOrNone
        /\ prevAnchorSlot \in SlotOrNone
        /\ nextSerial \in 1 .. (MAX_SERIAL + 1)
        /\ latestPublishedSerial \in 0 .. MAX_SERIAL
        /\ currentGen \in 1 .. MAX_GEN
    BY DEF Init, SlotOrNone
  <2>3. stopped \in BOOLEAN /\ everPresentedStaleGen \in BOOLEAN
    BY Isa DEF Init
  <2>4. QED
    BY <2>1, <2>2, <2>3 DEF TypeOK
<1>2. SinglePresentingSlot /\ SingleReadySlot /\ SinglePrevAnchorSlot
  <2>2. {s \in Slots : slotState[s] = "Presenting"} = {}
    BY DEF Init, Slots
  <2>3. {s \in Slots : slotState[s] = "ReadyLatest"} = {}
    BY DEF Init, Slots
  <2>4. {s \in Slots : slotState[s] = "PrevAnchor"} = {}
    BY DEF Init, Slots
  <2>5. QED
    BY <2>2, <2>3, <2>4, FS_EmptySet
       DEF Init, SinglePresentingSlot, SingleReadySlot, SinglePrevAnchorSlot
<1>3. QED
  BY <1>1, <1>2
     DEF Init, IndInv, Safety, Slots, SlotStates,
         NoRecycleWhilePresenting, NoRecycleWhileAnchor,
         AnchorDistinctFromPresentingAndReady, AnchorStrictlyPrecedesReady,
         AnchorClearedOnStop, LatestSerialMonotone,
         GenerationMismatchNeverPresented, NoLostSlots

LEMMA NextPreservesIndInv ==
  ASSUME SLOT_COUNT \in Nat, SLOT_COUNT >= 2,
         MAX_SERIAL \in Nat, MAX_SERIAL >= 2,
         MAX_GEN \in Nat, MAX_GEN >= 1,
         ANCHOR_PIN_ENABLED \in BOOLEAN,
         ALLOW_RECYCLE_WHILE_PRESENTING = FALSE,
         ALLOW_STALE_SERIAL_OVERWRITE = FALSE,
         ALLOW_STALE_GEN_PRESENT = FALSE,
         ALLOW_RECYCLE_ANCHOR = FALSE
  PROVE  IndInv /\ [Next]_vars => IndInv'
<1> SUFFICES ASSUME IndInv, [Next]_vars
             PROVE  IndInv'
  OBVIOUS
<1>1. CASE \E s \in Slots : ProducerAcquire(s)
  <2>a. PICK s \in Slots : ProducerAcquire(s)
    BY <1>1
  <2>1. \A t \in Slots : (slotState'[t] = "Presenting") <=> (t = presentingSlot')
    BY <2>a DEF ProducerAcquire, IndInv
  <2>2. \A t \in Slots : (slotState'[t] = "ReadyLatest") <=> (t = readySlot')
    BY <2>a DEF ProducerAcquire, IndInv
  <2>3. \A t \in Slots : (slotState'[t] = "PrevAnchor") <=> (t = prevAnchorSlot')
    BY <2>a DEF ProducerAcquire, IndInv
  <2>4. /\ Cardinality({t \in Slots : slotState'[t] = "Presenting"}) <= 1
        /\ Cardinality({t \in Slots : slotState'[t] = "ReadyLatest"}) <= 1
        /\ Cardinality({t \in Slots : slotState'[t] = "PrevAnchor"}) <= 1
    BY <2>1, <2>2, <2>3, CardLe1FromPtr
  <2>5. QED
    BY <2>a, <2>1, <2>2, <2>3, <2>4
       DEF ProducerAcquire, IndInv, Safety, TypeOK, Slots, SlotOrNone, SlotStates,
           SinglePresentingSlot, SingleReadySlot, SinglePrevAnchorSlot,
           NoRecycleWhilePresenting, NoRecycleWhileAnchor,
           AnchorDistinctFromPresentingAndReady, AnchorStrictlyPrecedesReady,
           AnchorClearedOnStop, LatestSerialMonotone,
           GenerationMismatchNeverPresented, NoLostSlots
<1>2. CASE \E s \in Slots : ProducerSubmit(s)
  <2>a. PICK s \in Slots : ProducerSubmit(s)
    BY <1>2
  <2>1. \A t \in Slots : (slotState'[t] = "Presenting") <=> (t = presentingSlot')
    BY <2>a DEF ProducerSubmit, IndInv
  <2>2. \A t \in Slots : (slotState'[t] = "ReadyLatest") <=> (t = readySlot')
    BY <2>a DEF ProducerSubmit, IndInv
  <2>3. \A t \in Slots : (slotState'[t] = "PrevAnchor") <=> (t = prevAnchorSlot')
    BY <2>a DEF ProducerSubmit, IndInv
  <2>4. /\ Cardinality({t \in Slots : slotState'[t] = "Presenting"}) <= 1
        /\ Cardinality({t \in Slots : slotState'[t] = "ReadyLatest"}) <= 1
        /\ Cardinality({t \in Slots : slotState'[t] = "PrevAnchor"}) <= 1
    BY <2>1, <2>2, <2>3, CardLe1FromPtr
  <2>5. QED
    BY <2>a, <2>1, <2>2, <2>3, <2>4
       DEF ProducerSubmit, IndInv, Safety, TypeOK, Slots, SlotOrNone, SlotStates,
           SinglePresentingSlot, SingleReadySlot, SinglePrevAnchorSlot,
           NoRecycleWhilePresenting, NoRecycleWhileAnchor,
           AnchorDistinctFromPresentingAndReady, AnchorStrictlyPrecedesReady,
           AnchorClearedOnStop, LatestSerialMonotone,
           GenerationMismatchNeverPresented, NoLostSlots
<1>3. CASE \E s \in Slots : GpuCompleteOk(s)
  <2>a. PICK s \in Slots : GpuCompleteOk(s)
    BY <1>3
  <2>1. \A t \in Slots : (slotState'[t] = "Presenting") <=> (t = presentingSlot')
    BY <2>a DEF GpuCompleteOk, IndInv, Safety, TypeOK, Slots
  <2>2. \A t \in Slots : (slotState'[t] = "ReadyLatest") <=> (t = readySlot')
    BY <2>a DEF GpuCompleteOk, IndInv, Safety, TypeOK, Slots
  <2>3. \A t \in Slots : (slotState'[t] = "PrevAnchor") <=> (t = prevAnchorSlot')
    BY <2>a DEF GpuCompleteOk, IndInv, Safety, TypeOK, Slots
  <2>4. /\ Cardinality({t \in Slots : slotState'[t] = "Presenting"}) <= 1
        /\ Cardinality({t \in Slots : slotState'[t] = "ReadyLatest"}) <= 1
        /\ Cardinality({t \in Slots : slotState'[t] = "PrevAnchor"}) <= 1
    BY <2>1, <2>2, <2>3, CardLe1FromPtr
  <2>5. QED
    BY <2>a, <2>1, <2>2, <2>3, <2>4
       DEF GpuCompleteOk, IndInv, Safety, TypeOK, Slots, SlotOrNone, SlotStates,
           SinglePresentingSlot, SingleReadySlot, SinglePrevAnchorSlot,
           NoRecycleWhilePresenting, NoRecycleWhileAnchor,
           AnchorDistinctFromPresentingAndReady, AnchorStrictlyPrecedesReady,
           AnchorClearedOnStop, LatestSerialMonotone,
           GenerationMismatchNeverPresented, NoLostSlots
<1>4. CASE \E s \in Slots : GpuCompleteError(s)
  <2>a. PICK s \in Slots : GpuCompleteError(s)
    BY <1>4
  <2>1. \A t \in Slots : (slotState'[t] = "Presenting") <=> (t = presentingSlot')
    BY <2>a DEF GpuCompleteError, IndInv
  <2>2. \A t \in Slots : (slotState'[t] = "ReadyLatest") <=> (t = readySlot')
    BY <2>a DEF GpuCompleteError, IndInv
  <2>3. \A t \in Slots : (slotState'[t] = "PrevAnchor") <=> (t = prevAnchorSlot')
    BY <2>a DEF GpuCompleteError, IndInv
  <2>4. /\ Cardinality({t \in Slots : slotState'[t] = "Presenting"}) <= 1
        /\ Cardinality({t \in Slots : slotState'[t] = "ReadyLatest"}) <= 1
        /\ Cardinality({t \in Slots : slotState'[t] = "PrevAnchor"}) <= 1
    BY <2>1, <2>2, <2>3, CardLe1FromPtr
  <2>5. QED
    BY <2>a, <2>1, <2>2, <2>3, <2>4
       DEF GpuCompleteError, IndInv, Safety, TypeOK, Slots, SlotOrNone, SlotStates,
           SinglePresentingSlot, SingleReadySlot, SinglePrevAnchorSlot,
           NoRecycleWhilePresenting, NoRecycleWhileAnchor,
           AnchorDistinctFromPresentingAndReady, AnchorStrictlyPrecedesReady,
           AnchorClearedOnStop, LatestSerialMonotone,
           GenerationMismatchNeverPresented, NoLostSlots
<1>5. CASE PresenterLatch
  <2>1. \A t \in Slots : (slotState'[t] = "Presenting") <=> (t = presentingSlot')
    BY <1>5 DEF PresenterLatch, IndInv, Safety, TypeOK, Slots
  <2>2. \A t \in Slots : (slotState'[t] = "ReadyLatest") <=> (t = readySlot')
    BY <1>5 DEF PresenterLatch, IndInv, Safety, TypeOK, Slots
  <2>3. \A t \in Slots : (slotState'[t] = "PrevAnchor") <=> (t = prevAnchorSlot')
    BY <1>5 DEF PresenterLatch, IndInv, Safety, TypeOK, Slots
  <2>4. /\ Cardinality({t \in Slots : slotState'[t] = "Presenting"}) <= 1
        /\ Cardinality({t \in Slots : slotState'[t] = "ReadyLatest"}) <= 1
        /\ Cardinality({t \in Slots : slotState'[t] = "PrevAnchor"}) <= 1
    BY <2>1, <2>2, <2>3, CardLe1FromPtr
  <2>5. QED
    BY <1>5, <2>1, <2>2, <2>3, <2>4
       DEF PresenterLatch, IndInv, Safety, TypeOK, Slots, SlotOrNone, SlotStates,
           SinglePresentingSlot, SingleReadySlot, SinglePrevAnchorSlot,
           NoRecycleWhilePresenting, NoRecycleWhileAnchor,
           AnchorDistinctFromPresentingAndReady, AnchorStrictlyPrecedesReady,
           AnchorClearedOnStop, LatestSerialMonotone,
           GenerationMismatchNeverPresented, NoLostSlots
<1>6. CASE PresenterFinish
  <2>1. \A t \in Slots : (slotState'[t] = "Presenting") <=> (t = presentingSlot')
    BY <1>6 DEF PresenterFinish, IndInv, Safety, TypeOK, Slots
  <2>2. \A t \in Slots : (slotState'[t] = "ReadyLatest") <=> (t = readySlot')
    BY <1>6 DEF PresenterFinish, IndInv, Safety, TypeOK, Slots
  <2>3. \A t \in Slots : (slotState'[t] = "PrevAnchor") <=> (t = prevAnchorSlot')
    BY <1>6 DEF PresenterFinish, IndInv, Safety, TypeOK, Slots
  <2>4. /\ Cardinality({t \in Slots : slotState'[t] = "Presenting"}) <= 1
        /\ Cardinality({t \in Slots : slotState'[t] = "ReadyLatest"}) <= 1
        /\ Cardinality({t \in Slots : slotState'[t] = "PrevAnchor"}) <= 1
    BY <2>1, <2>2, <2>3, CardLe1FromPtr
  <2>5. QED
    BY <1>6, <2>1, <2>2, <2>3, <2>4
       DEF PresenterFinish, IndInv, Safety, TypeOK, Slots, SlotOrNone, SlotStates,
           SinglePresentingSlot, SingleReadySlot, SinglePrevAnchorSlot,
           NoRecycleWhilePresenting, NoRecycleWhileAnchor,
           AnchorDistinctFromPresentingAndReady, AnchorStrictlyPrecedesReady,
           AnchorClearedOnStop, LatestSerialMonotone,
           GenerationMismatchNeverPresented, NoLostSlots
<1>7. CASE \E s \in Slots : BuggyEarlyRecycle(s)
  BY <1>7 DEF BuggyEarlyRecycle
<1>8. CASE \E s \in Slots : BuggyRecycleAnchor(s)
  BY <1>8 DEF BuggyRecycleAnchor
<1>9. CASE ResizeBumpGen
  <2>1. \A t \in Slots : (slotState'[t] = "Presenting") <=> (t = presentingSlot')
    BY <1>9 DEF ResizeBumpGen, IndInv, Safety, TypeOK, Slots
  <2>2. \A t \in Slots : (slotState'[t] = "ReadyLatest") <=> (t = readySlot')
    BY <1>9 DEF ResizeBumpGen, IndInv, Safety, TypeOK, Slots
  <2>3. \A t \in Slots : (slotState'[t] = "PrevAnchor") <=> (t = prevAnchorSlot')
    BY <1>9 DEF ResizeBumpGen, IndInv, Safety, TypeOK, Slots
  <2>4. /\ Cardinality({t \in Slots : slotState'[t] = "Presenting"}) <= 1
        /\ Cardinality({t \in Slots : slotState'[t] = "ReadyLatest"}) <= 1
        /\ Cardinality({t \in Slots : slotState'[t] = "PrevAnchor"}) <= 1
    BY <2>1, <2>2, <2>3, CardLe1FromPtr
  <2>4b. \A t \in Slots : slotGen'[t] <= currentGen'
    BY <1>9 DEF ResizeBumpGen, IndInv, Safety, TypeOK
  <2>5. QED
    BY <1>9, <2>1, <2>2, <2>3, <2>4, <2>4b
       DEF ResizeBumpGen, IndInv, Safety, TypeOK, Slots, SlotOrNone, SlotStates,
           SinglePresentingSlot, SingleReadySlot, SinglePrevAnchorSlot,
           NoRecycleWhilePresenting, NoRecycleWhileAnchor,
           AnchorDistinctFromPresentingAndReady, AnchorStrictlyPrecedesReady,
           AnchorClearedOnStop, LatestSerialMonotone,
           GenerationMismatchNeverPresented, NoLostSlots
<1>10. CASE Stop
  <2>1. \A t \in Slots : (slotState'[t] = "Presenting") <=> (t = presentingSlot')
    BY <1>10 DEF Stop, IndInv, Safety, TypeOK, Slots
  <2>2. \A t \in Slots : (slotState'[t] = "ReadyLatest") <=> (t = readySlot')
    BY <1>10 DEF Stop, IndInv, Safety, TypeOK, Slots
  <2>3. \A t \in Slots : (slotState'[t] = "PrevAnchor") <=> (t = prevAnchorSlot')
    BY <1>10 DEF Stop, IndInv, Safety, TypeOK, Slots
  <2>4. /\ Cardinality({t \in Slots : slotState'[t] = "Presenting"}) <= 1
        /\ Cardinality({t \in Slots : slotState'[t] = "ReadyLatest"}) <= 1
        /\ Cardinality({t \in Slots : slotState'[t] = "PrevAnchor"}) <= 1
    BY <2>1, <2>2, <2>3, CardLe1FromPtr
  <2>5. QED
    BY <1>10, <2>1, <2>2, <2>3, <2>4
       DEF Stop, IndInv, Safety, TypeOK, Slots, SlotOrNone, SlotStates,
           SinglePresentingSlot, SingleReadySlot, SinglePrevAnchorSlot,
           NoRecycleWhilePresenting, NoRecycleWhileAnchor,
           AnchorDistinctFromPresentingAndReady, AnchorStrictlyPrecedesReady,
           AnchorClearedOnStop, LatestSerialMonotone,
           GenerationMismatchNeverPresented, NoLostSlots
<1>11. CASE QuiescentDone
  BY <1>11 DEF QuiescentDone, vars, IndInv, Safety, TypeOK, Slots, SlotOrNone, SlotStates,
               SinglePresentingSlot, SingleReadySlot, SinglePrevAnchorSlot,
               NoRecycleWhilePresenting, NoRecycleWhileAnchor,
               AnchorDistinctFromPresentingAndReady, AnchorStrictlyPrecedesReady,
               AnchorClearedOnStop, LatestSerialMonotone,
               GenerationMismatchNeverPresented, NoLostSlots
<1>12. CASE UNCHANGED vars
  BY <1>12 DEF vars, IndInv, Safety, TypeOK, Slots, SlotOrNone, SlotStates,
               SinglePresentingSlot, SingleReadySlot, SinglePrevAnchorSlot,
               NoRecycleWhilePresenting, NoRecycleWhileAnchor,
               AnchorDistinctFromPresentingAndReady, AnchorStrictlyPrecedesReady,
               AnchorClearedOnStop, LatestSerialMonotone,
               GenerationMismatchNeverPresented, NoLostSlots
<1>13. QED
  BY <1>1, <1>2, <1>3, <1>4, <1>5, <1>6, <1>7, <1>8, <1>9, <1>10, <1>11, <1>12
     DEF Next

THEOREM NormalSafety ==
  ASSUME SLOT_COUNT \in Nat, SLOT_COUNT >= 2,
         MAX_SERIAL \in Nat, MAX_SERIAL >= 2,
         MAX_GEN \in Nat, MAX_GEN >= 1,
         ANCHOR_PIN_ENABLED \in BOOLEAN,
         ALLOW_RECYCLE_WHILE_PRESENTING = FALSE,
         ALLOW_STALE_SERIAL_OVERWRITE = FALSE,
         ALLOW_STALE_GEN_PRESENT = FALSE,
         ALLOW_RECYCLE_ANCHOR = FALSE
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
