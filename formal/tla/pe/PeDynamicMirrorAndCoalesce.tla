---- MODULE PeDynamicMirrorAndCoalesce ----
EXTENDS Integers

\* Bounded temporal safety & liveness model for reversible DirectRing <->
\* DynamicMirror transitions, nested-lock mirror invalidation & NOOVERWRITE
\* promotion, pre-commit full-DISCARD / DirectSlabSwitch coalescing (including
\* Unix zcMode == 3 superseded DirectSlabSwitch ordering), and OOM
\* sharedUploadRingNeedsConsumerAdvance recovery liveness across:
\*   - src/d3d9/pe/d3d9_pe_device_child_buffer.cpp
\*   - src/d3d9/pe/d3d9_pe_device_recorder_upload.cpp
\*   - src/d3d9/provider/device_c_direct_wire_ingress.cpp
\*
\* Fault toggles drive named *.counterexample.cfg negative controls:
\*   - AllowSkipChunkFlushOnSeed: omits chunkHasInStreamUploadCommit flush when
\*     seeding DynamicMirror from backend storage.
\*   - AllowInPlaceOverwriteAfterCommit: rewrites a shared-upload-ring slot in
\*     place after EmitDrawToChunk pinned it in the open chunk.
\*   - AllowSkipExitSlabStamp: leaves slabLastSeq unchanged when exiting an
\*     active DirectRing slab into DynamicMirror or StagedDynamic.
\*   - AllowSkipNestedMirrorInvalidate: retains mirrorValid = TRUE after a
\*     nested writable commit bypasses the mirror directly to backend storage.
\*   - AllowDropOomNeedsAdvance: omits setting needsConsumerAdvance = TRUE on
\*     TryUploadStagedDynamicForChild OOM catch (...), leaking ring capacity.

CONSTANTS
  MaxOps,
  RingCap,
  AllowSkipChunkFlushOnSeed,
  AllowInPlaceOverwriteAfterCommit,
  AllowSkipExitSlabStamp,
  AllowSkipNestedMirrorInvalidate,
  AllowDropOomNeedsAdvance

Slabs == {1, 2}
Vals == {1, 2}
MaxSeq == MaxOps + 2

VARIABLES
  refVal,
  backendVal,
  drEnabled,
  drActive,
  drActiveSlab,
  slabVal,
  slabLastSeq,
  slabInFlight,
  mirrorValid,
  mirrorVal,
  lockKind,
  nestedWritten,
  activeLocks,
  ringWrite,
  ringConsumed,
  needsConsumerAdvance,
  stagedOp,
  stagedVal,
  stagedSlot,
  chunkHasInStreamCommit,
  chunkCommittedVal,
  chunkSlotPinned,
  chunkCommittedSlab,
  prodSeq,
  compSeq,
  opsLeft,
  staleSeedFault,
  overwriteInFlightFault,
  slabReuseFault

vars == <<refVal, backendVal, drEnabled, drActive, drActiveSlab, slabVal,
          slabLastSeq, slabInFlight, mirrorValid, mirrorVal, lockKind,
          nestedWritten, activeLocks, ringWrite, ringConsumed,
          needsConsumerAdvance, stagedOp, stagedVal, stagedSlot,
          chunkHasInStreamCommit, chunkCommittedVal, chunkSlotPinned,
          chunkCommittedSlab, prodSeq, compSeq, opsLeft, staleSeedFault,
          overwriteInFlightFault, slabReuseFault>>

TypeOK ==
  /\ refVal \in 0..2
  /\ backendVal \in 0..2
  /\ drEnabled \in BOOLEAN
  /\ drActive \in BOOLEAN
  /\ drActiveSlab \in Slabs
  /\ slabVal \in [Slabs -> 0..2]
  /\ slabLastSeq \in [Slabs -> 0..(MaxSeq + 1)]
  /\ slabInFlight \in [Slabs -> BOOLEAN]
  /\ mirrorValid \in BOOLEAN
  /\ mirrorVal \in 0..2
  /\ lockKind \in {"none", "mirror_noow", "mirror_full", "staged"}
  /\ nestedWritten \in BOOLEAN
  /\ activeLocks \in 0..1
  /\ ringWrite \in 0..MaxOps
  /\ ringConsumed \in 0..MaxOps
  /\ needsConsumerAdvance \in BOOLEAN
  /\ stagedOp \in {"none", "discard_upload", "slab_switch"}
  /\ stagedVal \in 0..2
  /\ stagedSlot \in 0..(RingCap - 1)
  /\ chunkHasInStreamCommit \in BOOLEAN
  /\ chunkCommittedVal \in 0..2
  /\ chunkSlotPinned \in -1..(RingCap - 1)
  /\ chunkCommittedSlab \in 0..2
  /\ prodSeq \in 0..MaxSeq
  /\ compSeq \in 0..MaxSeq
  /\ opsLeft \in 0..MaxOps
  /\ staleSeedFault \in BOOLEAN
  /\ overwriteInFlightFault \in BOOLEAN
  /\ slabReuseFault \in BOOLEAN

Init ==
  /\ refVal = 0
  /\ backendVal = 0
  /\ drEnabled = TRUE
  /\ drActive = FALSE
  /\ drActiveSlab = 1
  /\ slabVal = [s \in Slabs |-> 0]
  /\ slabLastSeq = [s \in Slabs |-> 0]
  /\ slabInFlight = [s \in Slabs |-> FALSE]
  /\ mirrorValid = FALSE
  /\ mirrorVal = 0
  /\ lockKind = "none"
  /\ nestedWritten = FALSE
  /\ activeLocks = 0
  /\ ringWrite = 0
  /\ ringConsumed = 0
  /\ needsConsumerAdvance = FALSE
  /\ stagedOp = "none"
  /\ stagedVal = 0
  /\ stagedSlot = 0
  /\ chunkHasInStreamCommit = FALSE
  /\ chunkCommittedVal = 0
  /\ chunkSlotPinned = -1
  /\ chunkCommittedSlab = 0
  /\ prodSeq = 0
  /\ compSeq = 0
  /\ opsLeft = MaxOps
  /\ staleSeedFault = FALSE
  /\ overwriteInFlightFault = FALSE
  /\ slabReuseFault = FALSE

\* DirectRing SyncWrite rotation (including reversible return when ~drActive
\* and CommitDirectSlabSwitchForChild coalescing when stagedOp = "slab_switch").
LockDirectRingSyncWrite(v) ==
  /\ opsLeft > 0
  /\ lockKind = "none"
  /\ drEnabled
  /\ stagedOp /= "discard_upload"
  /\ \E s \in Slabs :
       /\ (~drActive \/ s /= drActiveSlab)
       /\ slabLastSeq[s] <= compSeq
       /\ IF slabInFlight[s] THEN slabReuseFault' = TRUE ELSE slabReuseFault' = slabReuseFault
       /\ LET needFlush == (~drActive /\ ~mirrorValid /\ chunkHasInStreamCommit)
              nextProd == IF needFlush THEN prodSeq + 1 ELSE prodSeq
          IN /\ IF drActive THEN
                  slabLastSeq' = [slabLastSeq EXCEPT ![drActiveSlab] = prodSeq + 1]
                ELSE
                  slabLastSeq' = slabLastSeq
             /\ IF needFlush THEN
                  /\ backendVal' = chunkCommittedVal
                  /\ chunkHasInStreamCommit' = FALSE
                  /\ chunkSlotPinned' = -1
                  /\ chunkCommittedSlab' = 0
                  /\ slabInFlight' = [sl \in Slabs |-> FALSE]
                  /\ prodSeq' = nextProd
                  /\ compSeq' = nextProd
                  /\ ringConsumed' = IF activeLocks = 0 THEN ringWrite ELSE ringConsumed
                  /\ needsConsumerAdvance' = (activeLocks > 0)
                ELSE
                  /\ UNCHANGED <<backendVal, chunkHasInStreamCommit, chunkSlotPinned,
                                 chunkCommittedSlab, slabInFlight, prodSeq, compSeq,
                                 ringConsumed, needsConsumerAdvance>>
             /\ drActive' = TRUE
             /\ drActiveSlab' = s
             /\ slabVal' = [slabVal EXCEPT ![s] = v]
             /\ refVal' = v
             /\ mirrorValid' = FALSE
             /\ stagedOp' = "slab_switch"
             /\ stagedVal' = s
             /\ opsLeft' = opsLeft - 1
  /\ UNCHANGED <<drEnabled, mirrorVal, lockKind, nestedWritten, activeLocks,
                 ringWrite, stagedSlot, chunkCommittedVal, staleSeedFault,
                 overwriteInFlightFault>>

\* Enter DynamicMirror lock; seeds from active slab, or flushes staged + open
\* chunk to backend storage unless AllowSkipChunkFlushOnSeed omits chunk flush.
EnterDynamicMirrorLock(isNoOverwrite) ==
  /\ opsLeft > 0
  /\ lockKind = "none"
  /\ IF mirrorValid THEN
       /\ lockKind' = IF isNoOverwrite THEN "mirror_noow" ELSE "mirror_full"
       /\ UNCHANGED <<backendVal, drActive, slabLastSeq, slabInFlight,
                      mirrorValid, mirrorVal, ringConsumed, needsConsumerAdvance,
                      stagedOp, stagedVal, chunkHasInStreamCommit, chunkCommittedVal,
                      chunkSlotPinned, chunkCommittedSlab, prodSeq, compSeq,
                      staleSeedFault>>
     ELSE
       /\ lockKind' = "mirror_full"
       /\ mirrorValid' = TRUE
       /\ IF drActive THEN
            /\ mirrorVal' = slabVal[drActiveSlab]
            /\ drActive' = FALSE
            /\ slabLastSeq' =
                 IF AllowSkipExitSlabStamp THEN slabLastSeq
                 ELSE [slabLastSeq EXCEPT ![drActiveSlab] = prodSeq + 1]
            /\ UNCHANGED <<backendVal, slabInFlight, ringConsumed, needsConsumerAdvance,
                           stagedOp, stagedVal, chunkHasInStreamCommit, chunkCommittedVal,
                           chunkSlotPinned, chunkCommittedSlab, prodSeq, compSeq,
                           staleSeedFault>>
          ELSE
            /\ drActive' = FALSE
            /\ slabLastSeq' = slabLastSeq
            /\ IF AllowSkipChunkFlushOnSeed THEN
                 /\ IF stagedOp /= "none" THEN
                      /\ backendVal' = IF stagedOp = "slab_switch" THEN slabVal[stagedVal] ELSE stagedVal
                      /\ stagedOp' = "none"
                      /\ stagedVal' = 0
                    ELSE
                      /\ UNCHANGED <<backendVal, stagedOp, stagedVal>>
                 /\ mirrorVal' = IF stagedOp /= "none" THEN
                                   (IF stagedOp = "slab_switch" THEN slabVal[stagedVal] ELSE stagedVal)
                                 ELSE backendVal
                 /\ staleSeedFault' =
                      IF (IF stagedOp /= "none" THEN
                            (IF stagedOp = "slab_switch" THEN slabVal[stagedVal] ELSE stagedVal)
                          ELSE backendVal) /= refVal
                      THEN TRUE ELSE staleSeedFault
                 /\ UNCHANGED <<slabInFlight, ringConsumed, needsConsumerAdvance,
                                chunkHasInStreamCommit, chunkCommittedVal,
                                chunkSlotPinned, chunkCommittedSlab, prodSeq, compSeq>>
               ELSE
                 /\ IF stagedOp /= "none" \/ chunkHasInStreamCommit THEN
                      /\ backendVal' = refVal
                      /\ stagedOp' = "none"
                      /\ stagedVal' = 0
                      /\ chunkHasInStreamCommit' = FALSE
                      /\ chunkCommittedVal' = refVal
                      /\ chunkSlotPinned' = -1
                      /\ chunkCommittedSlab' = 0
                      /\ slabInFlight' = [sl \in Slabs |-> FALSE]
                      /\ prodSeq' = prodSeq + 1
                      /\ compSeq' = prodSeq + 1
                      /\ ringConsumed' = IF activeLocks = 0 THEN ringWrite ELSE ringConsumed
                      /\ needsConsumerAdvance' = (activeLocks > 0)
                    ELSE
                      /\ UNCHANGED <<backendVal, stagedOp, stagedVal, chunkHasInStreamCommit,
                                     chunkCommittedVal, chunkSlotPinned, chunkCommittedSlab,
                                     slabInFlight, prodSeq, compSeq, ringConsumed,
                                     needsConsumerAdvance>>
                 /\ mirrorVal' = refVal
                 /\ staleSeedFault' = staleSeedFault
  /\ opsLeft' = opsLeft - 1
  /\ UNCHANGED <<refVal, drEnabled, drActiveSlab, slabVal, nestedWritten,
                 activeLocks, ringWrite, stagedSlot, overwriteInFlightFault,
                 slabReuseFault>>

\* Nested writable lock while outer DynamicMirror lock is open: promotes
\* NOOVERWRITE outer lock to fullRename (stagedIsDiscard = true).
NestedWriteWhileLocked(v) ==
  /\ opsLeft > 0
  /\ lockKind \in {"mirror_noow", "mirror_full"}
  /\ ~nestedWritten
  /\ lockKind' = "mirror_full"
  /\ nestedWritten' = TRUE
  /\ refVal' = v
  /\ opsLeft' = opsLeft - 1
  /\ UNCHANGED <<backendVal, drEnabled, drActive, drActiveSlab, slabVal,
                 slabLastSeq, slabInFlight, mirrorValid, mirrorVal,
                 activeLocks, ringWrite, ringConsumed, needsConsumerAdvance,
                 stagedOp, stagedVal, stagedSlot, chunkHasInStreamCommit,
                 chunkCommittedVal, chunkSlotPinned, chunkCommittedSlab,
                 prodSeq, compSeq, staleSeedFault, overwriteInFlightFault,
                 slabReuseFault>>

\* In-place full-DISCARD coalescing before EmitDrawToChunk (or buggy rewrite
\* after chunk commit when AllowInPlaceOverwriteAfterCommit is enabled).
UnlockDynamicMirrorCoalesce(v) ==
  /\ lockKind = "mirror_full"
  /\ (stagedOp = "discard_upload"
      \/ (AllowInPlaceOverwriteAfterCommit /\ stagedOp = "none" /\ chunkSlotPinned >= 0))
  /\ lockKind' = "none"
  /\ nestedWritten' = FALSE
  /\ IF stagedOp = "discard_upload" THEN
       /\ overwriteInFlightFault' = overwriteInFlightFault
       /\ IF nestedWritten THEN
            /\ backendVal' = refVal
            /\ stagedOp' = "none"
            /\ stagedVal' = 0
            /\ chunkHasInStreamCommit' = FALSE
            /\ chunkSlotPinned' = -1
            /\ chunkCommittedSlab' = 0
            /\ slabInFlight' = [sl \in Slabs |-> FALSE]
            /\ prodSeq' = prodSeq + 1
            /\ compSeq' = prodSeq + 1
            /\ ringConsumed' = ringWrite
            /\ needsConsumerAdvance' = FALSE
            /\ mirrorValid' = IF AllowSkipNestedMirrorInvalidate THEN TRUE ELSE FALSE
            /\ UNCHANGED <<refVal, mirrorVal>>
          ELSE
            /\ stagedVal' = v
            /\ refVal' = v
            /\ mirrorVal' = v
            /\ UNCHANGED <<backendVal, stagedOp, chunkHasInStreamCommit,
                           chunkSlotPinned, chunkCommittedSlab, slabInFlight,
                           prodSeq, compSeq, ringConsumed, needsConsumerAdvance,
                           mirrorValid>>
     ELSE
       /\ overwriteInFlightFault' = TRUE
       /\ UNCHANGED <<refVal, backendVal, stagedOp, stagedVal,
                      chunkHasInStreamCommit, chunkSlotPinned, chunkCommittedSlab,
                      slabInFlight, prodSeq, compSeq, ringConsumed,
                      needsConsumerAdvance, mirrorValid, mirrorVal>>
  /\ UNCHANGED <<drEnabled, drActive, drActiveSlab, slabVal, slabLastSeq,
                 activeLocks, ringWrite, stagedSlot, chunkCommittedVal,
                 opsLeft, staleSeedFault, slabReuseFault>>

\* Normal shared-upload-ring slot allocation on DynamicMirror unlock.
UnlockDynamicMirrorAlloc(v) ==
  /\ lockKind \in {"mirror_noow", "mirror_full"}
  /\ ringWrite - ringConsumed < RingCap
  /\ (stagedOp /= "discard_upload" \/ lockKind = "mirror_noow")
  /\ lockKind' = "none"
  /\ nestedWritten' = FALSE
  /\ ringWrite' = ringWrite + 1
  /\ IF nestedWritten THEN
       /\ backendVal' = refVal
       /\ stagedOp' = "none"
       /\ stagedVal' = 0
       /\ stagedSlot' = ringWrite % RingCap
       /\ chunkHasInStreamCommit' = FALSE
       /\ chunkSlotPinned' = -1
       /\ chunkCommittedSlab' = 0
       /\ slabInFlight' = [sl \in Slabs |-> FALSE]
       /\ prodSeq' = prodSeq + 1
       /\ compSeq' = prodSeq + 1
       /\ ringConsumed' = ringWrite + 1
       /\ needsConsumerAdvance' = FALSE
       /\ mirrorValid' = IF AllowSkipNestedMirrorInvalidate THEN TRUE ELSE FALSE
       /\ UNCHANGED <<refVal, mirrorVal>>
     ELSE
       /\ stagedOp' = "discard_upload"
       /\ stagedSlot' = ringWrite % RingCap
       /\ stagedVal' = v
       /\ refVal' = v
       /\ mirrorVal' = v
       /\ UNCHANGED <<backendVal, chunkHasInStreamCommit, chunkSlotPinned,
                      chunkCommittedSlab, slabInFlight, prodSeq, compSeq,
                      ringConsumed, needsConsumerAdvance, mirrorValid>>
  /\ UNCHANGED <<drEnabled, drActive, drActiveSlab, slabVal, slabLastSeq,
                 activeLocks, chunkCommittedVal, opsLeft, staleSeedFault,
                 overwriteInFlightFault, slabReuseFault>>

\* TryUploadStagedDynamicForChild allocated a slot then hit OOM in push_back
\* catch (...), falling back to sync backend write while setting
\* needsConsumerAdvance = TRUE (unless AllowDropOomNeedsAdvance omits it).
UnlockDynamicMirrorOom(v) ==
  /\ lockKind \in {"mirror_noow", "mirror_full"}
  /\ ringWrite - ringConsumed < RingCap
  /\ lockKind' = "none"
  /\ nestedWritten' = FALSE
  /\ ringWrite' = ringWrite + 1
  /\ needsConsumerAdvance' =
       IF AllowDropOomNeedsAdvance THEN needsConsumerAdvance ELSE TRUE
  /\ backendVal' = IF nestedWritten THEN refVal ELSE v
  /\ refVal' = IF nestedWritten THEN refVal ELSE v
  /\ mirrorVal' = v
  /\ mirrorValid' = IF nestedWritten /\ ~AllowSkipNestedMirrorInvalidate THEN FALSE ELSE TRUE
  /\ stagedOp' = "none"
  /\ stagedVal' = 0
  /\ chunkHasInStreamCommit' = FALSE
  /\ chunkSlotPinned' = -1
  /\ chunkCommittedSlab' = 0
  /\ slabInFlight' = [sl \in Slabs |-> FALSE]
  /\ prodSeq' = IF stagedOp /= "none" \/ chunkHasInStreamCommit THEN prodSeq + 1 ELSE prodSeq
  /\ compSeq' = IF stagedOp /= "none" \/ chunkHasInStreamCommit THEN prodSeq + 1 ELSE prodSeq
  /\ UNCHANGED <<drEnabled, drActive, drActiveSlab, slabVal, slabLastSeq,
                 activeLocks, ringConsumed, stagedSlot, chunkCommittedVal,
                 opsLeft, staleSeedFault, overwriteInFlightFault, slabReuseFault>>

\* Ring-full synchronous fallback on DynamicMirror unlock: flushes staged +
\* open chunk, reclaims ring space (activeLocks = 0), and writes backend.
UnlockDynamicMirrorSyncFallback(v) ==
  /\ lockKind \in {"mirror_noow", "mirror_full"}
  /\ ringWrite - ringConsumed = RingCap
  /\ lockKind' = "none"
  /\ nestedWritten' = FALSE
  /\ backendVal' = IF nestedWritten THEN refVal ELSE v
  /\ refVal' = IF nestedWritten THEN refVal ELSE v
  /\ mirrorVal' = v
  /\ mirrorValid' = IF nestedWritten /\ ~AllowSkipNestedMirrorInvalidate THEN FALSE ELSE TRUE
  /\ stagedOp' = "none"
  /\ stagedVal' = 0
  /\ chunkHasInStreamCommit' = FALSE
  /\ chunkSlotPinned' = -1
  /\ chunkCommittedSlab' = 0
  /\ slabInFlight' = [sl \in Slabs |-> FALSE]
  /\ prodSeq' = IF stagedOp /= "none" \/ chunkHasInStreamCommit THEN prodSeq + 1 ELSE prodSeq
  /\ compSeq' = IF stagedOp /= "none" \/ chunkHasInStreamCommit THEN prodSeq + 1 ELSE prodSeq
  /\ ringConsumed' = ringWrite
  /\ needsConsumerAdvance' = FALSE
  /\ UNCHANGED <<drEnabled, drActive, drActiveSlab, slabVal, slabLastSeq,
                 activeLocks, ringWrite, stagedSlot, chunkCommittedVal,
                 opsLeft, staleSeedFault, overwriteInFlightFault, slabReuseFault>>

\* StagedDynamic direct ring acquire/commit/abort (models activeLocks > 0).
LockStagedAcquire ==
  /\ opsLeft > 0
  /\ lockKind = "none"
  /\ activeLocks = 0
  /\ ringWrite - ringConsumed < RingCap
  /\ stagedOp /= "discard_upload"
  /\ ringWrite' = ringWrite + 1
  /\ activeLocks' = 1
  /\ lockKind' = "staged"
  /\ IF drActive THEN
       slabLastSeq' =
         IF AllowSkipExitSlabStamp THEN slabLastSeq
         ELSE [slabLastSeq EXCEPT ![drActiveSlab] = prodSeq + 1]
     ELSE
       slabLastSeq' = slabLastSeq
  /\ drActive' = FALSE
  /\ mirrorValid' = FALSE
  /\ opsLeft' = opsLeft - 1
  /\ UNCHANGED <<refVal, backendVal, drEnabled, drActiveSlab, slabVal,
                 slabInFlight, mirrorVal, nestedWritten, ringConsumed,
                 needsConsumerAdvance, stagedOp, stagedVal, stagedSlot,
                 chunkHasInStreamCommit, chunkCommittedVal, chunkSlotPinned,
                 chunkCommittedSlab, prodSeq, compSeq, staleSeedFault,
                 overwriteInFlightFault, slabReuseFault>>

UnlockStagedCommit(v) ==
  /\ lockKind = "staged"
  /\ activeLocks = 1
  /\ activeLocks' = 0
  /\ lockKind' = "none"
  /\ stagedOp' = "discard_upload"
  /\ stagedSlot' = (ringWrite - 1) % RingCap
  /\ stagedVal' = v
  /\ refVal' = v
  /\ UNCHANGED <<backendVal, drEnabled, drActive, drActiveSlab, slabVal,
                 slabLastSeq, slabInFlight, mirrorValid, mirrorVal,
                 nestedWritten, ringWrite, ringConsumed, needsConsumerAdvance,
                 chunkHasInStreamCommit, chunkCommittedVal, chunkSlotPinned,
                 chunkCommittedSlab, prodSeq, compSeq, opsLeft, staleSeedFault,
                 overwriteInFlightFault, slabReuseFault>>

AbortStaged ==
  /\ lockKind = "staged"
  /\ activeLocks = 1
  /\ activeLocks' = 0
  /\ lockKind' = "none"
  /\ needsConsumerAdvance' = TRUE
  /\ UNCHANGED <<refVal, backendVal, drEnabled, drActive, drActiveSlab, slabVal,
                 slabLastSeq, slabInFlight, mirrorValid, mirrorVal,
                 nestedWritten, ringWrite, ringConsumed, stagedOp, stagedVal,
                 stagedSlot, chunkHasInStreamCommit, chunkCommittedVal,
                 chunkSlotPinned, chunkCommittedSlab, prodSeq, compSeq, opsLeft,
                 staleSeedFault, overwriteInFlightFault, slabReuseFault>>

\* EmitDrawToChunk moves staged upload or DirectSlabSwitch into the open chunk.
\* A DISCARD upload supersedes any prior chunkCommittedSlab (Unix zcMode == 3),
\* while leaving slabInFlight TRUE until GPU completion.
EmitDrawToChunk ==
  /\ stagedOp /= "none"
  /\ chunkHasInStreamCommit' = TRUE
  /\ IF stagedOp = "discard_upload" THEN
       /\ chunkCommittedVal' = stagedVal
       /\ chunkSlotPinned' = stagedSlot
       /\ chunkCommittedSlab' = 0
       /\ UNCHANGED slabInFlight
     ELSE
       /\ chunkCommittedVal' = slabVal[stagedVal]
       /\ chunkSlotPinned' = chunkSlotPinned
       /\ chunkCommittedSlab' = stagedVal
       /\ slabInFlight' = [slabInFlight EXCEPT ![stagedVal] = TRUE]
  /\ stagedOp' = "none"
  /\ stagedVal' = 0
  /\ needsConsumerAdvance' = IF activeLocks > 0 THEN TRUE ELSE needsConsumerAdvance
  /\ UNCHANGED <<refVal, backendVal, drEnabled, drActive, drActiveSlab, slabVal,
                 slabLastSeq, mirrorValid, mirrorVal, lockKind, nestedWritten,
                 activeLocks, ringWrite, ringConsumed, stagedSlot, prodSeq,
                 compSeq, opsLeft, staleSeedFault, overwriteInFlightFault,
                 slabReuseFault>>

\* Submit open chunk and retire GPU work; only advances ringConsumed when
\* activeLocks = 0 and no uncommitted stagedOp remains.
FlushChunkAndGpuComplete ==
  /\ chunkHasInStreamCommit
  /\ stagedOp = "none"
  /\ prodSeq' = prodSeq + 1
  /\ compSeq' = prodSeq + 1
  /\ backendVal' = chunkCommittedVal
  /\ chunkHasInStreamCommit' = FALSE
  /\ chunkSlotPinned' = -1
  /\ chunkCommittedSlab' = 0
  /\ slabInFlight' = [sl \in Slabs |-> FALSE]
  /\ IF activeLocks = 0 THEN
       /\ ringConsumed' = ringWrite
       /\ needsConsumerAdvance' = FALSE
     ELSE
       /\ needsConsumerAdvance' = TRUE
       /\ UNCHANGED ringConsumed
  /\ UNCHANGED <<refVal, drEnabled, drActive, drActiveSlab, slabVal,
                 slabLastSeq, mirrorValid, mirrorVal, lockKind, nestedWritten,
                 activeLocks, ringWrite, stagedOp, stagedVal, stagedSlot,
                 chunkCommittedVal, opsLeft, staleSeedFault,
                 overwriteInFlightFault, slabReuseFault>>

\* FlushStagedBufferUploadsIfPendingForChild sends empty consumer advance once
\* activeLocks drops to 0.
ReclaimPendingAdvance ==
  /\ lockKind = "none"
  /\ activeLocks = 0
  /\ stagedOp = "none"
  /\ ~chunkHasInStreamCommit
  /\ needsConsumerAdvance
  /\ ringConsumed' = ringWrite
  /\ needsConsumerAdvance' = FALSE
  /\ UNCHANGED <<refVal, backendVal, drEnabled, drActive, drActiveSlab, slabVal,
                 slabLastSeq, slabInFlight, mirrorValid, mirrorVal, lockKind,
                 nestedWritten, activeLocks, ringWrite, stagedOp, stagedVal,
                 stagedSlot, chunkHasInStreamCommit, chunkCommittedVal,
                 chunkSlotPinned, chunkCommittedSlab, prodSeq, compSeq, opsLeft,
                 staleSeedFault, overwriteInFlightFault, slabReuseFault>>

\* Does NOT require ringConsumed = ringWrite so AllowDropOomNeedsAdvance yields
\* a temporal liveness violation rather than deadlock.
TerminalIdle ==
  /\ opsLeft = 0
  /\ lockKind = "none"
  /\ activeLocks = 0
  /\ stagedOp = "none"
  /\ ~chunkHasInStreamCommit
  /\ ~needsConsumerAdvance
  /\ UNCHANGED vars

Next ==
  \/ \E v \in Vals : LockDirectRingSyncWrite(v)
  \/ \E noow \in BOOLEAN : EnterDynamicMirrorLock(noow)
  \/ \E v \in Vals : NestedWriteWhileLocked(v)
  \/ \E v \in Vals : UnlockDynamicMirrorCoalesce(v)
  \/ \E v \in Vals : UnlockDynamicMirrorAlloc(v)
  \/ \E v \in Vals : UnlockDynamicMirrorOom(v)
  \/ \E v \in Vals : UnlockDynamicMirrorSyncFallback(v)
  \/ LockStagedAcquire
  \/ \E v \in Vals : UnlockStagedCommit(v)
  \/ AbortStaged
  \/ EmitDrawToChunk
  \/ FlushChunkAndGpuComplete
  \/ ReclaimPendingAdvance
  \/ TerminalIdle

Spec == Init /\ [][Next]_vars

SpecProgress ==
  /\ Init
  /\ [][Next]_vars
  /\ WF_vars(\E v \in Vals :
       UnlockDynamicMirrorCoalesce(v) \/
       UnlockDynamicMirrorAlloc(v) \/
       UnlockDynamicMirrorSyncFallback(v))
  /\ WF_vars(\E v \in Vals : UnlockStagedCommit(v))
  /\ WF_vars(EmitDrawToChunk)
  /\ WF_vars(FlushChunkAndGpuComplete)
  /\ WF_vars(ReclaimPendingAdvance)

NoStaleMirrorSeed == ~staleSeedFault

NoInFlightRingOverwrite == ~overwriteInFlightFault

NoInFlightSlabReuse == ~slabReuseFault

MirrorCoherentWithRef ==
  (mirrorValid /\ lockKind = "none") => (mirrorVal = refVal)

ActiveSlabCoherentWithRef ==
  (drActive /\ lockKind = "none") => (slabVal[drActiveSlab] = refVal)

RingCursorBounds ==
  ringConsumed <= ringWrite /\ ringWrite - ringConsumed <= RingCap

EventuallyRingSpaceReclaimed ==
  (ringWrite > ringConsumed) ~> (ringConsumed = ringWrite)

====
