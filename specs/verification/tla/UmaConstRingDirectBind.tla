---- MODULE UmaConstRingDirectBind ----
EXTENDS Naturals, Sequences, FiniteSets

\* Formal safety model for Phase 2 Zero-Copy UMA Constant Ring (1-hop PE -> GPU),
\* covering BOTH per-bank direct-bind (`UmaLive`) AND indexed-float flat slices (`UmaFlat`):
\*  1) Monotonic 64-bit cursor ring with physical wraparound (`cursor % Capacity`),
\*     bounded by `gpuCompletedCursor` released only in Metal 4 CB completion.
\*  2) Per-stage flat + per-bank state machine (`UmaFlat` <-> `UmaLive(b)` <-> `ShadowSync`):
\*     - Direct-bank draws bind `gpuDataAddr + physOffset` with zero copies.
\*     - Indexed-float draws emit a full flat snapshot (`kUmaFlatBank`) covering
\*       all banks, superseding any prior per-bank `UmaLive` entries and binding
\*       directly to Metal slot 0 with zero copies.
\*     - Before any per-bank `UmaLive` update or inline partial update, a live
\*       `UmaFlat` slice MUST be materialized into `bankShadow` so untouched banks
\*       keep their exact latest values.
\*     - Before any inline partial update to bank `b`, an `UmaLive` bank is
\*       materialized into `bankShadow[b]` (`ShadowSync`) so untouched registers
\*       in the same bank are never lost.
\*     - On CB commit, any `UmaLive` bank or `UmaFlat` slice older than
\*       `PromotionThreshold` (models production `capacity / 4`) is promoted to
\*       `ShadowSync`, and `safeReleaseCursor = min(writeCursor, min_{live} cursor)`
\*       is attached to the CB completion payload so static slices never deadlock
\*       the ring and live slices are never reclaimed prematurely.

CONSTANTS
  Capacity,
  PromotionThreshold,
  MaxCursor,
  MaxInFlight,
  MaxSteps,
  FaultReclaimBeforeGpuComplete,
  FaultPartialInlineWithoutSync,
  FaultReleasePastLiveBank,
  FaultSkipFlatMatOnBank

ASSUME Capacity \in Nat /\ Capacity >= 2
ASSUME PromotionThreshold \in Nat /\ PromotionThreshold >= 1 /\ PromotionThreshold < Capacity
ASSUME MaxCursor \in Nat /\ MaxCursor >= Capacity
ASSUME MaxInFlight \in Nat /\ MaxInFlight >= 1
ASSUME MaxSteps \in Nat /\ MaxSteps >= 1
ASSUME FaultReclaimBeforeGpuComplete \in BOOLEAN
ASSUME FaultPartialInlineWithoutSync \in BOOLEAN
ASSUME FaultReleasePastLiveBank \in BOOLEAN
ASSUME FaultSkipFlatMatOnBank \in BOOLEAN

Banks == {0, 1}
Values == 1..2

\* Each bank has two halves: (lo, hi) modeled as a pair in Values x Values so
\* an inline partial update modifies `lo` while requiring `hi` to be preserved.
PairVals == Values \X Values
InitPair == <<1, 1>>
ZeroPair == <<0, 0>>

\* Uniformly typed ring slot payload so TLC equality never mixes scalar & tuple types.
SlotPayloads == [kind : {"Empty", "Bank", "Flat"},
                 v0 : PairVals \union {ZeroPair},
                 v1 : PairVals \union {ZeroPair}]
EmptySlot == [kind |-> "Empty", v0 |-> ZeroPair, v1 |-> ZeroPair]
BankSlot(p) == [kind |-> "Bank", v0 |-> p, v1 |-> ZeroPair]
FlatSlot(p0, p1) == [kind |-> "Flat", v0 |-> p0, v1 |-> p1]

VARIABLES
  ringMem,           \* [0..(Capacity-1) -> SlotPayloads]
  writeCursor,       \* 0..MaxCursor (monotonic producer cursor)
  gpuCompleted,      \* 0..MaxCursor (monotonic GPU-completed waterline)
  bankMode,          \* [Banks -> {"ShadowSync", "UmaLive"}]
  bankShadow,        \* [Banks -> PairVals]
  bankUmaCursor,     \* [Banks -> 0..MaxCursor]
  flatLive,          \* BOOLEAN: stage-wide UmaFlat slice is live at flatCursor
  flatCursor,        \* 0..MaxCursor
  bankLogical,       \* [Banks -> PairVals] (ground-truth D3D9 register values)
  activeCbReads,     \* set of [cursor |-> c, expected |-> slotPayload] bound in current CB
  inFlightCbs,       \* sequence of [reads |-> ..., release |-> ...]
  partialSyncFault,  \* BOOLEAN: partial inline or flat->bank switch lost untouched registers
  ringCorruptFault,  \* BOOLEAN: live CB or UmaLive/UmaFlat read overwritten ring slot
  stepCount

vars == <<ringMem, writeCursor, gpuCompleted, bankMode, bankShadow,
          bankUmaCursor, flatLive, flatCursor, bankLogical, activeCbReads,
          inFlightCbs, partialSyncFault, ringCorruptFault, stepCount>>

Min2(a, b) == IF a <= b THEN a ELSE b

RingSlot(c) == c % Capacity

SafeReleaseFor(wc, modes, cursors, fLive, fCur) ==
  IF FaultReleasePastLiveBank THEN wc
  ELSE
    LET r0 == IF modes[0] = "UmaLive" THEN Min2(wc, cursors[0]) ELSE wc
        r1 == IF modes[1] = "UmaLive" THEN Min2(r0, cursors[1]) ELSE r0
        r2 == IF fLive THEN Min2(r1, fCur) ELSE r1
    IN r2

FlatBankVal(slotVal, b) == IF b = 0 THEN slotVal.v0 ELSE slotVal.v1

TypeInvariant ==
  /\ ringMem \in [0..(Capacity - 1) -> SlotPayloads]
  /\ writeCursor \in 0..MaxCursor
  /\ gpuCompleted \in 0..MaxCursor
  /\ gpuCompleted <= writeCursor
  /\ bankMode \in [Banks -> {"ShadowSync", "UmaLive"}]
  /\ bankShadow \in [Banks -> PairVals]
  /\ bankUmaCursor \in [Banks -> 0..MaxCursor]
  /\ flatLive \in BOOLEAN
  /\ flatCursor \in 0..MaxCursor
  /\ ~(flatLive /\ \E b \in Banks : bankMode[b] = "UmaLive")
  /\ bankLogical \in [Banks -> PairVals]
  /\ Len(inFlightCbs) <= MaxInFlight
  /\ partialSyncFault \in BOOLEAN
  /\ ringCorruptFault \in BOOLEAN
  /\ stepCount \in 0..MaxSteps

Init ==
  /\ ringMem = [s \in 0..(Capacity - 1) |-> EmptySlot]
  /\ writeCursor = 0
  /\ gpuCompleted = 0
  /\ bankMode = [b \in Banks |-> "ShadowSync"]
  /\ bankShadow = [b \in Banks |-> InitPair]
  /\ bankUmaCursor = [b \in Banks |-> 0]
  /\ flatLive = FALSE
  /\ flatCursor = 0
  /\ bankLogical = [b \in Banks |-> InitPair]
  /\ activeCbReads = {}
  /\ inFlightCbs = <<>>
  /\ partialSyncFault = FALSE
  /\ ringCorruptFault = FALSE
  /\ stepCount = 0

\* PE writes a full bank slice directly into the UMA ring (1-hop) and draws.
\* If UmaFlat was live, Unix materializes UmaFlat to bankShadow FIRST (unless
\* FaultSkipFlatMatOnBank injects the bug) so other banks keep their latest values!
PeWriteUmaAndDraw(b, p) ==
  /\ stepCount < MaxSteps
  /\ writeCursor < MaxCursor
  /\ (writeCursor + 1) - gpuCompleted <= Capacity
  /\ LET slot == RingSlot(writeCursor)
         payload == BankSlot(p)
         newRing == [ringMem EXCEPT ![slot] = payload]
         matShadow ==
           IF flatLive /\ ~FaultSkipFlatMatOnBank THEN
             [ob \in Banks |-> FlatBankVal(ringMem[RingSlot(flatCursor)], ob)]
           ELSE
             bankShadow
         otherB == 1 - b
         flatSwitchLost ==
           flatLive /\ (matShadow[otherB] /= bankLogical[otherB])
         corruptInFlight ==
           \E i \in 1..Len(inFlightCbs) :
             \E r \in inFlightCbs[i].reads : newRing[RingSlot(r.cursor)] /= r.expected
         corruptActive ==
           \E r \in activeCbReads : newRing[RingSlot(r.cursor)] /= r.expected
         corruptOtherBank ==
           \E ob \in Banks :
             ob /= b /\ bankMode[ob] = "UmaLive" /\
             newRing[RingSlot(bankUmaCursor[ob])] /= BankSlot(bankLogical[ob])
     IN
     /\ ringMem' = newRing
     /\ writeCursor' = writeCursor + 1
     /\ bankShadow' = matShadow
     /\ bankMode' = [bankMode EXCEPT ![b] = "UmaLive"]
     /\ bankUmaCursor' = [bankUmaCursor EXCEPT ![b] = writeCursor]
     /\ flatLive' = FALSE
     /\ bankLogical' = [bankLogical EXCEPT ![b] = p]
     /\ activeCbReads' = activeCbReads \union {[cursor |-> writeCursor, expected |-> payload]}
     /\ partialSyncFault' = (partialSyncFault \/ flatSwitchLost)
     /\ ringCorruptFault' = (ringCorruptFault \/ corruptInFlight \/ corruptActive \/ corruptOtherBank)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<gpuCompleted, flatCursor, inFlightCbs>>

\* PE writes a complete flat snapshot (kUmaFlatBank) for an indexed-float shader
\* directly into the UMA ring (1-hop) and binds slot 0 directly. Supersedes all
\* per-bank UmaLive slots without needing any copy.
PeWriteUmaFlatAndDraw(p0, p1) ==
  /\ stepCount < MaxSteps
  /\ writeCursor < MaxCursor
  /\ (writeCursor + 1) - gpuCompleted <= Capacity
  /\ LET slot == RingSlot(writeCursor)
         payload == FlatSlot(p0, p1)
         newRing == [ringMem EXCEPT ![slot] = payload]
         corruptInFlight ==
           \E i \in 1..Len(inFlightCbs) :
             \E r \in inFlightCbs[i].reads : newRing[RingSlot(r.cursor)] /= r.expected
         corruptActive ==
           \E r \in activeCbReads : newRing[RingSlot(r.cursor)] /= r.expected
     IN
     /\ ringMem' = newRing
     /\ writeCursor' = writeCursor + 1
     /\ bankMode' = [b \in Banks |-> "ShadowSync"]
     /\ flatLive' = TRUE
     /\ flatCursor' = writeCursor
     /\ bankLogical' = [b \in Banks |-> IF b = 0 THEN p0 ELSE p1]
     /\ activeCbReads' = activeCbReads \union {[cursor |-> writeCursor, expected |-> payload]}
     /\ ringCorruptFault' = (ringCorruptFault \/ corruptInFlight \/ corruptActive)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<gpuCompleted, bankShadow, bankUmaCursor, inFlightCbs, partialSyncFault>>

\* Draw reuses an already-UmaLive bank without writing new ring bytes.
DrawReuseLiveBank(b) ==
  /\ stepCount < MaxSteps
  /\ bankMode[b] = "UmaLive"
  /\ LET c == bankUmaCursor[b]
         expected == BankSlot(bankLogical[b])
         corrupt == ringMem[RingSlot(c)] /= expected
     IN
     /\ activeCbReads' = activeCbReads \union {[cursor |-> c, expected |-> expected]}
     /\ ringCorruptFault' = (ringCorruptFault \/ corrupt)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<ringMem, writeCursor, gpuCompleted, bankMode, bankShadow,
                    bankUmaCursor, flatLive, flatCursor, bankLogical, inFlightCbs,
                    partialSyncFault>>

\* Draw reuses an already-live UmaFlat slice without writing new ring bytes.
DrawReuseLiveFlat ==
  /\ stepCount < MaxSteps
  /\ flatLive
  /\ LET expected == FlatSlot(bankLogical[0], bankLogical[1])
         corrupt == ringMem[RingSlot(flatCursor)] /= expected
     IN
     /\ activeCbReads' = activeCbReads \union {[cursor |-> flatCursor, expected |-> expected]}
     /\ ringCorruptFault' = (ringCorruptFault \/ corrupt)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<ringMem, writeCursor, gpuCompleted, bankMode, bankShadow,
                    bankUmaCursor, flatLive, flatCursor, bankLogical, inFlightCbs,
                    partialSyncFault>>

\* Inline partial constant update (modifies lo half of bank b; hi half and other
\* banks must persist across both UmaLive and UmaFlat materialization).
InlinePartialUpdate(b, newLo) ==
  /\ stepCount < MaxSteps
  /\ LET expectedNext == <<newLo, bankLogical[b][2]>>
         baseShadow ==
           IF flatLive /\ ~FaultPartialInlineWithoutSync THEN
             [ob \in Banks |-> FlatBankVal(ringMem[RingSlot(flatCursor)], ob)]
           ELSE
             bankShadow
         syncedBank ==
           IF bankMode[b] = "UmaLive" /\ ~FaultPartialInlineWithoutSync THEN
             ringMem[RingSlot(bankUmaCursor[b])].v0
           ELSE
             baseShadow[b]
         updatedBank == <<newLo, syncedBank[2]>>
         nextShadow == [baseShadow EXCEPT ![b] = updatedBank]
         otherB == 1 - b
         otherLost == flatLive /\ (nextShadow[otherB] /= bankLogical[otherB])
     IN
     /\ bankShadow' = nextShadow
     /\ bankMode' = [bankMode EXCEPT ![b] = "ShadowSync"]
     /\ flatLive' = FALSE
     /\ bankLogical' = [bankLogical EXCEPT ![b] = expectedNext]
     /\ partialSyncFault' = (partialSyncFault \/ (updatedBank /= expectedNext) \/ otherLost)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<ringMem, writeCursor, gpuCompleted, bankUmaCursor, flatCursor,
                    activeCbReads, inFlightCbs, ringCorruptFault>>

\* Commit the active Metal 4 CB: promote aged UmaLive banks & UmaFlat slice to
\* ShadowSync, compute safeReleaseCursor, and enqueue CB in-flight.
CommitCb ==
  /\ stepCount < MaxSteps
  /\ Len(inFlightCbs) < MaxInFlight
  /\ (activeCbReads /= {} \/ writeCursor > gpuCompleted)
  /\ LET promoteBank(b) ==
           bankMode[b] = "UmaLive" /\ (writeCursor - bankUmaCursor[b] >= PromotionThreshold)
         promoteFlat ==
           flatLive /\ (writeCursor - flatCursor >= PromotionThreshold)
         nextMode == [b \in Banks |-> IF promoteBank(b) THEN "ShadowSync" ELSE bankMode[b]]
         nextFlatLive == IF promoteFlat THEN FALSE ELSE flatLive
         nextShadow ==
           IF promoteFlat THEN
             [b \in Banks |-> FlatBankVal(ringMem[RingSlot(flatCursor)], b)]
           ELSE
             [b \in Banks |->
                IF promoteBank(b) THEN ringMem[RingSlot(bankUmaCursor[b])].v0
                ELSE bankShadow[b]]
         safeRel == SafeReleaseFor(writeCursor, nextMode, bankUmaCursor, nextFlatLive, flatCursor)
         cb == [reads |-> activeCbReads, release |-> safeRel]
     IN
     /\ bankMode' = nextMode
     /\ flatLive' = nextFlatLive
     /\ bankShadow' = nextShadow
     /\ activeCbReads' = {}
     /\ inFlightCbs' = Append(inFlightCbs, cb)
     /\ gpuCompleted' = IF FaultReclaimBeforeGpuComplete /\ safeRel > gpuCompleted
                        THEN safeRel ELSE gpuCompleted
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<ringMem, writeCursor, bankUmaCursor, flatCursor, bankLogical,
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
                    flatLive, flatCursor, bankLogical, activeCbReads, partialSyncFault>>

DoneStutter ==
  /\ stepCount = MaxSteps
  /\ UNCHANGED vars

FlatSampleVals == {<<1, 2>>, <<2, 2>>}

Next ==
  \/ \E b \in Banks, p \in PairVals : PeWriteUmaAndDraw(b, p)
  \/ \E p0 \in FlatSampleVals, p1 \in FlatSampleVals : PeWriteUmaFlatAndDraw(p0, p1)
  \/ \E b \in Banks : DrawReuseLiveBank(b)
  \/ DrawReuseLiveFlat
  \/ \E b \in Banks, v \in Values : InlinePartialUpdate(b, v)
  \/ CommitCb
  \/ GpuCompleteCb
  \/ DoneStutter

Spec == Init /\ [][Next]_vars

NoInFlightRingCorruption == ~ringCorruptFault
NoPartialSyncLoss == ~partialSyncFault

====
