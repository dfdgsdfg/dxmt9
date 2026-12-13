---- MODULE UmaConstRingDirectBind ----
EXTENDS Naturals, Sequences, FiniteSets

\* Formal safety model for Phase 2 Zero-Copy UMA Constant Ring (1-hop PE -> GPU):
\*  1) Monotonic 64-bit cursor ring with physical wraparound (`cursor % Capacity`),
\*     bounded by `gpuCompletedCursor` released only in Metal 4 CB completion.
\*  2) Per-bank two-state machine (`UmaLive(cursor, expected)` vs `ShadowSync`):
\*     - Direct-bank draws bind `gpuDataAddr + physOffset` with zero copies.
\*     - Before any inline partial update to bank `b`, an `UmaLive` bank is
\*       materialized into `bankShadow[b]` (`ShadowSync`) so untouched registers
\*       in the same bank are never lost.
\*     - On CB commit, any `UmaLive` bank older than `Capacity \div 2` (models
\*       production `capacity / 4`) is promoted to `ShadowSync`, and
\*       `safeReleaseCursor = min(writeCursor, min_{UmaLive} bankCursor)` is
\*       attached to the CB completion payload so static banks never deadlock
\*       the ring and live slices are never reclaimed prematurely.

CONSTANTS
  Capacity,
  PromotionThreshold,
  MaxCursor,
  MaxInFlight,
  MaxSteps,
  FaultReclaimBeforeGpuComplete,
  FaultPartialInlineWithoutSync,
  FaultReleasePastLiveBank

ASSUME Capacity \in Nat /\ Capacity >= 2
ASSUME PromotionThreshold \in Nat /\ PromotionThreshold >= 1 /\ PromotionThreshold < Capacity
ASSUME MaxCursor \in Nat /\ MaxCursor >= Capacity
ASSUME MaxInFlight \in Nat /\ MaxInFlight >= 1
ASSUME MaxSteps \in Nat /\ MaxSteps >= 1
ASSUME FaultReclaimBeforeGpuComplete \in BOOLEAN
ASSUME FaultPartialInlineWithoutSync \in BOOLEAN
ASSUME FaultReleasePastLiveBank \in BOOLEAN

Banks == {0, 1}
Values == 1..2

\* Each bank has two halves: (lo, hi) modeled as a pair in Values x Values so
\* an inline partial update modifies `lo` while requiring `hi` to be preserved.
PairVals == Values \X Values
InitPair == <<1, 1>>

VARIABLES
  ringMem,           \* [0..(Capacity-1) -> PairVals \union {<<0, 0>>}]
  writeCursor,       \* 0..MaxCursor (monotonic producer cursor)
  gpuCompleted,      \* 0..MaxCursor (monotonic GPU-completed waterline)
  bankMode,          \* [Banks -> {"ShadowSync", "UmaLive"}]
  bankShadow,        \* [Banks -> PairVals]
  bankUmaCursor,     \* [Banks -> 0..MaxCursor]
  bankLogical,       \* [Banks -> PairVals] (ground-truth D3D9 register values)
  activeCbReads,     \* set of [cursor |-> c, expected |-> p] bound in current CB
  inFlightCbs,       \* sequence of [reads |-> ..., release |-> ...]
  partialSyncFault,  \* BOOLEAN: partial inline update lost untouched bank half
  ringCorruptFault,  \* BOOLEAN: live CB or UmaLive bank read overwritten ring slot
  stepCount

vars == <<ringMem, writeCursor, gpuCompleted, bankMode, bankShadow,
          bankUmaCursor, bankLogical, activeCbReads, inFlightCbs,
          partialSyncFault, ringCorruptFault, stepCount>>

Min2(a, b) == IF a <= b THEN a ELSE b

RingSlot(c) == c % Capacity

SafeReleaseFor(wc, modes, cursors) ==
  IF FaultReleasePastLiveBank THEN wc
  ELSE
    LET r0 == IF modes[0] = "UmaLive" THEN Min2(wc, cursors[0]) ELSE wc
        r1 == IF modes[1] = "UmaLive" THEN Min2(r0, cursors[1]) ELSE r0
    IN r1

TypeInvariant ==
  /\ ringMem \in [0..(Capacity - 1) -> PairVals \union {<<0, 0>>}]
  /\ writeCursor \in 0..MaxCursor
  /\ gpuCompleted \in 0..MaxCursor
  /\ gpuCompleted <= writeCursor
  /\ bankMode \in [Banks -> {"ShadowSync", "UmaLive"}]
  /\ bankShadow \in [Banks -> PairVals]
  /\ bankUmaCursor \in [Banks -> 0..MaxCursor]
  /\ bankLogical \in [Banks -> PairVals]
  /\ Len(inFlightCbs) <= MaxInFlight
  /\ partialSyncFault \in BOOLEAN
  /\ ringCorruptFault \in BOOLEAN
  /\ stepCount \in 0..MaxSteps

Init ==
  /\ ringMem = [s \in 0..(Capacity - 1) |-> <<0, 0>>]
  /\ writeCursor = 0
  /\ gpuCompleted = 0
  /\ bankMode = [b \in Banks |-> "ShadowSync"]
  /\ bankShadow = [b \in Banks |-> InitPair]
  /\ bankUmaCursor = [b \in Banks |-> 0]
  /\ bankLogical = [b \in Banks |-> InitPair]
  /\ activeCbReads = {}
  /\ inFlightCbs = <<>>
  /\ partialSyncFault = FALSE
  /\ ringCorruptFault = FALSE
  /\ stepCount = 0

\* PE writes a full bank slice directly into the UMA ring (1-hop) and draws.
PeWriteUmaAndDraw(b, p) ==
  /\ stepCount < MaxSteps
  /\ writeCursor < MaxCursor
  /\ (writeCursor + 1) - gpuCompleted <= Capacity
  /\ LET slot == RingSlot(writeCursor)
         newRing == [ringMem EXCEPT ![slot] = p]
         \* Did this PE store overwrite any slice still referenced by an in-flight CB,
         \* active CB, or another UmaLive bank?
         corruptInFlight ==
           \E i \in 1..Len(inFlightCbs) :
             \E r \in inFlightCbs[i].reads : newRing[RingSlot(r.cursor)] /= r.expected
         corruptActive ==
           \E r \in activeCbReads : newRing[RingSlot(r.cursor)] /= r.expected
         corruptOtherBank ==
           \E ob \in Banks :
             ob /= b /\ bankMode[ob] = "UmaLive" /\
             newRing[RingSlot(bankUmaCursor[ob])] /= bankLogical[ob]
     IN
     /\ ringMem' = newRing
     /\ writeCursor' = writeCursor + 1
     /\ bankMode' = [bankMode EXCEPT ![b] = "UmaLive"]
     /\ bankUmaCursor' = [bankUmaCursor EXCEPT ![b] = writeCursor]
     /\ bankLogical' = [bankLogical EXCEPT ![b] = p]
     /\ activeCbReads' = activeCbReads \union {[cursor |-> writeCursor, expected |-> p]}
     /\ ringCorruptFault' = (ringCorruptFault \/ corruptInFlight \/ corruptActive \/ corruptOtherBank)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<gpuCompleted, bankShadow, inFlightCbs, partialSyncFault>>

\* Draw reuses an already-UmaLive bank without writing new ring bytes.
DrawReuseLiveBank(b) ==
  /\ stepCount < MaxSteps
  /\ bankMode[b] = "UmaLive"
  /\ LET c == bankUmaCursor[b]
         expected == bankLogical[b]
         corrupt == ringMem[RingSlot(c)] /= expected
     IN
     /\ activeCbReads' = activeCbReads \union {[cursor |-> c, expected |-> expected]}
     /\ ringCorruptFault' = (ringCorruptFault \/ corrupt)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<ringMem, writeCursor, gpuCompleted, bankMode, bankShadow,
                    bankUmaCursor, bankLogical, inFlightCbs, partialSyncFault>>

\* Inline partial constant update (modifies lo half of bank b; hi half must persist).
InlinePartialUpdate(b, newLo) ==
  /\ stepCount < MaxSteps
  /\ LET expectedNext == <<newLo, bankLogical[b][2]>>
         syncedShadow ==
           IF bankMode[b] = "UmaLive" /\ ~FaultPartialInlineWithoutSync THEN
             ringMem[RingSlot(bankUmaCursor[b])]
           ELSE
             bankShadow[b]
         updatedShadow == <<newLo, syncedShadow[2]>>
     IN
     /\ bankShadow' = [bankShadow EXCEPT ![b] = updatedShadow]
     /\ bankMode' = [bankMode EXCEPT ![b] = "ShadowSync"]
     /\ bankLogical' = [bankLogical EXCEPT ![b] = expectedNext]
     /\ partialSyncFault' = (partialSyncFault \/ (updatedShadow /= expectedNext))
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<ringMem, writeCursor, gpuCompleted, bankUmaCursor,
                    activeCbReads, inFlightCbs, ringCorruptFault>>

\* Commit the active Metal 4 CB: promote aged UmaLive banks to ShadowSync,
\* compute safeReleaseCursor, and enqueue CB in-flight.
CommitCb ==
  /\ stepCount < MaxSteps
  /\ Len(inFlightCbs) < MaxInFlight
  /\ (activeCbReads /= {} \/ writeCursor > gpuCompleted)
  /\ LET promote(b) ==
           bankMode[b] = "UmaLive" /\ (writeCursor - bankUmaCursor[b] >= PromotionThreshold)
         nextMode == [b \in Banks |-> IF promote(b) THEN "ShadowSync" ELSE bankMode[b]]
         nextShadow == [b \in Banks |->
                          IF promote(b) THEN ringMem[RingSlot(bankUmaCursor[b])]
                          ELSE bankShadow[b]]
         safeRel == SafeReleaseFor(writeCursor, nextMode, bankUmaCursor)
         cb == [reads |-> activeCbReads, release |-> safeRel]
     IN
     /\ bankMode' = nextMode
     /\ bankShadow' = nextShadow
     /\ activeCbReads' = {}
     /\ inFlightCbs' = Append(inFlightCbs, cb)
     /\ gpuCompleted' = IF FaultReclaimBeforeGpuComplete /\ safeRel > gpuCompleted
                        THEN safeRel ELSE gpuCompleted
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<ringMem, writeCursor, bankUmaCursor, bankLogical,
                    partialSyncFault, ringCorruptFault>>

\* Oldest in-flight Metal 4 CB completes on GPU and advances gpuCompletedCursor.
GpuCompleteCb ==
  /\ stepCount < MaxSteps
  /\ Len(inFlightCbs) > 0
  /\ LET cb == Head(inFlightCbs)
         corrupt == \E r \in cb.reads : ringMem[RingSlot(r.cursor)] /= r.expected
     IN
     /\ ringCorruptFault' = (ringCorruptFault \/ corrupt)
     /\ gpuCompleted' = IF cb.release > gpuCompleted THEN cb.release ELSE gpuCompleted
     /\ inFlightCbs' = Tail(inFlightCbs)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<ringMem, writeCursor, bankMode, bankShadow, bankUmaCursor,
                    bankLogical, activeCbReads, partialSyncFault>>

DoneStutter ==
  /\ stepCount = MaxSteps
  /\ UNCHANGED vars

Next ==
  \/ \E b \in Banks, p \in PairVals : PeWriteUmaAndDraw(b, p)
  \/ \E b \in Banks : DrawReuseLiveBank(b)
  \/ \E b \in Banks, v \in Values : InlinePartialUpdate(b, v)
  \/ CommitCb
  \/ GpuCompleteCb
  \/ DoneStutter

Spec == Init /\ [][Next]_vars

NoInFlightRingCorruption == ~ringCorruptFault
NoPartialSyncLoss == ~partialSyncFault

====
