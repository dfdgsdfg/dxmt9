---- MODULE DenseResourceIdAndSpscQueue ----
EXTENDS Naturals, Sequences, TLC

\* Formal safety model for Wave D:
\* 1) Device-local dense slot table (`DenseDeviceSlotTable` & lock-free
\*    `WireObjectRegistry`) with monotonically advancing generation tags that
\*    prevent ABA stale resolution across slot reuse.
\* 2) DirectEncodeQueue monotonic completion deque (`pending_`) + GPU waterline
\*    retirement: no pending completion record may be retired before the GPU
\*    waterline passes its sequence ID, and completion deque remains strictly
\*    ordered.

CONSTANTS
  SkipGenerationBump,
  RetireBeforeWaterline

Slots == {1, 2}
MaxObj == 3
MaxSeq == 3

VARIABLES
  \* Dense slot table state
  slotOcc,        \* [Slots -> BOOLEAN]
  slotGen,        \* [Slots -> Nat]
  slotObj,        \* [Slots -> 0..MaxObj]
  nextObj,        \* 1..(MaxObj + 1)
  \* Remembered stale identity {slot, gen, obj} from an erased object
  staleValid,     \* BOOLEAN
  staleSlot,      \* Slots
  staleGen,       \* Nat
  staleObj,       \* 0..MaxObj
  abaFault,       \* BOOLEAN
  \* DirectEncodeQueue SPSC completion deque & GPU waterline
  admittedSeq,    \* 0..MaxSeq
  completedSeq,   \* 0..MaxSeq
  pendingDeque,   \* Sequence of seqIds
  retireFault     \* BOOLEAN

vars == <<
  slotOcc, slotGen, slotObj, nextObj,
  staleValid, staleSlot, staleGen, staleObj, abaFault,
  admittedSeq, completedSeq, pendingDeque, retireFault
>>

Init ==
  /\ slotOcc = [s \in Slots |-> FALSE]
  /\ slotGen = [s \in Slots |-> 1]
  /\ slotObj = [s \in Slots |-> 0]
  /\ nextObj = 1
  /\ staleValid = FALSE
  /\ staleSlot = 1
  /\ staleGen = 0
  /\ staleObj = 0
  /\ abaFault = FALSE
  /\ admittedSeq = 0
  /\ completedSeq = 0
  /\ pendingDeque = <<>>
  /\ retireFault = FALSE

InsertSlot(s) ==
  /\ nextObj <= MaxObj
  /\ s \in Slots
  /\ ~slotOcc[s]
  /\ slotOcc' = [slotOcc EXCEPT ![s] = TRUE]
  /\ slotObj' = [slotObj EXCEPT ![s] = nextObj]
  /\ nextObj' = nextObj + 1
  /\ UNCHANGED <<slotGen, staleValid, staleSlot, staleGen, staleObj, abaFault,
                 admittedSeq, completedSeq, pendingDeque, retireFault>>

EraseSlot(s) ==
  /\ s \in Slots
  /\ slotOcc[s]
  /\ slotOcc' = [slotOcc EXCEPT ![s] = FALSE]
  /\ slotObj' = [slotObj EXCEPT ![s] = 0]
  /\ slotGen' = IF SkipGenerationBump
                THEN slotGen
                ELSE [slotGen EXCEPT ![s] = @ + 1]
  /\ staleValid' = TRUE
  /\ staleSlot' = s
  /\ staleGen' = slotGen[s]
  /\ staleObj' = slotObj[s]
  /\ UNCHANGED <<nextObj, abaFault, admittedSeq, completedSeq, pendingDeque, retireFault>>

LookupStale ==
  /\ staleValid
  /\ IF slotOcc[staleSlot] /\ slotGen[staleSlot] = staleGen /\ slotObj[staleSlot] /= staleObj
     THEN abaFault' = TRUE
     ELSE UNCHANGED abaFault
  /\ UNCHANGED <<slotOcc, slotGen, slotObj, nextObj,
                 staleValid, staleSlot, staleGen, staleObj,
                 admittedSeq, completedSeq, pendingDeque, retireFault>>

AdmitAndRecordPending ==
  /\ admittedSeq < MaxSeq
  /\ LET nextSeq == admittedSeq + 1
     IN /\ admittedSeq' = nextSeq
        /\ pendingDeque' = Append(pendingDeque, nextSeq)
  /\ UNCHANGED <<slotOcc, slotGen, slotObj, nextObj,
                 staleValid, staleSlot, staleGen, staleObj, abaFault,
                 completedSeq, retireFault>>

GpuComplete ==
  /\ completedSeq < admittedSeq
  /\ completedSeq' = completedSeq + 1
  /\ UNCHANGED <<slotOcc, slotGen, slotObj, nextObj,
                 staleValid, staleSlot, staleGen, staleObj, abaFault,
                 admittedSeq, pendingDeque, retireFault>>

RetireFront ==
  /\ Len(pendingDeque) > 0
  /\ LET frontSeq == Head(pendingDeque)
     IN /\ (RetireBeforeWaterline \/ frontSeq <= completedSeq)
        /\ pendingDeque' = Tail(pendingDeque)
        /\ IF frontSeq > completedSeq
           THEN retireFault' = TRUE
           ELSE UNCHANGED retireFault
  /\ UNCHANGED <<slotOcc, slotGen, slotObj, nextObj,
                 staleValid, staleSlot, staleGen, staleObj, abaFault,
                 admittedSeq, completedSeq>>

Terminated ==
  /\ nextObj > MaxObj
  /\ admittedSeq = MaxSeq
  /\ completedSeq = MaxSeq
  /\ Len(pendingDeque) = 0
  /\ \A s \in Slots : ~slotOcc[s]
  /\ UNCHANGED vars

Next ==
  \/ \E s \in Slots : InsertSlot(s)
  \/ \E s \in Slots : EraseSlot(s)
  \/ LookupStale
  \/ AdmitAndRecordPending
  \/ GpuComplete
  \/ RetireFront
  \/ Terminated

Spec == Init /\ [][Next]_vars

DequeStrictlyOrdered ==
  \A i \in 1..Len(pendingDeque) :
    \A j \in 1..Len(pendingDeque) :
      i < j => pendingDeque[i] < pendingDeque[j]

TypeOK ==
  /\ admittedSeq \in 0..MaxSeq
  /\ completedSeq \in 0..MaxSeq
  /\ completedSeq <= admittedSeq
  /\ abaFault \in BOOLEAN
  /\ retireFault \in BOOLEAN

NoAbaStaleLookup == ~abaFault
NoRetireBeforeGpuWaterline == ~retireFault

====
