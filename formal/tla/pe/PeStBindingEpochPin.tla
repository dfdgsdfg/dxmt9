---- MODULE PeStBindingEpochPin ----
EXTENDS Naturals, FiniteSets

\* Bounded temporal safety & liveness model for F-REC-1.8:
\* ST Epoch-Pinned Child Binding Non-Volatile Plane (`PeStBindingPinCache`).
\*
\* Models warm pin hits and borrowed-slot null unbinds in Plane 1 (.textnv,
\* zero atomics) vs. pin misses, cold/StateBlock/SWVP overwrites, epoch sweeps
\* with exact wraparound remap (MaxEpoch -> 2, MaxEpoch - 1 -> 1, next = 3),
\* unbound eviction, and Reset/teardown drainAll in Plane 2 (.text).
\*
\* Negative controls inject:
\*   1. InjectEvictBorrowed: EndEpoch evicts a pin referenced by a live borrowed slot.
\*   2. InjectReleaseBorrowedSlot: Plane 2 overwrite releases a borrowed slot.
\*   3. InjectReleaseBeforeClearStamp: eviction releases private ref with stPinEpoch /= 0.
\*   4. InjectAtomicInTextNv: executes an atomic/sync op inside .textnv.

CONSTANTS
  MaxEpoch,
  MaxPub,
  MaxPriv,
  InjectEvictBorrowed,
  InjectReleaseBorrowedSlot,
  InjectReleaseBeforeClearStamp,
  InjectAtomicInTextNv

Objs == {1, 2}
Slots == {1, 2}

VARIABLES
  pub,
  priv,
  total,
  destroyed,
  destroyCount,
  stPinEpoch,
  slotObj,
  slotBorrowed,
  currentEpoch,
  inTextNv,
  atomicInTextNv,
  releasedWithNonZeroStamp

vars == <<
  pub,
  priv,
  total,
  destroyed,
  destroyCount,
  stPinEpoch,
  slotObj,
  slotBorrowed,
  currentEpoch,
  inTextNv,
  atomicInTextNv,
  releasedWithNonZeroStamp
>>

DirectCount(o) ==
  Cardinality({s \in Slots : slotObj[s] = o /\ ~slotBorrowed[s]})

IsBorrowed(o) ==
  \E s \in Slots : slotObj[s] = o /\ slotBorrowed[s]

PinBit(o) ==
  IF stPinEpoch[o] /= 0 THEN 1 ELSE 0

ExpectedPriv(o) == PinBit(o) + DirectCount(o)
ExpectedTotal(o) == (IF pub[o] > 0 THEN 1 ELSE 0) + priv[o]
AppCanReference(o) == ~destroyed[o] /\ (pub[o] > 0 \/ IsBorrowed(o) \/ DirectCount(o) > 0)

TypeOK ==
  /\ pub \in [Objs -> 0..MaxPub]
  /\ priv \in [Objs -> 0..MaxPriv]
  /\ total \in [Objs -> 0..(MaxPriv + 1)]
  /\ destroyed \in [Objs -> BOOLEAN]
  /\ destroyCount \in [Objs -> 0..2]
  /\ stPinEpoch \in [Objs -> 0..MaxEpoch]
  /\ slotObj \in [Slots -> {0, 1, 2}]
  /\ slotBorrowed \in [Slots -> BOOLEAN]
  /\ currentEpoch \in 1..MaxEpoch
  /\ inTextNv \in BOOLEAN
  /\ atomicInTextNv \in BOOLEAN
  /\ releasedWithNonZeroStamp \in BOOLEAN

Init ==
  /\ pub = [o \in Objs |-> 1]
  /\ priv = [o \in Objs |-> 0]
  /\ total = [o \in Objs |-> 1]
  /\ destroyed = [o \in Objs |-> FALSE]
  /\ destroyCount = [o \in Objs |-> 0]
  /\ stPinEpoch = [o \in Objs |-> 0]
  /\ slotObj = [s \in Slots |-> 0]
  /\ slotBorrowed = [s \in Slots |-> FALSE]
  /\ currentEpoch = 1
  /\ inTextNv = FALSE
  /\ atomicInTextNv = FALSE
  /\ releasedWithNonZeroStamp = FALSE

\* Plane 1 (.textnv, 0 atomics): warm pin hit onto empty or borrowed slot.
StBindPinnedHitNv(s, o) ==
  /\ AppCanReference(o)
  /\ stPinEpoch[o] /= 0
  /\ (slotObj[s] = 0 \/ slotBorrowed[s])
  /\ slotObj[s] /= o
  /\ slotObj' = [slotObj EXCEPT ![s] = o]
  /\ slotBorrowed' = [slotBorrowed EXCEPT ![s] = TRUE]
  /\ stPinEpoch' = [stPinEpoch EXCEPT ![o] = currentEpoch]
  /\ inTextNv' = TRUE
  /\ UNCHANGED <<pub, priv, total, destroyed, destroyCount, currentEpoch,
                 atomicInTextNv, releasedWithNonZeroStamp>>

\* Plane 1 (.textnv, 0 atomics): null unbind from a borrowed slot.
StUnbindBorrowedNv(s) ==
  /\ slotObj[s] /= 0
  /\ slotBorrowed[s]
  /\ slotObj' = [slotObj EXCEPT ![s] = 0]
  /\ slotBorrowed' = [slotBorrowed EXCEPT ![s] = FALSE]
  /\ inTextNv' = TRUE
  /\ UNCHANGED <<pub, priv, total, destroyed, destroyCount, stPinEpoch,
                 currentEpoch, atomicInTextNv, releasedWithNonZeroStamp>>

\* Plane 2 (.text): pin miss or overwrite of a direct-owned slot.
StBindPinMissSync(s, o) ==
  /\ AppCanReference(o)
  /\ (stPinEpoch[o] = 0 \/ (slotObj[s] /= 0 /\ ~slotBorrowed[s]))
  /\ slotObj[s] /= o
  /\ LET prev == slotObj[s]
         needAcq == stPinEpoch[o] = 0
         needRel == prev /= 0 /\ (~slotBorrowed[s] \/ InjectReleaseBorrowedSlot)
         acqDelta == [x \in Objs |-> IF needAcq /\ x = o THEN 1 ELSE 0]
         relDelta == [x \in Objs |-> IF needRel /\ x = prev THEN 1 ELSE 0]
         newPriv == [x \in Objs |-> priv[x] + acqDelta[x] - relDelta[x]]
         newTotal == [x \in Objs |-> total[x] + acqDelta[x] - relDelta[x]]
     IN
       /\ (needAcq => priv[o] < MaxPriv)
       /\ (needRel => priv[prev] + acqDelta[prev] > 0 /\ total[prev] + acqDelta[prev] > 0)
       /\ priv' = newPriv
       /\ total' = newTotal
       /\ destroyed' = [x \in Objs |-> destroyed[x] \/ newTotal[x] = 0]
       /\ destroyCount' = [x \in Objs |->
            IF ~destroyed[x] /\ newTotal[x] = 0 /\ destroyCount[x] < 2
            THEN destroyCount[x] + 1 ELSE destroyCount[x]]
       /\ stPinEpoch' = [stPinEpoch EXCEPT ![o] = currentEpoch]
       /\ slotObj' = [slotObj EXCEPT ![s] = o]
       /\ slotBorrowed' = [slotBorrowed EXCEPT ![s] = TRUE]
       /\ inTextNv' = FALSE
       /\ UNCHANGED <<pub, currentEpoch, atomicInTextNv, releasedWithNonZeroStamp>>

\* Plane 2 (.text): cold/StateBlock/SWVP overwrite acquiring a direct slot ref.
ColdOverwriteSlotSync(s, o) ==
  /\ AppCanReference(o)
  /\ slotObj[s] /= o
  /\ LET prev == slotObj[s]
         needRel == prev /= 0 /\ (~slotBorrowed[s] \/ InjectReleaseBorrowedSlot)
         acqDelta == [x \in Objs |-> IF x = o THEN 1 ELSE 0]
         relDelta == [x \in Objs |-> IF needRel /\ x = prev THEN 1 ELSE 0]
         newPriv == [x \in Objs |-> priv[x] + acqDelta[x] - relDelta[x]]
         newTotal == [x \in Objs |-> total[x] + acqDelta[x] - relDelta[x]]
     IN
       /\ priv[o] < MaxPriv
       /\ (needRel => priv[prev] + acqDelta[prev] > 0 /\ total[prev] + acqDelta[prev] > 0)
       /\ priv' = newPriv
       /\ total' = newTotal
       /\ destroyed' = [x \in Objs |-> destroyed[x] \/ newTotal[x] = 0]
       /\ destroyCount' = [x \in Objs |->
            IF ~destroyed[x] /\ newTotal[x] = 0 /\ destroyCount[x] < 2
            THEN destroyCount[x] + 1 ELSE destroyCount[x]]
       /\ slotObj' = [slotObj EXCEPT ![s] = o]
       /\ slotBorrowed' = [slotBorrowed EXCEPT ![s] = FALSE]
       /\ inTextNv' = FALSE
       /\ UNCHANGED <<pub, stPinEpoch, currentEpoch, atomicInTextNv, releasedWithNonZeroStamp>>

\* Concurrent public AddRef (when app already holds a public ref).
ExternalAddRefPublic(o) ==
  /\ ~destroyed[o]
  /\ pub[o] >= 1
  /\ pub[o] < MaxPub
  /\ pub' = [pub EXCEPT ![o] = pub[o] + 1]
  /\ UNCHANGED <<priv, total, destroyed, destroyCount, stPinEpoch, slotObj,
                 slotBorrowed, currentEpoch, inTextNv, atomicInTextNv,
                 releasedWithNonZeroStamp>>

\* Concurrent public Release (1->0 drops public credit; destroys iff total == 1).
ExternalReleasePublic(o) ==
  /\ ~destroyed[o]
  /\ pub[o] >= 1
  /\ pub' = [pub EXCEPT ![o] = pub[o] - 1]
  /\ IF pub[o] = 1 THEN
       /\ total' = [total EXCEPT ![o] = total[o] - 1]
       /\ IF total[o] = 1 THEN
            /\ destroyed' = [destroyed EXCEPT ![o] = TRUE]
            /\ destroyCount' = [destroyCount EXCEPT ![o] =
                 IF destroyCount[o] < 2 THEN destroyCount[o] + 1 ELSE 2]
          ELSE
            /\ UNCHANGED <<destroyed, destroyCount>>
     ELSE
       /\ UNCHANGED <<total, destroyed, destroyCount>>
  /\ UNCHANGED <<priv, stPinEpoch, slotObj, slotBorrowed, currentEpoch,
                 inTextNv, atomicInTextNv, releasedWithNonZeroStamp>>

\* Plane 2 (.text): Present epoch sweep with exact wraparound remap at MaxEpoch.
EndEpochPresent ==
  /\ LET refreshed == [o \in Objs |->
           IF stPinEpoch[o] /= 0 /\ IsBorrowed(o) THEN currentEpoch ELSE stPinEpoch[o]]
         evicted == [o \in Objs |->
           /\ refreshed[o] /= 0
           /\ ( (currentEpoch - refreshed[o] >= 2 /\ ~IsBorrowed(o))
                \/ (InjectEvictBorrowed /\ IsBorrowed(o)) )]
         newStamp == [o \in Objs |->
           IF evicted[o] THEN
             IF InjectReleaseBeforeClearStamp THEN refreshed[o] ELSE 0
           ELSE IF refreshed[o] = 0 THEN 0
           ELSE IF currentEpoch = MaxEpoch THEN
             IF refreshed[o] = MaxEpoch THEN 2
             ELSE IF refreshed[o] = MaxEpoch - 1 THEN 1
             ELSE 0
           ELSE refreshed[o]]
         newPriv == [o \in Objs |-> IF evicted[o] THEN priv[o] - 1 ELSE priv[o]]
         newTotal == [o \in Objs |-> IF evicted[o] THEN total[o] - 1 ELSE total[o]]
     IN
       /\ priv' = newPriv
       /\ total' = newTotal
       /\ stPinEpoch' = newStamp
       /\ releasedWithNonZeroStamp' =
            (releasedWithNonZeroStamp \/ (\E o \in Objs : evicted[o] /\ newStamp[o] /= 0))
       /\ destroyed' = [o \in Objs |-> destroyed[o] \/ newTotal[o] = 0]
       /\ destroyCount' = [o \in Objs |->
            IF ~destroyed[o] /\ newTotal[o] = 0 /\ destroyCount[o] < 2
            THEN destroyCount[o] + 1 ELSE destroyCount[o]]
       /\ currentEpoch' = IF currentEpoch = MaxEpoch THEN 3 ELSE currentEpoch + 1
       /\ inTextNv' = FALSE
       /\ UNCHANGED <<pub, slotObj, slotBorrowed, atomicInTextNv>>

\* Plane 2 (.text): Reset/teardown releases direct slots then drains all pins.
ResetDrainAll ==
  /\ (\E s \in Slots : slotObj[s] /= 0) \/ (\E o \in Objs : stPinEpoch[o] /= 0)
  /\ LET relDir == [o \in Objs |-> DirectCount(o)]
         relPin == [o \in Objs |-> PinBit(o)]
         newPriv == [o \in Objs |-> priv[o] - relDir[o] - relPin[o]]
         newTotal == [o \in Objs |-> total[o] - relDir[o] - relPin[o]]
         newStamp == [o \in Objs |->
           IF InjectReleaseBeforeClearStamp /\ stPinEpoch[o] /= 0 THEN stPinEpoch[o] ELSE 0]
     IN
       /\ priv' = newPriv
       /\ total' = newTotal
       /\ stPinEpoch' = newStamp
       /\ releasedWithNonZeroStamp' =
            (releasedWithNonZeroStamp \/ (\E o \in Objs : relPin[o] = 1 /\ newStamp[o] /= 0))
       /\ destroyed' = [o \in Objs |-> destroyed[o] \/ newTotal[o] = 0]
       /\ destroyCount' = [o \in Objs |->
            IF ~destroyed[o] /\ newTotal[o] = 0 /\ destroyCount[o] < 2
            THEN destroyCount[o] + 1 ELSE destroyCount[o]]
       /\ slotObj' = [s \in Slots |-> 0]
       /\ slotBorrowed' = [s \in Slots |-> FALSE]
       /\ inTextNv' = FALSE
       /\ UNCHANGED <<pub, currentEpoch, atomicInTextNv>>

AtomicFaultInTextNv ==
  /\ InjectAtomicInTextNv
  /\ inTextNv
  /\ atomicInTextNv' = TRUE
  /\ UNCHANGED <<pub, priv, total, destroyed, destroyCount, stPinEpoch,
                 slotObj, slotBorrowed, currentEpoch, inTextNv,
                 releasedWithNonZeroStamp>>

ExitNv ==
  /\ inTextNv
  /\ inTextNv' = FALSE
  /\ UNCHANGED <<pub, priv, total, destroyed, destroyCount, stPinEpoch,
                 slotObj, slotBorrowed, currentEpoch, atomicInTextNv,
                 releasedWithNonZeroStamp>>

Next ==
  \/ \E s \in Slots, o \in Objs : StBindPinnedHitNv(s, o)
  \/ \E s \in Slots : StUnbindBorrowedNv(s)
  \/ \E s \in Slots, o \in Objs : StBindPinMissSync(s, o)
  \/ \E s \in Slots, o \in Objs : ColdOverwriteSlotSync(s, o)
  \/ \E o \in Objs : ExternalAddRefPublic(o)
  \/ \E o \in Objs : ExternalReleasePublic(o)
  \/ EndEpochPresent
  \/ ResetDrainAll
  \/ AtomicFaultInTextNv
  \/ ExitNv

Spec == Init /\ [][Next]_vars

FairSpec ==
  Spec
  /\ WF_vars(EndEpochPresent)

\* --- Safety Invariants ---

NoAtomicInTextNv ==
  ~atomicInTextNv

StampClearedBeforeRelease ==
  ~releasedWithNonZeroStamp

BorrowedImpliesPinned ==
  \A s \in Slots : (slotObj[s] /= 0 /\ slotBorrowed[s]) => stPinEpoch[slotObj[s]] /= 0

RefConservation ==
  \A o \in Objs :
    /\ priv[o] = ExpectedPriv(o)
    /\ total[o] = ExpectedTotal(o)

NoUseAfterFreeOrPrematureDestroy ==
  \A o \in Objs : destroyed[o] => (pub[o] = 0 /\ priv[o] = 0 /\ total[o] = 0)

AtMostOnceDestroy ==
  \A o \in Objs : destroyCount[o] <= 1

\* --- Liveness Property ---

UnboundOrphanEventuallyDestroyed ==
  \A o \in Objs :
    (pub[o] = 0 /\ ~IsBorrowed(o) /\ DirectCount(o) = 0 /\ stPinEpoch[o] /= 0) ~> destroyed[o]

====
