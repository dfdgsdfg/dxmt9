---- MODULE ChunkSharedHandlesAndRingCacheLine ----
EXTENDS Naturals, FiniteSets

(*
 * Bounded formal safety model for Stage 1C chunk-global wire handle dedup
 * (`PeSemanticPhysicalPin::chunkWireIndex`) and 128B cache-line isolated SPSC
 * shared command ring (`D9CSharedCommandRingHeader`).
 *
 * Broken-premise flags (all FALSE in safety cfg):
 *   - AllowUnassignedPinReuse: return `chunkWireIndex` even when unset (0).
 *   - AllowMissingRollbackClear: skip clearing `chunkWireIndex` on record abort.
 *   - AllowConsumerAheadOfProducer: consume a slot before producerSeq release.
 *)

CONSTANTS
  MaxObjects,
  MaxSlots,
  AllowUnassignedPinReuse,
  AllowMissingRollbackClear,
  AllowConsumerAheadOfProducer

ASSUME
  /\ MaxObjects \in 2..3
  /\ MaxSlots \in 2..2
  /\ AllowUnassignedPinReuse \in BOOLEAN
  /\ AllowMissingRollbackClear \in BOOLEAN
  /\ AllowConsumerAheadOfProducer \in BOOLEAN

Objects == 1..MaxObjects
Slots == 1..MaxSlots

VARIABLES
  pinned,            \* [Objects -> BOOLEAN]
  pinWireIdx,        \* [Objects -> 0..MaxObjects] 0 = kPeSemanticNoSlot
  emittedCount,      \* 0..MaxObjects committed chunk handle count
  emittedTable,      \* [1..MaxObjects -> 0..MaxObjects] handle slot -> object id
  producerSeq,       \* 0..MaxSlots
  consumerSeq,       \* 0..MaxSlots
  slotPublished,     \* [Slots -> BOOLEAN]
  faultInvalidRef,   \* TRUE if a record references an out-of-bounds or wrong object handle
  faultUnpublished   \* TRUE if consumer reads an unpublished ring slot

vars == <<pinned, pinWireIdx, emittedCount, emittedTable,
          producerSeq, consumerSeq, slotPublished, faultInvalidRef, faultUnpublished>>

Init ==
  /\ pinned = [o \in Objects |-> FALSE]
  /\ pinWireIdx = [o \in Objects |-> 0]
  /\ emittedCount = 0
  /\ emittedTable = [i \in 1..MaxObjects |-> 0]
  /\ producerSeq = 0
  /\ consumerSeq = 0
  /\ slotPublished = [s \in Slots |-> FALSE]
  /\ faultInvalidRef = FALSE
  /\ faultUnpublished = FALSE

\* Emit a record referencing object `o` (dedup hit or fresh wire emission).
EmitRecord(o) ==
  /\ o \in Objects
  /\ IF pinned[o] /\ (pinWireIdx[o] /= 0 \/ AllowUnassignedPinReuse)
     THEN LET idx == pinWireIdx[o]
              bad == idx = 0 \/ idx > emittedCount \/ emittedTable[idx] /= o
          IN /\ faultInvalidRef' = (faultInvalidRef \/ bad)
             /\ UNCHANGED <<pinned, pinWireIdx, emittedCount, emittedTable,
                            producerSeq, consumerSeq, slotPublished, faultUnpublished>>
     ELSE /\ emittedCount < MaxObjects
          /\ LET idx == emittedCount + 1
             IN /\ pinned' = [pinned EXCEPT ![o] = TRUE]
                /\ pinWireIdx' = [pinWireIdx EXCEPT ![o] = idx]
                /\ emittedCount' = idx
                /\ emittedTable' = [emittedTable EXCEPT ![idx] = o]
                /\ UNCHANGED <<producerSeq, consumerSeq, slotPublished,
                               faultInvalidRef, faultUnpublished>>

\* A non-draw record pins `o` without assigning `chunkWireIndex` yet.
PinWithoutWireIndex(o) ==
  /\ o \in Objects
  /\ ~pinned[o]
  /\ pinned' = [pinned EXCEPT ![o] = TRUE]
  /\ UNCHANGED <<pinWireIdx, emittedCount, emittedTable,
                 producerSeq, consumerSeq, slotPublished, faultInvalidRef, faultUnpublished>>

\* Materialization aborts after tentatively assigning `chunkWireIndex` to an already-pinned object.
AbortRecordAssign(o) ==
  /\ o \in Objects
  /\ pinned[o]
  /\ pinWireIdx[o] = 0
  /\ emittedCount < MaxObjects
  /\ LET tentativeIdx == emittedCount + 1
     IN /\ pinWireIdx' = IF AllowMissingRollbackClear
                         THEN [pinWireIdx EXCEPT ![o] = tentativeIdx]
                         ELSE pinWireIdx
        /\ UNCHANGED <<pinned, emittedCount, emittedTable,
                       producerSeq, consumerSeq, slotPublished, faultInvalidRef, faultUnpublished>>

\* Publish chunk into SPSC ring slot and reset chunk pin state.
PublishChunk ==
  /\ producerSeq < MaxSlots
  /\ emittedCount > 0
  /\ LET s == producerSeq + 1
     IN /\ slotPublished' = [slotPublished EXCEPT ![s] = TRUE]
        /\ producerSeq' = s
        /\ pinned' = [o \in Objects |-> FALSE]
        /\ pinWireIdx' = [o \in Objects |-> 0]
        /\ emittedCount' = 0
        /\ emittedTable' = [i \in 1..MaxObjects |-> 0]
        /\ UNCHANGED <<consumerSeq, faultInvalidRef, faultUnpublished>>

\* Consumer ingests next ring slot.
ConsumeChunk ==
  /\ consumerSeq < MaxSlots
  /\ (consumerSeq < producerSeq \/ AllowConsumerAheadOfProducer)
  /\ LET s == consumerSeq + 1
     IN /\ faultUnpublished' = (faultUnpublished \/ ~slotPublished[s])
        /\ consumerSeq' = s
        /\ UNCHANGED <<pinned, pinWireIdx, emittedCount, emittedTable,
                       producerSeq, slotPublished, faultInvalidRef>>

Next ==
  \/ \E o \in Objects : EmitRecord(o)
  \/ \E o \in Objects : PinWithoutWireIndex(o)
  \/ \E o \in Objects : AbortRecordAssign(o)
  \/ PublishChunk
  \/ ConsumeChunk

Spec == Init /\ [][Next]_vars

NoInvalidSharedHandleOrRingRace ==
  /\ ~faultInvalidRef
  /\ ~faultUnpublished
  /\ \A o \in Objects :
       pinWireIdx[o] /= 0 =>
         (pinWireIdx[o] <= emittedCount /\ emittedTable[pinWireIdx[o]] = o)
  /\ consumerSeq <= producerSeq

====
