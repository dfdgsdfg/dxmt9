---- MODULE ConstRingCrossCbRetentionAndPresentPacing ----
EXTENDS Naturals, TLC

\* Formal safety model for:
\*  1) Phase A4: Cross-CB `constRing_` slice retention (`wrapEpoch`,
\*     `cbReusedEarlierSlice`) in `src/dxmt9/metal/dxmt9_direct_metal_draw.mm` &
\*     `dxmt9_direct_metal_encoder.mm`. When CB_k reuses a cached constant bank
\*     slice written by CB_{k-1} in the same linear ring pass (same `wrapEpoch`),
\*     CB_k extends its retired span to [0, cursor) so reclaiming CB_{k-1}
\*     cannot advance `tail` past the slice still read by in-flight CB_k!
\*  2) Phase B2: Lock-free PE Present pacing (`wirePresentOrdinal` vs
\*     `completedPresentOrdinal` capped at `MaxLatency = 2`) with strict
\*     `syncRequired` precedence in `src/d3d9/pe/d3d9_pe_device_recorder.cpp`.

CONSTANTS
  ExtendSpanOnReuse,
  BumpWrapEpoch,
  SyncBypassOnPresent

ASSUME ExtendSpanOnReuse \in BOOLEAN
ASSUME BumpWrapEpoch \in BOOLEAN
ASSUME SyncBypassOnPresent \in BOOLEAN

RingCap == 4
MaxCb == 4
MaxLatency == 2
MaxPresent == 4

VARIABLES
  \* constRing_ linear arena [0..RingCap)
  cursor,
  tail,
  wrapEpoch,
  \* Cached bank slice written by an earlier CB
  cachedValid,
  cachedOff,
  cachedEpoch,
  \* In-flight CBs: CB1 (wrote slice at offset 0) and CB2 (may reuse it)
  cb1InFlight,
  cb1End,
  cb2InFlight,
  cb2Start,
  cb2End,
  cb2UsesOff0,
  cbCount,
  \* Present pacing state
  wirePresentOrd,
  completedPresentOrd,
  \* Fault latches
  constOverwriteFault,
  staleEpochFault,
  presentPacingFault

vars == <<
  cursor, tail, wrapEpoch,
  cachedValid, cachedOff, cachedEpoch,
  cb1InFlight, cb1End, cb2InFlight, cb2Start, cb2End, cb2UsesOff0, cbCount,
  wirePresentOrd, completedPresentOrd,
  constOverwriteFault, staleEpochFault, presentPacingFault
>>

Init ==
  /\ cursor = 0
  /\ tail = 0
  /\ wrapEpoch = 1
  /\ cachedValid = FALSE
  /\ cachedOff = 0
  /\ cachedEpoch = 0
  /\ cb1InFlight = FALSE
  /\ cb1End = 0
  /\ cb2InFlight = FALSE
  /\ cb2Start = 0
  /\ cb2End = 0
  /\ cb2UsesOff0 = FALSE
  /\ cbCount = 0
  /\ wirePresentOrd = 0
  /\ completedPresentOrd = 0
  /\ constOverwriteFault = FALSE
  /\ staleEpochFault = FALSE
  /\ presentPacingFault = FALSE

TypeOK ==
  /\ cursor \in 0..RingCap
  /\ tail \in 0..RingCap
  /\ wrapEpoch \in 1..5
  /\ cachedValid \in BOOLEAN
  /\ cachedOff \in 0..RingCap
  /\ cachedEpoch \in 0..5
  /\ cb1InFlight \in BOOLEAN
  /\ cb1End \in 0..RingCap
  /\ cb2InFlight \in BOOLEAN
  /\ cb2Start \in 0..RingCap
  /\ cb2End \in 0..RingCap
  /\ cb2UsesOff0 \in BOOLEAN
  /\ cbCount \in 0..MaxCb
  /\ wirePresentOrd \in 0..MaxPresent
  /\ completedPresentOrd \in 0..MaxPresent
  /\ completedPresentOrd <= wirePresentOrd
  /\ constOverwriteFault \in BOOLEAN
  /\ staleEpochFault \in BOOLEAN
  /\ presentPacingFault \in BOOLEAN

\* CB1 allocates slice [0, 2) in constRing_, caches offset 0 at wrapEpoch, and commits.
CommitCb1 ==
  /\ ~cb1InFlight
  /\ ~cb2InFlight
  /\ cbCount < MaxCb
  /\ cursor = 0
  /\ tail = 0
  /\ cursor' = 2
  /\ cachedValid' = TRUE
  /\ cachedOff' = 0
  /\ cachedEpoch' = wrapEpoch
  /\ cb1InFlight' = TRUE
  /\ cb1End' = 2
  /\ cbCount' = cbCount + 1
  /\ UNCHANGED <<tail, wrapEpoch, cb2InFlight, cb2Start, cb2End, cb2UsesOff0,
                 wirePresentOrd, completedPresentOrd,
                 constOverwriteFault, staleEpochFault, presentPacingFault>>

\* CB2 allocates [2, 3), reuses cached offset 0 from CB1 (same wrapEpoch), and commits.
CommitCb2Reuse ==
  /\ cb1InFlight
  /\ ~cb2InFlight
  /\ cbCount < MaxCb
  /\ cursor = 2
  /\ cachedValid
  /\ cachedEpoch = wrapEpoch
  /\ cursor' = 3
  /\ cb2InFlight' = TRUE
  /\ cb2Start' = IF ExtendSpanOnReuse THEN 0 ELSE 2
  /\ cb2End' = 3
  /\ cb2UsesOff0' = TRUE
  /\ cbCount' = cbCount + 1
  /\ UNCHANGED <<tail, wrapEpoch, cachedValid, cachedOff, cachedEpoch,
                 cb1InFlight, cb1End, wirePresentOrd, completedPresentOrd,
                 constOverwriteFault, staleEpochFault, presentPacingFault>>

\* CB1 finishes on GPU while CB2 is still in flight.
RetireCb1 ==
  /\ cb1InFlight
  /\ cb1InFlight' = FALSE
  /\ IF cb2InFlight
     THEN tail' = cb2Start \* oldest still-in-flight CB's start offset!
     ELSE tail' = cb1End
  /\ UNCHANGED <<cursor, wrapEpoch, cachedValid, cachedOff, cachedEpoch,
                 cb1End, cb2InFlight, cb2Start, cb2End, cb2UsesOff0, cbCount,
                 wirePresentOrd, completedPresentOrd,
                 constOverwriteFault, staleEpochFault, presentPacingFault>>

\* A new CB wraps constRing_ back to 0 when cursor + 2 > RingCap and tail >= 2.
\* If CB2 is still reading offset 0 and tail advanced to 2, offset 0 gets overwritten!
AllocWrapAndReuse ==
  /\ ~cb1InFlight
  /\ wrapEpoch < 5
  /\ cursor >= 2
  /\ tail >= 2
  /\ LET nextEpoch == IF BumpWrapEpoch THEN wrapEpoch + 1 ELSE wrapEpoch
         overwroteCb2 == cb2InFlight /\ cb2UsesOff0
         \* Attempt to reuse cached slice after wrap:
         reusedStale == cachedValid /\ (cachedEpoch = nextEpoch)
     IN
       /\ constOverwriteFault' = (constOverwriteFault \/ overwroteCb2)
       /\ staleEpochFault' = (staleEpochFault \/ reusedStale)
       /\ cursor' = 2
       /\ wrapEpoch' = nextEpoch
       /\ IF BumpWrapEpoch THEN cachedValid' = FALSE ELSE UNCHANGED cachedValid
       /\ UNCHANGED <<tail, cachedOff, cachedEpoch, cb1InFlight, cb1End,
                      cb2InFlight, cb2Start, cb2End, cb2UsesOff0, cbCount,
                      wirePresentOrd, completedPresentOrd, presentPacingFault>>

RetireCb2 ==
  /\ cb2InFlight
  /\ ~cb1InFlight
  /\ cb2InFlight' = FALSE
  /\ cb2UsesOff0' = FALSE
  /\ tail' = 0
  /\ cursor' = 0
  /\ UNCHANGED <<wrapEpoch, cachedValid, cachedOff, cachedEpoch,
                 cb1InFlight, cb1End, cb2Start, cb2End, cbCount,
                 wirePresentOrd, completedPresentOrd,
                 constOverwriteFault, staleEpochFault, presentPacingFault>>

\* PE submits a Present chunk (optionally with syncRequired = TRUE).
PeSubmitPresent(syncReq) ==
  /\ wirePresentOrd < MaxPresent
  /\ syncReq \in BOOLEAN
  /\ LET nextOrd == wirePresentOrd + 1
         targetOrd == IF nextOrd > MaxLatency THEN nextOrd - MaxLatency ELSE 0
         withinLatency == (targetOrd = 0) \/ (completedPresentOrd >= targetOrd)
         \* Production: syncRequired ALWAYS forces sync doorbell.
         \* Buggy (SyncBypassOnPresent): withinLatency bypasses syncRequired!
         needSyncDoorbell ==
           IF SyncBypassOnPresent
           THEN ~withinLatency
           ELSE syncReq \/ ~withinLatency
         bypassedSync == syncReq /\ ~needSyncDoorbell
         exceededLatency == ~needSyncDoorbell /\ (nextOrd - completedPresentOrd > MaxLatency)
     IN
       /\ wirePresentOrd' = nextOrd
       /\ presentPacingFault' = (presentPacingFault \/ bypassedSync \/ exceededLatency)
       /\ UNCHANGED <<cursor, tail, wrapEpoch, cachedValid, cachedOff, cachedEpoch,
                      cb1InFlight, cb1End, cb2InFlight, cb2Start, cb2End, cb2UsesOff0,
                      cbCount, completedPresentOrd, constOverwriteFault, staleEpochFault>>

GpuCompletePresent ==
  /\ completedPresentOrd < wirePresentOrd
  /\ completedPresentOrd' = completedPresentOrd + 1
  /\ UNCHANGED <<cursor, tail, wrapEpoch, cachedValid, cachedOff, cachedEpoch,
                 cb1InFlight, cb1End, cb2InFlight, cb2Start, cb2End, cb2UsesOff0,
                 cbCount, wirePresentOrd, constOverwriteFault, staleEpochFault,
                 presentPacingFault>>

Terminated ==
  /\ ~cb1InFlight
  /\ ~cb2InFlight
  /\ (cbCount = MaxCb \/ wrapEpoch = 5)
  /\ wirePresentOrd = MaxPresent
  /\ completedPresentOrd = MaxPresent
  /\ UNCHANGED vars

Next ==
  \/ CommitCb1
  \/ CommitCb2Reuse
  \/ RetireCb1
  \/ AllocWrapAndReuse
  \/ RetireCb2
  \/ \E syncReq \in BOOLEAN : PeSubmitPresent(syncReq)
  \/ GpuCompletePresent
  \/ Terminated

Spec == Init /\ [][Next]_vars

NoConstSliceOverwriteWhileInFlight == ~constOverwriteFault
NoStaleCrossEpochReuse == ~staleEpochFault
PresentLatencyBoundedAndSyncPreserved == ~presentPacingFault

====
