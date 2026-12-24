---- MODULE ComputeEncoderCoalescing ----
EXTENDS Naturals, TLC

\* Formal safety model for Track 1: Coalesced MTL4ComputeCommandEncoder
\* intra-encoder RAW/WAW/WAR subresource barrier FSM
\* (`src/dxmt9/metal/dxmt9_direct_metal_ops.mm`: ensureActiveComputeEncoder).
\*
\* Models hardware ground-truth subresource dirty/read sets separately from
\* the encoder's tracked shadow sets so all invariants are state-derived
\* (no fault-only flags):
\*  1) Zero submask fails closed to all-subresources overlap check.
\*  2) Overlapping RAW/WAW emits device-visibility barrier and clears both
\*     active read and written sets.
\*  3) Overlapping WAR emits execution-only barrier, clears active read set,
\*     and PRESERVES active written set so subsequent RAW/WAW hazards are caught.

CONSTANTS
  SkipRawWawBarrier,
  SkipWarBarrier,
  WarDropsWrittenSet,
  ZeroSubmaskNotAll

ASSUME SkipRawWawBarrier \in BOOLEAN
ASSUME SkipWarBarrier \in BOOLEAN
ASSUME WarDropsWrittenSet \in BOOLEAN
ASSUME ZeroSubmaskNotAll \in BOOLEAN

Subs == {0, 1}

VARIABLES
  hwDirtyExplicit,  \* SUBSET Subs: written via explicit subresource mask
  hwDirtyZeroMask,  \* SUBSET Subs: written via zero (all-subresources) mask
  hwRead,           \* SUBSET Subs: read inside open compute encoder
  trackedWritten,   \* SUBSET Subs: encoder shadow written set
  trackedRead,      \* SUBSET Subs: encoder shadow read set
  unbarrieredRawWaw,\* BOOLEAN: set unconditionally if write->access lacked devVis
  unbarrieredWar    \* BOOLEAN: set unconditionally if read->write lacked exec barrier

vars == << hwDirtyExplicit, hwDirtyZeroMask, hwRead,
           trackedWritten, trackedRead, unbarrieredRawWaw, unbarrieredWar >>

Init ==
  /\ hwDirtyExplicit = {}
  /\ hwDirtyZeroMask = {}
  /\ hwRead = {}
  /\ trackedWritten = {}
  /\ trackedRead = {}
  /\ unbarrieredRawWaw = FALSE
  /\ unbarrieredWar = FALSE

ApplyWrite(trueMask, effMask, isZeroMask) ==
  LET emitDevVis == ((trackedWritten \cap effMask) # {}) /\ ~SkipRawWawBarrier
      emitWar == ~emitDevVis /\ ((trackedRead \cap effMask) # {}) /\ ~SkipWarBarrier
      hwDirtyAll == hwDirtyExplicit \cup hwDirtyZeroMask
      missedRawWaw == ((hwDirtyAll \cap trueMask) # {}) /\ ~emitDevVis
      missedWar == ((hwRead \cap trueMask) # {}) /\ ~emitDevVis /\ ~emitWar
  IN
  /\ unbarrieredRawWaw' = (unbarrieredRawWaw \/ missedRawWaw)
  /\ unbarrieredWar' = (unbarrieredWar \/ missedWar)
  /\ trackedWritten' = IF emitDevVis THEN effMask
                       ELSE IF emitWar /\ WarDropsWrittenSet THEN effMask
                       ELSE trackedWritten \cup effMask
  /\ trackedRead' = IF emitDevVis \/ emitWar THEN {} ELSE trackedRead
  /\ hwDirtyExplicit' = IF emitDevVis
                        THEN (IF isZeroMask THEN {} ELSE trueMask)
                        ELSE IF isZeroMask THEN hwDirtyExplicit
                        ELSE hwDirtyExplicit \cup trueMask
  /\ hwDirtyZeroMask' = IF emitDevVis
                        THEN (IF isZeroMask THEN trueMask ELSE {})
                        ELSE IF isZeroMask THEN hwDirtyZeroMask \cup trueMask
                        ELSE hwDirtyZeroMask
  /\ hwRead' = IF emitDevVis \/ emitWar THEN {} ELSE hwRead

WriteZeroSubmask ==
  /\ hwDirtyZeroMask = {}
  /\ ApplyWrite(Subs, IF ZeroSubmaskNotAll THEN {} ELSE Subs, TRUE)

WriteSub(s) ==
  /\ s \in Subs
  /\ ApplyWrite({s}, {s}, FALSE)

ReadSub(s) ==
  /\ s \in Subs
  /\ LET emitDevVis == ((trackedWritten \cap {s}) # {}) /\ ~SkipRawWawBarrier
         hwDirtyAll == hwDirtyExplicit \cup hwDirtyZeroMask
         missedRaw == ((hwDirtyAll \cap {s}) # {}) /\ ~emitDevVis
     IN
     /\ unbarrieredRawWaw' = (unbarrieredRawWaw \/ missedRaw)
     /\ UNCHANGED unbarrieredWar
     /\ trackedWritten' = IF emitDevVis THEN {} ELSE trackedWritten
     /\ trackedRead' = IF emitDevVis THEN {s} ELSE trackedRead \cup {s}
     /\ hwDirtyExplicit' = IF emitDevVis THEN {} ELSE hwDirtyExplicit
     /\ hwDirtyZeroMask' = IF emitDevVis THEN {} ELSE hwDirtyZeroMask
     /\ hwRead' = IF emitDevVis THEN {s} ELSE hwRead \cup {s}

CloseEncoder ==
  /\ (hwDirtyExplicit # {} \/ hwDirtyZeroMask # {} \/ hwRead # {})
  /\ hwDirtyExplicit' = {}
  /\ hwDirtyZeroMask' = {}
  /\ hwRead' = {}
  /\ trackedWritten' = {}
  /\ trackedRead' = {}
  /\ UNCHANGED << unbarrieredRawWaw, unbarrieredWar >>

Next ==
  \/ WriteZeroSubmask
  \/ \E s \in Subs : WriteSub(s)
  \/ \E s \in Subs : ReadSub(s)
  \/ CloseEncoder

Spec == Init /\ [][Next]_vars

TypeOK ==
  /\ hwDirtyExplicit \subseteq Subs
  /\ hwDirtyZeroMask \subseteq Subs
  /\ hwRead \subseteq Subs
  /\ trackedWritten \subseteq Subs
  /\ trackedRead \subseteq Subs
  /\ unbarrieredRawWaw \in BOOLEAN
  /\ unbarrieredWar \in BOOLEAN

NoIntraRawWawHazard == ~unbarrieredRawWaw
NoIntraWarHazard == ~unbarrieredWar
TrackedReadCoversHwRead == hwRead \subseteq trackedRead
WarPreservesWrittenSet == hwDirtyExplicit \subseteq trackedWritten
ZeroSubmaskCoversAll == hwDirtyZeroMask \subseteq trackedWritten

====
