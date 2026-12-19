---- MODULE UmaSliceOverrideAndRingFlush ----
EXTENDS Naturals, TLC

\* Formal safety model for Stage 1A zero-copy UMA buffer slice overrides and
\* shared upload ring flush / waterline reclamation:
\*  1) `DISCARD` vs `NOOVERWRITE` (`src/d3d9/d3d9_pe_buffer.cpp`,
\*     `src/dxmt9/metal/dxmt9_direct_metal_draw.mm`): `DISCARD` advances the buffer
\*     epoch and clears any stale `NOOVERWRITE` range override; `NOOVERWRITE`
\*     never corrupts an earlier `DISCARD` epoch's in-flight GPU slice.
\*  2) Shared upload ring batching (`src/d3d9/provider/device_c_direct_wire_ingress.cpp`):
\*     filling the upload ring forces a PE chunk flush before writing new bytes
\*     so unconsumed upload bytes are never overwritten on ring wrap.
\*  3) GPU completion waterline (`src/dxmt9/metal/dxmt9_command_queue.mm`): zero-copy
\*     UMA buffer & texture upload slices are reclaimed only after
\*     `completedSeq >= sliceLastSeq`.

CONSTANTS
  EnforceDiscardClearsNoOverwrite,
  EnforceUploadBatchFlushOnFull,
  EnforceGpuWaterlineBeforeRingReuse

ASSUME EnforceDiscardClearsNoOverwrite \in BOOLEAN
ASSUME EnforceUploadBatchFlushOnFull \in BOOLEAN
ASSUME EnforceGpuWaterlineBeforeRingReuse \in BOOLEAN

MaxStep == 7
RingCap == 2

VARIABLES
  \* Dynamic buffer epoch & NOOVERWRITE slice override tracking
  bufferEpoch,
  sliceOverrideActive,
  sliceOverrideEpoch,
  \* Upload ring occupancy & flush tracking
  ringUsed,
  ringUnconsumed,
  \* GPU waterline for zero-copy UMA slice reclamation
  submittedSeq,
  completedSeq,
  umaSlicePinnedSeq,
  stepCount,
  staleSliceOverrideFault,
  ringWrapOverwriteFault,
  prematureUmaReclaimFault

vars == <<
  bufferEpoch, sliceOverrideActive, sliceOverrideEpoch,
  ringUsed, ringUnconsumed,
  submittedSeq, completedSeq, umaSlicePinnedSeq,
  stepCount,
  staleSliceOverrideFault, ringWrapOverwriteFault, prematureUmaReclaimFault
>>

Init ==
  /\ bufferEpoch = 1
  /\ sliceOverrideActive = FALSE
  /\ sliceOverrideEpoch = 1
  /\ ringUsed = 0
  /\ ringUnconsumed = 0
  /\ submittedSeq = 0
  /\ completedSeq = 0
  /\ umaSlicePinnedSeq = 0
  /\ stepCount = 0
  /\ staleSliceOverrideFault = FALSE
  /\ ringWrapOverwriteFault = FALSE
  /\ prematureUmaReclaimFault = FALSE

TypeOK ==
  /\ bufferEpoch \in 1..(MaxStep + 1)
  /\ sliceOverrideActive \in BOOLEAN
  /\ sliceOverrideEpoch \in 1..(MaxStep + 1)
  /\ ringUsed \in 0..RingCap
  /\ ringUnconsumed \in 0..RingCap
  /\ submittedSeq \in 0..MaxStep
  /\ completedSeq \in 0..MaxStep
  /\ umaSlicePinnedSeq \in 0..MaxStep
  /\ stepCount \in 0..MaxStep
  /\ staleSliceOverrideFault \in BOOLEAN
  /\ ringWrapOverwriteFault \in BOOLEAN
  /\ prematureUmaReclaimFault \in BOOLEAN

\* App issues NOOVERWRITE range write into the current buffer epoch.
LockNoOverwrite ==
  /\ stepCount < MaxStep
  /\ sliceOverrideActive' = TRUE
  /\ sliceOverrideEpoch' = bufferEpoch
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<bufferEpoch, ringUsed, ringUnconsumed,
                 submittedSeq, completedSeq, umaSlicePinnedSeq,
                 staleSliceOverrideFault, ringWrapOverwriteFault, prematureUmaReclaimFault>>

\* App issues DISCARD rename: advances bufferEpoch and invalidates stale NOOVERWRITE override.
LockDiscard ==
  /\ stepCount < MaxStep
  /\ bufferEpoch' = bufferEpoch + 1
  /\ sliceOverrideActive' = IF EnforceDiscardClearsNoOverwrite THEN FALSE ELSE sliceOverrideActive
  /\ sliceOverrideEpoch' = sliceOverrideEpoch
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<ringUsed, ringUnconsumed,
                 submittedSeq, completedSeq, umaSlicePinnedSeq,
                 staleSliceOverrideFault, ringWrapOverwriteFault, prematureUmaReclaimFault>>

\* Draw resolves buffer binding: using an override from an older epoch is a fault.
DrawResolveSlice ==
  /\ stepCount < MaxStep
  /\ LET badOverride == sliceOverrideActive /\ (sliceOverrideEpoch < bufferEpoch)
     IN
     /\ staleSliceOverrideFault' = (staleSliceOverrideFault \/ badOverride)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<bufferEpoch, sliceOverrideActive, sliceOverrideEpoch,
                    ringUsed, ringUnconsumed,
                    submittedSeq, completedSeq, umaSlicePinnedSeq,
                    ringWrapOverwriteFault, prematureUmaReclaimFault>>

\* PE allocates a slice in the shared upload ring (buffer or Surface/Cube UMA upload).
PeAllocUploadRing ==
  /\ stepCount < MaxStep
  /\ IF ringUsed < RingCap
     THEN /\ ringUsed' = ringUsed + 1
          /\ ringUnconsumed' = ringUnconsumed + 1
          /\ ringWrapOverwriteFault' = ringWrapOverwriteFault
     ELSE IF EnforceUploadBatchFlushOnFull
          THEN \* Flush pending chunk to Unix so consumer drains ring before wrap.
               /\ ringUsed' = 1
               /\ ringUnconsumed' = 1
               /\ ringWrapOverwriteFault' = ringWrapOverwriteFault
          ELSE \* Buggy: wraps without flushing unconsumed entries!
               /\ ringUsed' = 1
               /\ ringUnconsumed' = ringUnconsumed
               /\ ringWrapOverwriteFault' = (ringWrapOverwriteFault \/ (ringUnconsumed > 0))
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<bufferEpoch, sliceOverrideActive, sliceOverrideEpoch,
                 submittedSeq, completedSeq, umaSlicePinnedSeq,
                 staleSliceOverrideFault, prematureUmaReclaimFault>>

\* Unix ingests pending upload batch and pins the UMA slice onto a submitted GPU CB.
UnixSubmitUmaSlice ==
  /\ stepCount < MaxStep
  /\ ringUnconsumed > 0
  /\ ringUnconsumed' = 0
  /\ ringUsed' = 0
  /\ submittedSeq' = submittedSeq + 1
  /\ umaSlicePinnedSeq' = submittedSeq + 1
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<bufferEpoch, sliceOverrideActive, sliceOverrideEpoch,
                 completedSeq,
                 staleSliceOverrideFault, ringWrapOverwriteFault, prematureUmaReclaimFault>>

\* GPU completes one submitted command buffer.
GpuCompleteSeq ==
  /\ stepCount < MaxStep
  /\ completedSeq < submittedSeq
  /\ completedSeq' = completedSeq + 1
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<bufferEpoch, sliceOverrideActive, sliceOverrideEpoch,
                 ringUsed, ringUnconsumed, submittedSeq, umaSlicePinnedSeq,
                 staleSliceOverrideFault, ringWrapOverwriteFault, prematureUmaReclaimFault>>

\* Ring allocator attempts to reclaim the pinned UMA slice.
ReclaimUmaSlice ==
  /\ stepCount < MaxStep
  /\ umaSlicePinnedSeq > 0
  /\ IF EnforceGpuWaterlineBeforeRingReuse
     THEN /\ completedSeq >= umaSlicePinnedSeq
          /\ umaSlicePinnedSeq' = 0
          /\ prematureUmaReclaimFault' = prematureUmaReclaimFault
     ELSE /\ umaSlicePinnedSeq' = 0
          /\ prematureUmaReclaimFault' = (prematureUmaReclaimFault \/ (completedSeq < umaSlicePinnedSeq))
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<bufferEpoch, sliceOverrideActive, sliceOverrideEpoch,
                 ringUsed, ringUnconsumed, submittedSeq, completedSeq,
                 staleSliceOverrideFault, ringWrapOverwriteFault>>

Done ==
  /\ stepCount = MaxStep
  /\ UNCHANGED vars

Next ==
  \/ LockNoOverwrite
  \/ LockDiscard
  \/ DrawResolveSlice
  \/ PeAllocUploadRing
  \/ UnixSubmitUmaSlice
  \/ GpuCompleteSeq
  \/ ReclaimUmaSlice
  \/ Done

Spec == Init /\ [][Next]_vars

NoStaleSliceOverrideFault == ~staleSliceOverrideFault
NoRingWrapOverwriteFault == ~ringWrapOverwriteFault
NoPrematureUmaReclaimFault == ~prematureUmaReclaimFault

====
