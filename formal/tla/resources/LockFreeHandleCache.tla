---- MODULE LockFreeHandleCache ----
(*
 * Safety model for DXMT9 Wave 2: Lock-Free Encode-Thread HandleArena Lookup Cache.
 *
 * Models seqlock/even-odd `structureEpoch` synchronization between arena
 * writers (`Insert`, `RotateBacking`, `Reclaim`) holding `unique_lock` and
 * the encode thread's `EncodeHandleCache`:
 *  - Every structural mutation (`Insert`, `RotateBacking`, `Reclaim`)
 *    transitions `structureEpoch` odd (begin write) -> even (end write).
 *  - `EncodeHandleCache` hits without taking `shared_mutex` only when
 *    `observedEpoch` is even, matches `structureEpoch` before AND after
 *    reading the cached slot, and invalidates in O(1) via `cacheGen` bump on
 *    mismatch.
 *
 * Counterexamples:
 *  - FaultIgnoreReclaimEpoch = TRUE: skips bumping `structureEpoch` on
 *    `Reclaim` -> cache returns reclaimed/re-allocated slot (`NoStaleRecordRead`
 *    violated).
 *  - FaultIgnoreRenameEpoch = TRUE: skips bumping `structureEpoch` on
 *    `RotateBacking` -> cache returns stale buffer backing
 *    (`ObservedBackingMatchesActive` violated).
 *)
EXTENDS Naturals

CONSTANTS
  NumSlots,
  MaxEpochOps,
  FaultIgnoreReclaimEpoch,
  FaultIgnoreRenameEpoch

ASSUME NumSlots \in Nat /\ NumSlots >= 1
ASSUME MaxEpochOps \in Nat /\ MaxEpochOps >= 1
ASSUME FaultIgnoreReclaimEpoch \in BOOLEAN
ASSUME FaultIgnoreRenameEpoch \in BOOLEAN

Slots == 1..NumSlots

VARIABLES
  slotAlive,
  slotGen,
  slotBacking,
  structureEpoch,
  writerPhase,
  writerSlot,
  cacheObservedEpoch,
  cacheGen,
  cacheSlotValid,
  cacheSlotGen,
  cacheSlotBacking,
  readGenMatch,
  readBackingMatch

vars == <<slotAlive, slotGen, slotBacking, structureEpoch, writerPhase,
          writerSlot, cacheObservedEpoch, cacheGen, cacheSlotValid,
          cacheSlotGen, cacheSlotBacking, readGenMatch, readBackingMatch>>

Even(e) == (e % 2) = 0

TypeInvariant ==
  /\ slotAlive \in [Slots -> BOOLEAN]
  /\ slotGen \in [Slots -> 1..(MaxEpochOps + 2)]
  /\ slotBacking \in [Slots -> 0..(MaxEpochOps + 2)]
  /\ structureEpoch \in 2..(2 * MaxEpochOps + 2)
  /\ writerPhase \in {"Idle", "Insert", "Rename", "Reclaim"}
  /\ writerSlot \in (Slots \cup {0})
  /\ cacheObservedEpoch \in 2..(2 * MaxEpochOps + 2)
  /\ cacheGen \in 1..(MaxEpochOps + 2)
  /\ cacheSlotValid \in [Slots -> BOOLEAN]
  /\ cacheSlotGen \in [Slots -> 1..(MaxEpochOps + 2)]
  /\ cacheSlotBacking \in [Slots -> 0..(MaxEpochOps + 2)]
  /\ readGenMatch \in BOOLEAN
  /\ readBackingMatch \in BOOLEAN

Init ==
  /\ slotAlive = [s \in Slots |-> FALSE]
  /\ slotGen = [s \in Slots |-> 1]
  /\ slotBacking = [s \in Slots |-> 0]
  /\ structureEpoch = 2
  /\ writerPhase = "Idle"
  /\ writerSlot = 0
  /\ cacheObservedEpoch = 2
  /\ cacheGen = 1
  /\ cacheSlotValid = [s \in Slots |-> FALSE]
  /\ cacheSlotGen = [s \in Slots |-> 1]
  /\ cacheSlotBacking = [s \in Slots |-> 0]
  /\ readGenMatch = TRUE
  /\ readBackingMatch = TRUE

BeginInsert(s) ==
  /\ writerPhase = "Idle"
  /\ ~slotAlive[s]
  /\ structureEpoch + 2 <= 2 * MaxEpochOps + 2
  /\ slotGen[s] + 1 <= MaxEpochOps + 2
  /\ slotBacking[s] + 1 <= MaxEpochOps + 2
  /\ writerPhase' = "Insert"
  /\ writerSlot' = s
  /\ structureEpoch' = structureEpoch + 1
  /\ UNCHANGED <<slotAlive, slotGen, slotBacking, cacheObservedEpoch, cacheGen,
                 cacheSlotValid, cacheSlotGen, cacheSlotBacking,
                 readGenMatch, readBackingMatch>>

FinishInsert ==
  /\ writerPhase = "Insert"
  /\ LET s == writerSlot IN
     /\ slotAlive' = [slotAlive EXCEPT ![s] = TRUE]
     /\ slotBacking' = [slotBacking EXCEPT ![s] = @ + 1]
     /\ structureEpoch' = structureEpoch + 1
     /\ writerPhase' = "Idle"
     /\ writerSlot' = 0
  /\ UNCHANGED <<slotGen, cacheObservedEpoch, cacheGen, cacheSlotValid,
                 cacheSlotGen, cacheSlotBacking, readGenMatch, readBackingMatch>>

BeginRename(s) ==
  /\ writerPhase = "Idle"
  /\ slotAlive[s]
  /\ structureEpoch + 2 <= 2 * MaxEpochOps + 2
  /\ slotBacking[s] + 1 <= MaxEpochOps + 2
  /\ writerPhase' = "Rename"
  /\ writerSlot' = s
  /\ structureEpoch' = IF FaultIgnoreRenameEpoch THEN structureEpoch ELSE structureEpoch + 1
  /\ UNCHANGED <<slotAlive, slotGen, slotBacking, cacheObservedEpoch, cacheGen,
                 cacheSlotValid, cacheSlotGen, cacheSlotBacking,
                 readGenMatch, readBackingMatch>>

FinishRename ==
  /\ writerPhase = "Rename"
  /\ LET s == writerSlot IN
     /\ slotBacking' = [slotBacking EXCEPT ![s] = @ + 1]
     /\ structureEpoch' = IF FaultIgnoreRenameEpoch THEN structureEpoch ELSE structureEpoch + 1
     /\ writerPhase' = "Idle"
     /\ writerSlot' = 0
  /\ UNCHANGED <<slotAlive, slotGen, cacheObservedEpoch, cacheGen,
                 cacheSlotValid, cacheSlotGen, cacheSlotBacking,
                 readGenMatch, readBackingMatch>>

BeginReclaim(s) ==
  /\ writerPhase = "Idle"
  /\ slotAlive[s]
  /\ structureEpoch + 2 <= 2 * MaxEpochOps + 2
  /\ slotGen[s] + 1 <= MaxEpochOps + 2
  /\ writerPhase' = "Reclaim"
  /\ writerSlot' = s
  /\ structureEpoch' = IF FaultIgnoreReclaimEpoch THEN structureEpoch ELSE structureEpoch + 1
  /\ UNCHANGED <<slotAlive, slotGen, slotBacking, cacheObservedEpoch, cacheGen,
                 cacheSlotValid, cacheSlotGen, cacheSlotBacking,
                 readGenMatch, readBackingMatch>>

FinishReclaim ==
  /\ writerPhase = "Reclaim"
  /\ LET s == writerSlot IN
     /\ slotAlive' = [slotAlive EXCEPT ![s] = FALSE]
     /\ slotGen' = [slotGen EXCEPT ![s] = @ + 1]
     /\ structureEpoch' = IF FaultIgnoreReclaimEpoch THEN structureEpoch ELSE structureEpoch + 1
     /\ writerPhase' = "Idle"
     /\ writerSlot' = 0
  /\ UNCHANGED <<slotBacking, cacheObservedEpoch, cacheGen, cacheSlotValid,
                 cacheSlotGen, cacheSlotBacking, readGenMatch, readBackingMatch>>

EncodeFastHit(s, expectedGen) ==
  /\ expectedGen \in 1..(MaxEpochOps + 2)
  /\ Even(structureEpoch)
  /\ cacheObservedEpoch = structureEpoch
  /\ cacheSlotValid[s]
  /\ cacheSlotGen[s] = expectedGen
  /\ readGenMatch' = (slotAlive[s] /\ slotGen[s] = expectedGen)
  /\ readBackingMatch' = (cacheSlotBacking[s] = slotBacking[s])
  /\ UNCHANGED <<slotAlive, slotGen, slotBacking, structureEpoch, writerPhase,
                 writerSlot, cacheObservedEpoch, cacheGen, cacheSlotValid,
                 cacheSlotGen, cacheSlotBacking>>

EncodeLockedMiss(s) ==
  /\ writerPhase = "Idle"
  /\ cacheGen + 1 <= MaxEpochOps + 2
  /\ \/ /\ cacheObservedEpoch # structureEpoch
        /\ cacheObservedEpoch' = structureEpoch
        /\ cacheGen' = cacheGen + 1
        /\ LET baseValid == [x \in Slots |-> FALSE] IN
           IF slotAlive[s] THEN
             /\ cacheSlotValid' = [baseValid EXCEPT ![s] = TRUE]
             /\ cacheSlotGen' = [cacheSlotGen EXCEPT ![s] = slotGen[s]]
             /\ cacheSlotBacking' = [cacheSlotBacking EXCEPT ![s] = slotBacking[s]]
           ELSE
             /\ cacheSlotValid' = baseValid
             /\ UNCHANGED <<cacheSlotGen, cacheSlotBacking>>
     \/ /\ cacheObservedEpoch = structureEpoch
        /\ ~cacheSlotValid[s]
        /\ UNCHANGED <<cacheObservedEpoch, cacheGen>>
        /\ IF slotAlive[s] THEN
             /\ cacheSlotValid' = [cacheSlotValid EXCEPT ![s] = TRUE]
             /\ cacheSlotGen' = [cacheSlotGen EXCEPT ![s] = slotGen[s]]
             /\ cacheSlotBacking' = [cacheSlotBacking EXCEPT ![s] = slotBacking[s]]
           ELSE
             /\ UNCHANGED <<cacheSlotValid, cacheSlotGen, cacheSlotBacking>>
  /\ readGenMatch' = TRUE
  /\ readBackingMatch' = TRUE
  /\ UNCHANGED <<slotAlive, slotGen, slotBacking, structureEpoch, writerPhase, writerSlot>>

Next ==
  \/ \E s \in Slots : BeginInsert(s)
  \/ FinishInsert
  \/ \E s \in Slots : BeginRename(s)
  \/ FinishRename
  \/ \E s \in Slots : BeginReclaim(s)
  \/ FinishReclaim
  \/ \E s \in Slots, g \in 1..(MaxEpochOps + 2) : EncodeFastHit(s, g)
  \/ \E s \in Slots : EncodeLockedMiss(s)

Spec == Init /\ [][Next]_vars

NoStaleRecordRead == readGenMatch
ObservedBackingMatchesActive == readBackingMatch
====
