---- MODULE DirectDynamicSlabRingAndConstBuckets ----
EXTENDS Naturals, TLC

\* Formal safety model for Phase 1A & 1C memory-lifetime invariants:
\*  1) Cross-chunk direct-mapped size-scaled (4/8/16-slab) dynamic VB/IB ring
\*     (`include/dxmt9/device_c.h`, `src/dxmt9/resources/dxmt9_resource_pool.mm`,
\*      `src/d3d9/pe/d3d9_pe_device_child_buffer.cpp`):
\*     PE may reuse slab `s` on `DISCARD` only when `slabSeq[s] <= completedProducerSeq`.
\*  2) Fallback `rotateBufferBacking` (`src/dxmt9/resources/dxmt9_resource_pool.mm`):
\*     must treat PE-owned slabs `0..directRingSlabCount-1` as replay-resident
\*     so fallback DISCARD rotation never overwrites an active PE direct slab.
\*  3) Disjoint `constRing_` reuse bucket pinning
\*     (`src/dxmt9/metal/dxmt9_direct_metal_backend_internal.hpp`,
\*      `src/dxmt9/metal/dxmt9_direct_metal_draw.mm`):
\*     per-CB bump allocation must never overlap any pinned reused bucket span.

CONSTANTS
  EnforceCompletedProducerWaterline,
  EnforcePeOwnedSlabPreservation,
  EnforceDisjointConstBucketPin

ASSUME EnforceCompletedProducerWaterline \in BOOLEAN
ASSUME EnforcePeOwnedSlabPreservation \in BOOLEAN
ASSUME EnforceDisjointConstBucketPin \in BOOLEAN

MaxStep == 6

VARIABLES
  slabLastSeq,
  completedProducerSeq,
  fallbackTargetIsPeSlab,
  bucketPinned,
  stepCount,
  prematureSlabReuseFault,
  peSlabClobberFault,
  constBucketOverlapFault

vars == <<
  slabLastSeq, completedProducerSeq, fallbackTargetIsPeSlab, bucketPinned,
  stepCount,
  prematureSlabReuseFault, peSlabClobberFault, constBucketOverlapFault
>>

Init ==
  /\ slabLastSeq \in 1..3
  /\ completedProducerSeq \in 0..3
  /\ fallbackTargetIsPeSlab \in BOOLEAN
  /\ bucketPinned \in BOOLEAN
  /\ stepCount = 0
  /\ prematureSlabReuseFault = FALSE
  /\ peSlabClobberFault = FALSE
  /\ constBucketOverlapFault = FALSE

TypeOK ==
  /\ slabLastSeq \in 1..3
  /\ completedProducerSeq \in 0..3
  /\ fallbackTargetIsPeSlab \in BOOLEAN
  /\ bucketPinned \in BOOLEAN
  /\ stepCount \in 0..MaxStep
  /\ prematureSlabReuseFault \in BOOLEAN
  /\ peSlabClobberFault \in BOOLEAN
  /\ constBucketOverlapFault \in BOOLEAN

AttemptDirectSlabDiscardReuse ==
  /\ stepCount < MaxStep
  /\ LET retired == (slabLastSeq <= completedProducerSeq)
         allow == IF EnforceCompletedProducerWaterline THEN retired ELSE TRUE
         bad == allow /\ ~retired
     IN
     /\ prematureSlabReuseFault' = (prematureSlabReuseFault \/ bad)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<slabLastSeq, completedProducerSeq, fallbackTargetIsPeSlab, bucketPinned,
                    peSlabClobberFault, constBucketOverlapFault>>

AttemptFallbackRotateBufferBacking ==
  /\ stepCount < MaxStep
  /\ LET safe == ~fallbackTargetIsPeSlab
         allow == IF EnforcePeOwnedSlabPreservation THEN safe ELSE TRUE
         bad == allow /\ fallbackTargetIsPeSlab
     IN
     /\ peSlabClobberFault' = (peSlabClobberFault \/ bad)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<slabLastSeq, completedProducerSeq, fallbackTargetIsPeSlab, bucketPinned,
                    prematureSlabReuseFault, constBucketOverlapFault>>

AttemptConstRingAllocInBucket ==
  /\ stepCount < MaxStep
  /\ LET safe == ~bucketPinned
         allow == IF EnforceDisjointConstBucketPin THEN safe ELSE TRUE
         bad == allow /\ bucketPinned
     IN
     /\ constBucketOverlapFault' = (constBucketOverlapFault \/ bad)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<slabLastSeq, completedProducerSeq, fallbackTargetIsPeSlab, bucketPinned,
                    prematureSlabReuseFault, peSlabClobberFault>>

Done ==
  /\ stepCount >= MaxStep
  /\ UNCHANGED vars

Next ==
  \/ AttemptDirectSlabDiscardReuse
  \/ AttemptFallbackRotateBufferBacking
  \/ AttemptConstRingAllocInBucket
  \/ Done

Spec == Init /\ [][Next]_vars

NoPrematureSlabReuse == ~prematureSlabReuseFault
NoPeSlabClobber == ~peSlabClobberFault
NoConstBucketOverlap == ~constBucketOverlapFault

====
