---- MODULE PeNonVolatilePlaneBoundary ----
EXTENDS Naturals

\* Bounded temporal safety & liveness model for F-REC-1.7:
\* Unified Non-Volatile Fast Plane (Plane 1, .textnv, effect <= RingPayload)
\* vs. Volatile Sync/Commit Plane (Plane 2, .text, SyncWrite | HostEscape)
\* across BufferLock, SemanticAppend, DrawUP, and StateBlockApply.
\*
\* Negative controls inject:
\*   1. InjectAtomicInTextNv: executes an atomic/fence instruction inside .textnv.
\*   2. InjectPublishWithoutRelease: advances publishedVersion inside .textnv
\*      before Plane 2 executes its release fence / commit.
\*   3. InjectFallbackMutation: mutates localVersion/lockCount/ownerRecords
\*      while returning NeedsFallback.
\*   4. InjectInflightSlabReuse: rotates DirectRing to a slab whose lastUseSeq
\*      exceeds gpuCompletedSeq.

CONSTANTS
  InjectAtomicInTextNv,
  InjectPublishWithoutRelease,
  InjectFallbackMutation,
  InjectInflightSlabReuse,
  MaxVersion,
  MaxSeq

Domains == {"BufferLock", "SemanticAppend", "DrawUP", "StateBlockApply"}

Pcs == {
  "idle",
  "nv_staging",
  "needs_commit",
  "needs_fallback",
  "committed",
  "rolled_back"
}

VARIABLES
  pc,
  domain,
  inTextNv,
  atomicInTextNv,
  localVersion,
  publishedVersion,
  savedVersion,
  pendingRelease,
  tornPublication,
  fallbackMutated,
  slabLastUseSeq,
  gpuCompletedSeq,
  inflightSlabReused

vars == <<
  pc,
  domain,
  inTextNv,
  atomicInTextNv,
  localVersion,
  publishedVersion,
  savedVersion,
  pendingRelease,
  tornPublication,
  fallbackMutated,
  slabLastUseSeq,
  gpuCompletedSeq,
  inflightSlabReused
>>

TypeOK ==
  /\ pc \in Pcs
  /\ domain \in Domains
  /\ inTextNv \in BOOLEAN
  /\ atomicInTextNv \in BOOLEAN
  /\ localVersion \in 0..MaxVersion
  /\ publishedVersion \in 0..MaxVersion
  /\ savedVersion \in 0..MaxVersion
  /\ pendingRelease \in BOOLEAN
  /\ tornPublication \in BOOLEAN
  /\ fallbackMutated \in BOOLEAN
  /\ slabLastUseSeq \in 0..MaxSeq
  /\ gpuCompletedSeq \in 0..MaxSeq
  /\ inflightSlabReused \in BOOLEAN

Init ==
  /\ pc = "idle"
  /\ domain = "BufferLock"
  /\ inTextNv = FALSE
  /\ atomicInTextNv = FALSE
  /\ localVersion = 0
  /\ publishedVersion = 0
  /\ savedVersion = 0
  /\ pendingRelease = FALSE
  /\ tornPublication = FALSE
  /\ fallbackMutated = FALSE
  /\ slabLastUseSeq = 1
  /\ gpuCompletedSeq = 0
  /\ inflightSlabReused = FALSE

\* Plane 1 (.textnv) entry for any of the 4 PE hot domains.
EnterNvStage(d) ==
  /\ pc = "idle"
  /\ localVersion < MaxVersion
  /\ pc' = "nv_staging"
  /\ domain' = d
  /\ inTextNv' = TRUE
  /\ savedVersion' = localVersion
  /\ UNCHANGED <<
       atomicInTextNv, localVersion, publishedVersion, pendingRelease,
       tornPublication, fallbackMutated, slabLastUseSeq, gpuCompletedSeq,
       inflightSlabReused
     >>

\* Negative control 1: atomic/fence fault inside .textnv.
AtomicFaultInTextNv ==
  /\ InjectAtomicInTextNv
  /\ inTextNv
  /\ atomicInTextNv' = TRUE
  /\ UNCHANGED <<
       pc, domain, inTextNv, localVersion, publishedVersion, savedVersion,
       pendingRelease, tornPublication, fallbackMutated, slabLastUseSeq,
       gpuCompletedSeq, inflightSlabReused
     >>

\* Plane 1 verdict: CommittedLocal (no Plane 2 release/publish required).
NvCommitLocal ==
  /\ pc = "nv_staging"
  /\ localVersion < MaxVersion
  /\ pc' = "committed"
  /\ inTextNv' = FALSE
  /\ localVersion' = localVersion + 1
  /\ pendingRelease' = FALSE
  /\ UNCHANGED <<
       domain, atomicInTextNv, publishedVersion, savedVersion,
       tornPublication, fallbackMutated, slabLastUseSeq, gpuCompletedSeq,
       inflightSlabReused
     >>

\* Plane 1 verdict: NeedsCommit (hands off release/publish/slab-switch to Plane 2).
NvNeedsCommit ==
  /\ pc = "nv_staging"
  /\ localVersion < MaxVersion
  /\ (domain /= "BufferLock" \/ slabLastUseSeq <= gpuCompletedSeq \/ InjectInflightSlabReuse)
  /\ pc' = "needs_commit"
  /\ inTextNv' = FALSE
  /\ localVersion' = localVersion + 1
  /\ IF domain = "BufferLock" /\ slabLastUseSeq > gpuCompletedSeq THEN
       inflightSlabReused' = TRUE
     ELSE
       UNCHANGED inflightSlabReused
  /\ IF InjectPublishWithoutRelease THEN
       /\ publishedVersion' = localVersion + 1
       /\ pendingRelease' = TRUE
       /\ tornPublication' = TRUE
     ELSE
       /\ UNCHANGED publishedVersion
       /\ pendingRelease' = TRUE
       /\ UNCHANGED tornPublication
  /\ UNCHANGED <<
       domain, atomicInTextNv, savedVersion, fallbackMutated,
       slabLastUseSeq, gpuCompletedSeq
     >>

\* Plane 1 verdict: NeedsFallback (must preserve visible state without mutation).
NvNeedsFallback ==
  /\ pc = "nv_staging"
  /\ pc' = "needs_fallback"
  /\ inTextNv' = FALSE
  /\ IF InjectFallbackMutation /\ localVersion < MaxVersion THEN
       /\ localVersion' = localVersion + 1
       /\ fallbackMutated' = TRUE
     ELSE
       /\ UNCHANGED <<localVersion, fallbackMutated>>
  /\ UNCHANGED <<
       domain, atomicInTextNv, publishedVersion, savedVersion,
       pendingRelease, tornPublication, slabLastUseSeq, gpuCompletedSeq,
       inflightSlabReused
     >>

\* Plane 2 (.text): Release fence + publish / slab-switch commit succeeds.
SyncCommitSuccess ==
  /\ pc = "needs_commit"
  /\ pc' = "committed"
  /\ publishedVersion' = localVersion
  /\ pendingRelease' = FALSE
  /\ IF domain = "BufferLock" /\ slabLastUseSeq < MaxSeq THEN
       slabLastUseSeq' = slabLastUseSeq + 1
     ELSE
       UNCHANGED slabLastUseSeq
  /\ UNCHANGED <<
       domain, inTextNv, atomicInTextNv, localVersion, savedVersion,
       tornPublication, fallbackMutated, gpuCompletedSeq, inflightSlabReused
     >>

\* Plane 2 (.text): Commit fails or hits CapacityPre -> atomic rollback to savedVersion.
SyncCommitRollback ==
  /\ pc = "needs_commit"
  /\ pc' = "rolled_back"
  /\ localVersion' = savedVersion
  /\ pendingRelease' = FALSE
  /\ UNCHANGED <<
       domain, inTextNv, atomicInTextNv, publishedVersion, savedVersion,
       tornPublication, fallbackMutated, slabLastUseSeq, gpuCompletedSeq,
       inflightSlabReused
     >>

\* Plane 2 (.text): Cold fallback finishes cleanly without partial Plane 1 mutation.
SyncFallbackComplete ==
  /\ pc = "needs_fallback"
  /\ pc' = "idle"
  /\ UNCHANGED <<
       domain, inTextNv, atomicInTextNv, localVersion, publishedVersion,
       savedVersion, pendingRelease, tornPublication, fallbackMutated,
       slabLastUseSeq, gpuCompletedSeq, inflightSlabReused
     >>

\* Return from committed / rolled_back to idle.
FinishOp ==
  /\ pc \in {"committed", "rolled_back"}
  /\ pc' = "idle"
  /\ UNCHANGED <<
       domain, inTextNv, atomicInTextNv, localVersion, publishedVersion,
       savedVersion, pendingRelease, tornPublication, fallbackMutated,
       slabLastUseSeq, gpuCompletedSeq, inflightSlabReused
     >>

\* GPU completion advances waterline, retiring older slabs.
GpuAdvance ==
  /\ gpuCompletedSeq < slabLastUseSeq
  /\ gpuCompletedSeq' = gpuCompletedSeq + 1
  /\ UNCHANGED <<
       pc, domain, inTextNv, atomicInTextNv, localVersion, publishedVersion,
       savedVersion, pendingRelease, tornPublication, fallbackMutated,
       slabLastUseSeq, inflightSlabReused
     >>

\* Bounded terminal stuttering once MaxVersion and GPU retirement complete.
Done ==
  /\ pc = "idle"
  /\ localVersion = MaxVersion
  /\ gpuCompletedSeq = slabLastUseSeq
  /\ UNCHANGED vars

Next ==
  \/ \E d \in Domains : EnterNvStage(d)
  \/ AtomicFaultInTextNv
  \/ NvCommitLocal
  \/ NvNeedsCommit
  \/ NvNeedsFallback
  \/ SyncCommitSuccess
  \/ SyncCommitRollback
  \/ SyncFallbackComplete
  \/ FinishOp
  \/ GpuAdvance
  \/ Done

Spec == Init /\ [][Next]_vars

FairSpec ==
  Spec
  /\ WF_vars(NvCommitLocal)
  /\ WF_vars(NvNeedsCommit)
  /\ WF_vars(NvNeedsFallback)
  /\ WF_vars(SyncCommitSuccess)
  /\ WF_vars(SyncCommitRollback)
  /\ WF_vars(SyncFallbackComplete)
  /\ WF_vars(FinishOp)
  /\ WF_vars(GpuAdvance)

\* --- Safety Invariants ---

NoAtomicOrFenceInTextNv ==
  ~atomicInTextNv

NoTornPublication ==
  /\ ~tornPublication
  /\ (pendingRelease => publishedVersion <= savedVersion)
  /\ publishedVersion <= localVersion

FallbackNoPartialMutation ==
  /\ ~fallbackMutated
  /\ (pc = "needs_fallback" => localVersion = savedVersion)

SlabNotReusedBeforeGpuComplete ==
  ~inflightSlabReused

\* --- Liveness Property ---

AllOpsEventuallySettle ==
  (pc /= "idle") ~> (pc = "idle")

====
