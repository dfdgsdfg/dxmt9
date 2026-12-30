---- MODULE PackedSuballocTrimAndUploadCursor ----
EXTENDS Naturals, Sequences, FiniteSets

\* Formal safety model for Priorities 1, 2, 3 (DXMT / DXVK 2.x / Venus / SVGA3D):
\*  1) Priority 1A: Single-page packed direct-ring suballocation (`SuballocateFromOnePage`),
\*     where sibling sub-slots share one `MTLBuffer` handle and are distinguished by
\*     `subOffset` during GPU use stamping and reclaim.
\*  2) Priority 1B: Tail-only `renameRing` TTL trim (`computeRenameRingTrimCount`),
\*     which reclaims trailing idle slots without shifting earlier indices and
\*     never trims an active slot, replay-resident slot, live GPU slot, or direct-ring buffer.
\*  3) Priority 2: `SharedUploadRing` 64-bit monotonic cursor with
\*     `SharedUploadRingConsumerTracker`, preventing a later non-deferred encode-thread
\*     copy upload from advancing `consumerCursor` past an earlier in-flight GPU-deferred
\*     zero-copy upload.
\*  4) Priority 3A: Large `D3DPOOL_MANAGED` small partial-lock GPU patch blit with
\*     RMW pre-copy and `pendingGpuPatchCounter` coherence drain before subsequent CPU locks.

CONSTANTS
  UploadCap,
  MaxSeq,
  TrimTtl,
  MaxSteps,
  FaultStampIgnoresSubOffset,
  FaultTrimActiveOrDirectRing,
  FaultNonDeferredOvertakesDeferred,
  FaultPartialPatchSkipWait,
  FaultOverlayReadsOldest

ASSUME UploadCap \in Nat /\ UploadCap >= 2
ASSUME MaxSeq \in Nat /\ MaxSeq >= 3
ASSUME TrimTtl \in Nat /\ TrimTtl >= 1
ASSUME MaxSteps \in Nat /\ MaxSteps >= 1
ASSUME FaultStampIgnoresSubOffset \in BOOLEAN
ASSUME FaultTrimActiveOrDirectRing \in BOOLEAN
ASSUME FaultNonDeferredOvertakesDeferred \in BOOLEAN
ASSUME FaultPartialPatchSkipWait \in BOOLEAN
ASSUME FaultOverlayReadsOldest \in BOOLEAN

PackedSlots == {0, 1}
TrimSlots == {0, 1, 2}
Vals == 1..2

VARIABLES
  seqCounter,          \* 0..MaxSeq (monotonic GPU submit seq)
  completedSeq,        \* 0..MaxSeq (monotonic GPU completed waterline)
  \* --- Priority 1A: Packed Single-Page Direct Ring ---
  packedVal,           \* [PackedSlots -> Vals]
  packedLastUsed,      \* [PackedSlots -> 0..MaxSeq]
  packedInFlight,      \* set of [slot |-> s, seq |-> q, expected |-> v]
  packedFault,         \* BOOLEAN
  \* --- Priority 1B: Tail-Only renameRing TTL Trim ---
  isDirectRing,        \* BOOLEAN
  ringLen,             \* 1..3
  activeSlot,          \* 0..2
  trimSlotLastUsed,    \* [TrimSlots -> 0..MaxSeq]
  trimSlotReplayRes,   \* [TrimSlots -> BOOLEAN]
  trimFault,           \* BOOLEAN
  \* --- Priority 2: SharedUploadRing 64-bit Monotonic Cursor ---
  uploadRing,          \* [0..(UploadCap-1) -> 0..2]
  prodCursor,          \* 0..MaxSeq
  consCursor,          \* 0..MaxSeq
  deferredInFlight,    \* set of [start |-> a, end |-> b, expected |-> v]
  pendingNonDeferred,  \* 0..MaxSeq
  uploadFault,         \* BOOLEAN
  \* --- Priority 3A: Large MANAGED Small Partial-Lock GPU Patch ---
  managedMemLo,        \* Vals (untouched prefix)
  managedMemHi,        \* Vals (patched subrange)
  managedLogicalHi,    \* Vals (ground-truth D3D9 value)
  pendingPatches,      \* sequence of Vals (ordered GPU patch blits)
  managedCoherenceFault, \* BOOLEAN
  stepCount

vars == <<seqCounter, completedSeq,
          packedVal, packedLastUsed, packedInFlight, packedFault,
          isDirectRing, ringLen, activeSlot, trimSlotLastUsed, trimSlotReplayRes, trimFault,
          uploadRing, prodCursor, consCursor, deferredInFlight, pendingNonDeferred, uploadFault,
          managedMemLo, managedMemHi, managedLogicalHi, pendingPatches, managedCoherenceFault,
          stepCount>>

Max2(a, b) == IF a >= b THEN a ELSE b
Min2(a, b) == IF a <= b THEN a ELSE b

MinDeferredStart(S) ==
  CHOOSE m \in {e.start : e \in S} : \A x \in S : m <= x.start

TypeInvariant ==
  /\ seqCounter \in 0..MaxSeq
  /\ completedSeq \in 0..MaxSeq
  /\ completedSeq <= seqCounter
  /\ packedVal \in [PackedSlots -> Vals]
  /\ packedLastUsed \in [PackedSlots -> 0..MaxSeq]
  /\ packedFault \in BOOLEAN
  /\ isDirectRing \in BOOLEAN
  /\ ringLen \in 1..3
  /\ activeSlot \in TrimSlots
  /\ activeSlot < ringLen
  /\ trimSlotLastUsed \in [TrimSlots -> 0..MaxSeq]
  /\ trimSlotReplayRes \in [TrimSlots -> BOOLEAN]
  /\ trimFault \in BOOLEAN
  /\ uploadRing \in [0..(UploadCap - 1) -> 0..2]
  /\ prodCursor \in 0..MaxSeq
  /\ consCursor \in 0..MaxSeq
  /\ consCursor <= prodCursor
  /\ pendingNonDeferred \in 0..MaxSeq
  /\ uploadFault \in BOOLEAN
  /\ managedMemLo \in Vals
  /\ managedMemHi \in Vals
  /\ managedLogicalHi \in Vals
  /\ Len(pendingPatches) <= 3
  /\ managedCoherenceFault \in BOOLEAN
  /\ stepCount \in 0..MaxSteps

Init ==
  /\ seqCounter = 0
  /\ completedSeq = 0
  /\ packedVal = [s \in PackedSlots |-> 1]
  /\ packedLastUsed = [s \in PackedSlots |-> 0]
  /\ packedInFlight = {}
  /\ packedFault = FALSE
  /\ isDirectRing \in BOOLEAN
  /\ ringLen = 3
  /\ activeSlot = 0
  /\ trimSlotLastUsed = [s \in TrimSlots |-> 0]
  /\ trimSlotReplayRes = [s \in TrimSlots |-> FALSE]
  /\ trimFault = FALSE
  /\ uploadRing = [i \in 0..(UploadCap - 1) |-> 0]
  /\ prodCursor = 0
  /\ consCursor = 0
  /\ deferredInFlight = {}
  /\ pendingNonDeferred = 0
  /\ uploadFault = FALSE
  /\ managedMemLo = 1
  /\ managedMemHi = 1
  /\ managedLogicalHi = 1
  /\ pendingPatches = << >>
  /\ managedCoherenceFault = FALSE
  /\ stepCount = 0

\* ---------------------------------------------------------------------------
\* Priority 1A: Packed Single-Page Suballocation Draw / Write / Complete
\* ---------------------------------------------------------------------------
PackedDraw(s) ==
  /\ stepCount < MaxSteps
  /\ seqCounter < MaxSeq
  /\ LET nextSeq == seqCounter + 1
         stampSlot == IF FaultStampIgnoresSubOffset THEN 0 ELSE s
     IN /\ seqCounter' = nextSeq
        /\ packedLastUsed' = [packedLastUsed EXCEPT ![stampSlot] = Max2(@, nextSeq)]
        /\ packedInFlight' = packedInFlight \union
             {[slot |-> s, seq |-> nextSeq, expected |-> packedVal[s]]}
        /\ stepCount' = stepCount + 1
        /\ UNCHANGED <<completedSeq, packedVal, packedFault,
                       isDirectRing, ringLen, activeSlot, trimSlotLastUsed, trimSlotReplayRes,
                       trimFault, uploadRing, prodCursor, consCursor, deferredInFlight,
                       pendingNonDeferred, uploadFault, managedMemLo, managedMemHi,
                       managedLogicalHi, pendingPatches, managedCoherenceFault>>

PackedWriteIdleSlot(s, v) ==
  /\ stepCount < MaxSteps
  /\ packedLastUsed[s] <= completedSeq
  /\ LET corrupt == \E d \in packedInFlight : d.slot = s /\ d.expected # v
     IN /\ packedVal' = [packedVal EXCEPT ![s] = v]
        /\ packedFault' = (packedFault \/ corrupt)
        /\ stepCount' = stepCount + 1
        /\ UNCHANGED <<seqCounter, completedSeq, packedLastUsed, packedInFlight,
                       isDirectRing, ringLen, activeSlot, trimSlotLastUsed, trimSlotReplayRes,
                       trimFault, uploadRing, prodCursor, consCursor, deferredInFlight,
                       pendingNonDeferred, uploadFault, managedMemLo, managedMemHi,
                       managedLogicalHi, pendingPatches, managedCoherenceFault>>

GpuAdvanceWaterline ==
  /\ stepCount < MaxSteps
  /\ completedSeq < seqCounter
  /\ LET nextDone == completedSeq + 1
         retiring == {d \in packedInFlight : d.seq <= nextDone}
         corrupt == \E d \in retiring : packedVal[d.slot] # d.expected
     IN /\ completedSeq' = nextDone
        /\ packedInFlight' = packedInFlight \ retiring
        /\ packedFault' = (packedFault \/ corrupt)
        /\ stepCount' = stepCount + 1
        /\ UNCHANGED <<seqCounter, packedVal, packedLastUsed,
                       isDirectRing, ringLen, activeSlot, trimSlotLastUsed, trimSlotReplayRes,
                       trimFault, uploadRing, prodCursor, consCursor, deferredInFlight,
                       pendingNonDeferred, uploadFault, managedMemLo, managedMemHi,
                       managedLogicalHi, pendingPatches, managedCoherenceFault>>

\* ---------------------------------------------------------------------------
\* Priority 1B: Tail-Only renameRing TTL Trim
\* ---------------------------------------------------------------------------
TouchTrimSlot(s) ==
  /\ stepCount < MaxSteps
  /\ s < ringLen
  /\ seqCounter < MaxSeq
  /\ LET nextSeq == seqCounter + 1
     IN /\ seqCounter' = nextSeq
        /\ activeSlot' = s
        /\ trimSlotLastUsed' = [trimSlotLastUsed EXCEPT ![s] = nextSeq]
        /\ stepCount' = stepCount + 1
        /\ UNCHANGED <<completedSeq, packedVal, packedLastUsed, packedInFlight, packedFault,
                       isDirectRing, ringLen, trimSlotReplayRes, trimFault,
                       uploadRing, prodCursor, consCursor, deferredInFlight, pendingNonDeferred,
                       uploadFault, managedMemLo, managedMemHi, managedLogicalHi, pendingPatches,
                       managedCoherenceFault>>

TrimTailSlot ==
  /\ stepCount < MaxSteps
  /\ ringLen > 1
  /\ LET tail == ringLen - 1
         isLive == trimSlotReplayRes[tail] \/ trimSlotLastUsed[tail] > completedSeq
         expired == (~isLive) /\ (completedSeq >= trimSlotLastUsed[tail] + TrimTtl)
         canTrim ==
           IF FaultTrimActiveOrDirectRing
           THEN expired
           ELSE (~isDirectRing) /\ (tail # activeSlot) /\ expired
         badTrim == isDirectRing \/ (tail = activeSlot) \/ isLive
     IN /\ canTrim
        /\ ringLen' = IF tail = activeSlot THEN ringLen ELSE ringLen - 1
        /\ trimFault' = (trimFault \/ badTrim)
        /\ stepCount' = stepCount + 1
        /\ UNCHANGED <<seqCounter, completedSeq, packedVal, packedLastUsed, packedInFlight,
                       packedFault, isDirectRing, activeSlot, trimSlotLastUsed, trimSlotReplayRes,
                       uploadRing, prodCursor, consCursor, deferredInFlight, pendingNonDeferred,
                       uploadFault, managedMemLo, managedMemHi, managedLogicalHi, pendingPatches,
                       managedCoherenceFault>>

\* ---------------------------------------------------------------------------
\* Priority 2: SharedUploadRing 64-bit Monotonic Cursor + Tracker
\* ---------------------------------------------------------------------------
ProduceDeferredUpload(v) ==
  /\ stepCount < MaxSteps
  /\ prodCursor < MaxSeq
  /\ prodCursor - consCursor < UploadCap
  /\ LET start == prodCursor
         end == prodCursor + 1
         slot == start % UploadCap
         corrupt == \E d \in deferredInFlight : (d.start % UploadCap) = slot
     IN /\ uploadRing' = [uploadRing EXCEPT ![slot] = v]
        /\ prodCursor' = end
        /\ deferredInFlight' = deferredInFlight \union
             {[start |-> start, end |-> end, expected |-> v]}
        /\ uploadFault' = (uploadFault \/ corrupt)
        /\ stepCount' = stepCount + 1
        /\ UNCHANGED <<seqCounter, completedSeq, packedVal, packedLastUsed, packedInFlight,
                       packedFault, isDirectRing, ringLen, activeSlot, trimSlotLastUsed,
                       trimSlotReplayRes, trimFault, consCursor, pendingNonDeferred,
                       managedMemLo, managedMemHi, managedLogicalHi, pendingPatches,
                       managedCoherenceFault>>

ProduceAndCompleteNonDeferredUpload(v) ==
  /\ stepCount < MaxSteps
  /\ prodCursor < MaxSeq
  /\ prodCursor - consCursor < UploadCap
  /\ LET start == prodCursor
         end == prodCursor + 1
         slot == start % UploadCap
         corrupt == \E d \in deferredInFlight : (d.start % UploadCap) = slot
         nextCons ==
           IF FaultNonDeferredOvertakesDeferred \/ deferredInFlight = {}
           THEN Max2(consCursor, Max2(end, pendingNonDeferred))
           ELSE consCursor
         nextPending ==
           IF FaultNonDeferredOvertakesDeferred \/ deferredInFlight = {}
           THEN 0
           ELSE Max2(pendingNonDeferred, end)
     IN /\ uploadRing' = [uploadRing EXCEPT ![slot] = v]
        /\ prodCursor' = end
        /\ consCursor' = nextCons
        /\ pendingNonDeferred' = nextPending
        /\ uploadFault' = (uploadFault \/ corrupt)
        /\ stepCount' = stepCount + 1
        /\ UNCHANGED <<seqCounter, completedSeq, packedVal, packedLastUsed, packedInFlight,
                       packedFault, isDirectRing, ringLen, activeSlot, trimSlotLastUsed,
                       trimSlotReplayRes, trimFault, deferredInFlight,
                       managedMemLo, managedMemHi, managedLogicalHi, pendingPatches,
                       managedCoherenceFault>>

CompleteDeferredUpload ==
  /\ stepCount < MaxSteps
  /\ deferredInFlight # {}
  /\ \E d \in deferredInFlight :
       LET rem == deferredInFlight \ {d}
           corrupt == uploadRing[d.start % UploadCap] # d.expected
           nextCons ==
             IF rem = {}
             THEN Max2(consCursor, Max2(d.end, pendingNonDeferred))
             ELSE Max2(consCursor, MinDeferredStart(rem))
           nextPending == IF rem = {} THEN 0 ELSE pendingNonDeferred
       IN /\ deferredInFlight' = rem
          /\ consCursor' = nextCons
          /\ pendingNonDeferred' = nextPending
          /\ uploadFault' = (uploadFault \/ corrupt)
          /\ stepCount' = stepCount + 1
          /\ UNCHANGED <<seqCounter, completedSeq, packedVal, packedLastUsed, packedInFlight,
                         packedFault, isDirectRing, ringLen, activeSlot, trimSlotLastUsed,
                         trimSlotReplayRes, trimFault, uploadRing, prodCursor,
                         managedMemLo, managedMemHi, managedLogicalHi, pendingPatches,
                         managedCoherenceFault>>

\* ---------------------------------------------------------------------------
\* Priority 3A: Large MANAGED Small Partial-Lock GPU Patch + Bounded FIFO Overlay
\* ---------------------------------------------------------------------------
SubmitManagedPartialPatch(v) ==
  /\ stepCount < MaxSteps
  /\ Len(pendingPatches) < 3
  /\ LET cpuObserved ==
           IF Len(pendingPatches) = 0 \/ FaultPartialPatchSkipWait
           THEN managedMemHi
           ELSE IF FaultOverlayReadsOldest
           THEN Head(pendingPatches)
           ELSE pendingPatches[Len(pendingPatches)]
         dataRace == FaultPartialPatchSkipWait /\ Len(pendingPatches) > 0
         sawStale == (cpuObserved # managedLogicalHi)
     IN /\ pendingPatches' = Append(pendingPatches, v)
        /\ managedLogicalHi' = v
        /\ managedCoherenceFault' = (managedCoherenceFault \/ sawStale \/ dataRace)
        /\ stepCount' = stepCount + 1
        /\ UNCHANGED <<seqCounter, completedSeq, packedVal, packedLastUsed, packedInFlight,
                       packedFault, isDirectRing, ringLen, activeSlot, trimSlotLastUsed,
                       trimSlotReplayRes, trimFault, uploadRing, prodCursor, consCursor,
                       deferredInFlight, pendingNonDeferred, uploadFault,
                       managedMemLo, managedMemHi>>

GpuCompleteManagedPatch ==
  /\ stepCount < MaxSteps
  /\ Len(pendingPatches) > 0
  /\ managedMemHi' = Head(pendingPatches)
  /\ pendingPatches' = Tail(pendingPatches)
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<seqCounter, completedSeq, packedVal, packedLastUsed, packedInFlight,
                 packedFault, isDirectRing, ringLen, activeSlot, trimSlotLastUsed,
                 trimSlotReplayRes, trimFault, uploadRing, prodCursor, consCursor,
                 deferredInFlight, pendingNonDeferred, uploadFault,
                 managedMemLo, managedLogicalHi, managedCoherenceFault>>

CpuReadManagedBuffer ==
  /\ stepCount < MaxSteps
  /\ (FaultPartialPatchSkipWait \/ Len(pendingPatches) = 0)
  /\ managedCoherenceFault' =
       (managedCoherenceFault \/ (managedMemHi # managedLogicalHi) \/ (Len(pendingPatches) > 0))
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<seqCounter, completedSeq, packedVal, packedLastUsed, packedInFlight,
                 packedFault, isDirectRing, ringLen, activeSlot, trimSlotLastUsed,
                 trimSlotReplayRes, trimFault, uploadRing, prodCursor, consCursor,
                 deferredInFlight, pendingNonDeferred, uploadFault,
                 managedMemLo, managedMemHi, managedLogicalHi, pendingPatches>>

CpuReadDisjointManagedBuffer ==
  /\ stepCount < MaxSteps
  /\ managedCoherenceFault' = (managedCoherenceFault \/ (managedMemLo # 1))
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<seqCounter, completedSeq, packedVal, packedLastUsed, packedInFlight,
                 packedFault, isDirectRing, ringLen, activeSlot, trimSlotLastUsed,
                 trimSlotReplayRes, trimFault, uploadRing, prodCursor, consCursor,
                 deferredInFlight, pendingNonDeferred, uploadFault,
                 managedMemLo, managedMemHi, managedLogicalHi, pendingPatches>>

Done ==
  /\ stepCount = MaxSteps
  /\ UNCHANGED vars

Next ==
  \/ \E s \in PackedSlots : PackedDraw(s)
  \/ \E s \in PackedSlots, v \in Vals : PackedWriteIdleSlot(s, v)
  \/ GpuAdvanceWaterline
  \/ \E s \in TrimSlots : TouchTrimSlot(s)
  \/ TrimTailSlot
  \/ \E v \in Vals : ProduceDeferredUpload(v)
  \/ \E v \in Vals : ProduceAndCompleteNonDeferredUpload(v)
  \/ CompleteDeferredUpload
  \/ \E v \in Vals : SubmitManagedPartialPatch(v)
  \/ GpuCompleteManagedPatch
  \/ CpuReadManagedBuffer
  \/ CpuReadDisjointManagedBuffer
  \/ Done

Spec == Init /\ [][Next]_vars

PackedSlotsSafe == ~packedFault
TrimPreservesLiveAndDirectRing == ~trimFault
DeferredUploadBytesIntact == ~uploadFault
ManagedPatchCoherent ==
  /\ ~managedCoherenceFault
  /\ managedMemLo = 1
  /\ (Len(pendingPatches) = 0 => managedMemHi = managedLogicalHi)

====
