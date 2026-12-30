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
  FaultOverlayReadsOldest,
  FaultFlushPatchAheadOfChunk,
  FaultNonAtomicOverlayHandoff

ASSUME UploadCap \in Nat /\ UploadCap >= 2
ASSUME MaxSeq \in Nat /\ MaxSeq >= 3
ASSUME TrimTtl \in Nat /\ TrimTtl >= 1
ASSUME MaxSteps \in Nat /\ MaxSteps >= 1
ASSUME FaultStampIgnoresSubOffset \in BOOLEAN
ASSUME FaultTrimActiveOrDirectRing \in BOOLEAN
ASSUME FaultNonDeferredOvertakesDeferred \in BOOLEAN
ASSUME FaultPartialPatchSkipWait \in BOOLEAN
ASSUME FaultOverlayReadsOldest \in BOOLEAN
ASSUME FaultFlushPatchAheadOfChunk \in BOOLEAN
ASSUME FaultNonAtomicOverlayHandoff \in BOOLEAN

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
  \* --- Priority 3B: SharedCommandRing-ordered MANAGED partial patches ---
  ringProdSeq,
  ringConsSeq,
  unIngestedChunks,    \* sequence of [seq |-> Nat, expected |-> Vals]
  orderedPatches,      \* sequence of [afterSeq |-> Nat, val |-> Vals]
  unsealedDirty,       \* 0 (empty) or Vals (newest unsealed MANAGED write)
  unsealedAfterSeq,    \* 0..MaxSeq (producerSeq when unsealedDirty was recorded)
  gpuQueuedHi,         \* Vals (value visible on GPU after queued patches)
  stepCount

vars == <<seqCounter, completedSeq,
          packedVal, packedLastUsed, packedInFlight, packedFault,
          isDirectRing, ringLen, activeSlot, trimSlotLastUsed, trimSlotReplayRes, trimFault,
          uploadRing, prodCursor, consCursor, deferredInFlight, pendingNonDeferred, uploadFault,
          managedMemLo, managedMemHi, managedLogicalHi, pendingPatches, managedCoherenceFault,
          ringProdSeq, ringConsSeq, unIngestedChunks, orderedPatches, unsealedDirty,
          unsealedAfterSeq, gpuQueuedHi, stepCount>>

Max2(a, b) == IF a >= b THEN a ELSE b
Min2(a, b) == IF a <= b THEN a ELSE b

MinDeferredStart(S) ==
  CHOOSE m \in {e.start : e \in S} : \A x \in S : m <= x.start

RECURSIVE FlushOrderedCount(_, _, _)
FlushOrderedCount(seqP, nextSeq, flushAll) ==
  IF Len(seqP) = 0 THEN 0
  ELSE IF flushAll \/ Head(seqP).afterSeq < nextSeq
       THEN 1 + FlushOrderedCount(Tail(seqP), nextSeq, flushAll)
       ELSE 0

RECURSIVE TakeOrderedVals(_, _)
TakeOrderedVals(seqP, k) ==
  IF k = 0 THEN << >>
  ELSE <<Head(seqP).val>> \o TakeOrderedVals(Tail(seqP), k - 1)

RECURSIVE DropSeq(_, _)
DropSeq(seqP, k) ==
  IF k = 0 THEN seqP
  ELSE DropSeq(Tail(seqP), k - 1)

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
  /\ ringProdSeq \in 0..MaxSeq
  /\ ringConsSeq \in 0..MaxSeq
  /\ ringConsSeq <= ringProdSeq
  /\ Len(unIngestedChunks) <= 2
  /\ Len(orderedPatches) + Len(pendingPatches) + (IF unsealedDirty # 0 THEN 1 ELSE 0) <= 3
  /\ unsealedDirty \in 0..2
  /\ unsealedAfterSeq \in 0..MaxSeq
  /\ gpuQueuedHi \in Vals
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
  /\ ringProdSeq = 0
  /\ ringConsSeq = 0
  /\ unIngestedChunks = << >>
  /\ orderedPatches = << >>
  /\ unsealedDirty = 0
  /\ unsealedAfterSeq = 0
  /\ gpuQueuedHi = 1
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
                       managedLogicalHi, pendingPatches, managedCoherenceFault,
                       ringProdSeq, ringConsSeq, unIngestedChunks, orderedPatches,
                       unsealedDirty, unsealedAfterSeq, gpuQueuedHi>>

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
                       managedLogicalHi, pendingPatches, managedCoherenceFault,
                       ringProdSeq, ringConsSeq, unIngestedChunks, orderedPatches,
                       unsealedDirty, unsealedAfterSeq, gpuQueuedHi>>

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
                       managedLogicalHi, pendingPatches, managedCoherenceFault,
                       ringProdSeq, ringConsSeq, unIngestedChunks, orderedPatches,
                       unsealedDirty, unsealedAfterSeq, gpuQueuedHi>>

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
                       managedCoherenceFault,
                       ringProdSeq, ringConsSeq, unIngestedChunks, orderedPatches,
                       unsealedDirty, unsealedAfterSeq, gpuQueuedHi>>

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
                       managedCoherenceFault,
                       ringProdSeq, ringConsSeq, unIngestedChunks, orderedPatches,
                       unsealedDirty, unsealedAfterSeq, gpuQueuedHi>>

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
                       managedCoherenceFault,
                       ringProdSeq, ringConsSeq, unIngestedChunks, orderedPatches,
                       unsealedDirty, unsealedAfterSeq, gpuQueuedHi>>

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
                       managedCoherenceFault,
                       ringProdSeq, ringConsSeq, unIngestedChunks, orderedPatches,
                       unsealedDirty, unsealedAfterSeq, gpuQueuedHi>>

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
                         managedCoherenceFault,
                         ringProdSeq, ringConsSeq, unIngestedChunks, orderedPatches,
                         unsealedDirty, unsealedAfterSeq, gpuQueuedHi>>

\* ---------------------------------------------------------------------------
\* Priority 3A: Large MANAGED Small Partial-Lock GPU Patch + Bounded FIFO Overlay
\* ---------------------------------------------------------------------------
SubmitManagedPartialPatch(v) ==
  /\ stepCount < MaxSteps
  /\ Len(orderedPatches) = 0
  /\ Len(unIngestedChunks) = 0
  /\ unsealedDirty = 0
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
        /\ gpuQueuedHi' = v
        /\ managedCoherenceFault' = (managedCoherenceFault \/ sawStale \/ dataRace)
        /\ stepCount' = stepCount + 1
        /\ UNCHANGED <<seqCounter, completedSeq, packedVal, packedLastUsed, packedInFlight,
                       packedFault, isDirectRing, ringLen, activeSlot, trimSlotLastUsed,
                       trimSlotReplayRes, trimFault, uploadRing, prodCursor, consCursor,
                       deferredInFlight, pendingNonDeferred, uploadFault,
                       managedMemLo, managedMemHi,
                       ringProdSeq, ringConsSeq, unIngestedChunks, orderedPatches,
                       unsealedDirty, unsealedAfterSeq>>

PePublishChunkForManaged ==
  /\ stepCount < MaxSteps
  /\ ringProdSeq < MaxSeq
  /\ Len(unIngestedChunks) < 2
  /\ LET nextSeq == ringProdSeq + 1
     IN /\ unIngestedChunks' = Append(unIngestedChunks,
                                     [seq |-> nextSeq, expected |-> managedLogicalHi])
        /\ ringProdSeq' = nextSeq
        /\ stepCount' = stepCount + 1
        /\ UNCHANGED <<seqCounter, completedSeq, packedVal, packedLastUsed, packedInFlight,
                       packedFault, isDirectRing, ringLen, activeSlot, trimSlotLastUsed,
                       trimSlotReplayRes, trimFault, uploadRing, prodCursor, consCursor,
                       deferredInFlight, pendingNonDeferred, uploadFault, managedMemLo,
                       managedMemHi, managedLogicalHi, pendingPatches, managedCoherenceFault,
                       ringConsSeq, orderedPatches, unsealedDirty, unsealedAfterSeq, gpuQueuedHi>>

SubmitOrderedManagedPartialPatch(v) ==
  /\ stepCount < MaxSteps
  /\ Len(orderedPatches) + Len(pendingPatches) + (IF unsealedDirty # 0 THEN 1 ELSE 0) < 3
  /\ LET newestKnown ==
           IF unsealedDirty # 0
           THEN unsealedDirty
           ELSE IF Len(orderedPatches) > 0
           THEN orderedPatches[Len(orderedPatches)].val
           ELSE IF Len(pendingPatches) > 0
           THEN pendingPatches[Len(pendingPatches)]
           ELSE managedMemHi
         oldestKnown ==
           IF Len(pendingPatches) > 0
           THEN Head(pendingPatches)
           ELSE IF Len(orderedPatches) > 0
           THEN Head(orderedPatches).val
           ELSE IF unsealedDirty # 0
           THEN unsealedDirty
           ELSE managedMemHi
         cpuObserved ==
           IF FaultPartialPatchSkipWait
           THEN managedMemHi
           ELSE IF FaultNonAtomicOverlayHandoff /\ Len(orderedPatches) > 0
           THEN IF Len(pendingPatches) > 0 THEN pendingPatches[Len(pendingPatches)] ELSE managedMemHi
           ELSE IF FaultOverlayReadsOldest
           THEN oldestKnown
           ELSE newestKnown
         dataRace == (FaultPartialPatchSkipWait /\
                      (Len(pendingPatches) > 0 \/ Len(orderedPatches) > 0 \/ unsealedDirty # 0))
         sawStale == (cpuObserved # managedLogicalHi)
         nextOrdered ==
           IF unsealedDirty # 0
           THEN Append(orderedPatches, [afterSeq |-> unsealedAfterSeq, val |-> unsealedDirty])
           ELSE orderedPatches
     IN /\ orderedPatches' = nextOrdered
        /\ unsealedDirty' = v
        /\ unsealedAfterSeq' = ringProdSeq
        /\ managedLogicalHi' = v
        /\ managedCoherenceFault' = (managedCoherenceFault \/ sawStale \/ dataRace)
        /\ stepCount' = stepCount + 1
        /\ UNCHANGED <<seqCounter, completedSeq, packedVal, packedLastUsed, packedInFlight,
                       packedFault, isDirectRing, ringLen, activeSlot, trimSlotLastUsed,
                       trimSlotReplayRes, trimFault, uploadRing, prodCursor, consCursor,
                       deferredInFlight, pendingNonDeferred, uploadFault, managedMemLo,
                       managedMemHi, pendingPatches, ringProdSeq, ringConsSeq,
                       unIngestedChunks, gpuQueuedHi>>

WorkerIngestOrderedChunk ==
  /\ stepCount < MaxSteps
  /\ Len(unIngestedChunks) > 0
  /\ LET chunk == Head(unIngestedChunks)
         flushCount == FlushOrderedCount(orderedPatches, chunk.seq, FaultFlushPatchAheadOfChunk)
         flushedVals == TakeOrderedVals(orderedPatches, flushCount)
         flushUnsealed ==
           (unsealedDirty # 0) /\
           (FaultFlushPatchAheadOfChunk \/ unsealedAfterSeq < chunk.seq)
         nextPending ==
           pendingPatches \o flushedVals \o (IF flushUnsealed THEN <<unsealedDirty>> ELSE << >>)
         nextOrdered == DropSeq(orderedPatches, flushCount)
         nextUnsealed == IF flushUnsealed THEN 0 ELSE unsealedDirty
         nextUnsealedSeq == IF flushUnsealed THEN 0 ELSE unsealedAfterSeq
         nextGpuQueued ==
           IF flushUnsealed THEN unsealedDirty
           ELSE IF flushCount > 0 THEN flushedVals[flushCount]
           ELSE gpuQueuedHi
         staleChunkRead == (nextGpuQueued # chunk.expected)
     IN /\ pendingPatches' = nextPending
        /\ orderedPatches' = nextOrdered
        /\ unsealedDirty' = nextUnsealed
        /\ unsealedAfterSeq' = nextUnsealedSeq
        /\ unIngestedChunks' = Tail(unIngestedChunks)
        /\ ringConsSeq' = chunk.seq
        /\ gpuQueuedHi' = nextGpuQueued
        /\ managedCoherenceFault' = (managedCoherenceFault \/ staleChunkRead)
        /\ stepCount' = stepCount + 1
        /\ UNCHANGED <<seqCounter, completedSeq, packedVal, packedLastUsed, packedInFlight,
                       packedFault, isDirectRing, ringLen, activeSlot, trimSlotLastUsed,
                       trimSlotReplayRes, trimFault, uploadRing, prodCursor, consCursor,
                       deferredInFlight, pendingNonDeferred, uploadFault, managedMemLo,
                       managedMemHi, managedLogicalHi, ringProdSeq>>

\* C1/H9: Roll back the newest unsubmitted GPU patch without marking gpuCompleted,
\* keeping its payload ahead of newer deferred entries for Reset/retry.
RollbackManagedGpuPatch ==
  /\ stepCount < MaxSteps
  /\ Len(pendingPatches) > 0
  /\ Len(orderedPatches) + Len(pendingPatches) + (IF unsealedDirty # 0 THEN 1 ELSE 0) <= 3
  /\ LET rolled == pendingPatches[Len(pendingPatches)]
     IN /\ pendingPatches' = SubSeq(pendingPatches, 1, Len(pendingPatches) - 1)
        /\ orderedPatches' = <<[afterSeq |-> ringConsSeq, val |-> rolled]>> \o orderedPatches
        /\ stepCount' = stepCount + 1
        /\ UNCHANGED <<seqCounter, completedSeq, packedVal, packedLastUsed, packedInFlight,
                       packedFault, isDirectRing, ringLen, activeSlot, trimSlotLastUsed,
                       trimSlotReplayRes, trimFault, uploadRing, prodCursor, consCursor,
                       deferredInFlight, pendingNonDeferred, uploadFault, managedMemLo,
                       managedMemHi, managedLogicalHi, managedCoherenceFault,
                       ringProdSeq, ringConsSeq, unIngestedChunks,
                       unsealedDirty, unsealedAfterSeq, gpuQueuedHi>>

\* H9: Fail-stop Reset drops unIngestedChunks (ring rebase), waits for GPU idle,
\* and applies pendingPatches -> orderedPatches -> unsealedDirty in strict
\* chronological order (matches fixed prepareDeviceForReset).
FailStopResetRecover ==
  /\ stepCount < MaxSteps
  /\ (Len(pendingPatches) > 0 \/ Len(orderedPatches) > 0 \/ unsealedDirty # 0)
  /\ LET afterPending == IF Len(pendingPatches) > 0
                         THEN pendingPatches[Len(pendingPatches)]
                         ELSE managedMemHi
         afterOrdered == IF Len(orderedPatches) > 0
                         THEN orderedPatches[Len(orderedPatches)].val
                         ELSE afterPending
         finalSafe == IF unsealedDirty # 0 THEN unsealedDirty ELSE afterOrdered
         finalVal == IF FaultNonAtomicOverlayHandoff /\ Len(orderedPatches) > 0 /\ unsealedDirty # 0
                     THEN afterOrdered
                     ELSE finalSafe
     IN /\ managedMemHi' = finalVal
        /\ gpuQueuedHi' = finalVal
        /\ pendingPatches' = << >>
        /\ orderedPatches' = << >>
        /\ unIngestedChunks' = << >>
        /\ ringConsSeq' = ringProdSeq
        /\ unsealedDirty' = 0
        /\ unsealedAfterSeq' = 0
        /\ managedCoherenceFault' = (managedCoherenceFault \/ (finalVal # managedLogicalHi))
        /\ stepCount' = stepCount + 1
        /\ UNCHANGED <<seqCounter, completedSeq, packedVal, packedLastUsed, packedInFlight,
                       packedFault, isDirectRing, ringLen, activeSlot, trimSlotLastUsed,
                       trimSlotReplayRes, trimFault, uploadRing, prodCursor, consCursor,
                       deferredInFlight, pendingNonDeferred, uploadFault, managedMemLo,
                       managedLogicalHi, ringProdSeq>>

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
                 managedMemLo, managedLogicalHi, managedCoherenceFault,
                 ringProdSeq, ringConsSeq, unIngestedChunks, orderedPatches,
                 unsealedDirty, unsealedAfterSeq, gpuQueuedHi>>

CpuReadManagedBuffer ==
  /\ stepCount < MaxSteps
  /\ (FaultPartialPatchSkipWait \/
      (Len(pendingPatches) = 0 /\ Len(orderedPatches) = 0 /\ unsealedDirty = 0))
  /\ managedCoherenceFault' =
       (managedCoherenceFault \/ (managedMemHi # managedLogicalHi) \/
        (Len(pendingPatches) > 0) \/ (Len(orderedPatches) > 0) \/ (unsealedDirty # 0))
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<seqCounter, completedSeq, packedVal, packedLastUsed, packedInFlight,
                 packedFault, isDirectRing, ringLen, activeSlot, trimSlotLastUsed,
                 trimSlotReplayRes, trimFault, uploadRing, prodCursor, consCursor,
                 deferredInFlight, pendingNonDeferred, uploadFault,
                 managedMemLo, managedMemHi, managedLogicalHi, pendingPatches,
                 ringProdSeq, ringConsSeq, unIngestedChunks, orderedPatches,
                 unsealedDirty, unsealedAfterSeq, gpuQueuedHi>>

CpuReadDisjointManagedBuffer ==
  /\ stepCount < MaxSteps
  /\ managedCoherenceFault' = (managedCoherenceFault \/ (managedMemLo # 1))
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<seqCounter, completedSeq, packedVal, packedLastUsed, packedInFlight,
                 packedFault, isDirectRing, ringLen, activeSlot, trimSlotLastUsed,
                 trimSlotReplayRes, trimFault, uploadRing, prodCursor, consCursor,
                 deferredInFlight, pendingNonDeferred, uploadFault,
                 managedMemLo, managedMemHi, managedLogicalHi, pendingPatches,
                 ringProdSeq, ringConsSeq, unIngestedChunks, orderedPatches,
                 unsealedDirty, unsealedAfterSeq, gpuQueuedHi>>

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
  \/ PePublishChunkForManaged
  \/ \E v \in Vals : SubmitOrderedManagedPartialPatch(v)
  \/ WorkerIngestOrderedChunk
  \/ RollbackManagedGpuPatch
  \/ FailStopResetRecover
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
  /\ ((Len(pendingPatches) = 0 /\ Len(orderedPatches) = 0 /\ unsealedDirty = 0) =>
        managedMemHi = managedLogicalHi)

====
