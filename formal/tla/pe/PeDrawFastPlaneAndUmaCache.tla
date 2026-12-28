---- MODULE PeDrawFastPlaneAndUmaCache ----
EXTENDS Naturals

\* Bounded temporal safety & liveness model for F-REC-1.9:
\* Non-Volatile In-Chunk Draw Plane (`tryAppendDrawInChunkFastNv`) &
\* Cached UMA Sub-Allocator (`UmaConstRingAllocator::tryAllocateFastCachedNv`).
\*
\* Regular in-chunk draws that fit cached UMA headroom complete directly inside
\* Plane 1 (.textnv, zero atomics) as CommittedLocal. Staged sharedUp draws
\* return NeedsCommit so Plane 2 (.text) performs __ATOMIC_RELEASE publication.
\* Empty-chunk slot attach, capacity flush, and UMA cursor misses fall back
\* cleanly to Plane 2 with UMA cursor rollback.
\*
\* Negative controls inject:
\*   1. InjectCachedAheadOfGpu: refreshes cachedCompleted past gpuCompleted.
\*   2. InjectSkipRollback: omits writeCursor rollback on Plane 1 admit failure.
\*   3. InjectAtomicInTextNv: executes an atomic/sync op inside .textnv.
\*   4. InjectPublishUpInTextNv: advances publishedCursor inside .textnv.

CONSTANTS
  Capacity,
  MaxCursor,
  MaxChunkRecs,
  InjectCachedAheadOfGpu,
  InjectSkipRollback,
  InjectAtomicInTextNv,
  InjectPublishUpInTextNv

Pcs == {
  "idle",
  "nv_staged",
  "nv_uma_miss",
  "needs_up_commit",
  "plane2_fallback"
}

VARIABLES
  pc,
  isUp,
  chunkRecords,
  writeCursor,
  savedUmaCursor,
  cachedCompleted,
  gpuCompleted,
  admittedCursor,
  publishedCursor,
  inTextNv,
  atomicInTextNv,
  overwroteLiveGpuBytes,
  fallbackLeakedCursor

vars == <<
  pc,
  isUp,
  chunkRecords,
  writeCursor,
  savedUmaCursor,
  cachedCompleted,
  gpuCompleted,
  admittedCursor,
  publishedCursor,
  inTextNv,
  atomicInTextNv,
  overwroteLiveGpuBytes,
  fallbackLeakedCursor
>>

TypeOK ==
  /\ pc \in Pcs
  /\ isUp \in BOOLEAN
  /\ chunkRecords \in 0..MaxChunkRecs
  /\ writeCursor \in 0..MaxCursor
  /\ savedUmaCursor \in 0..MaxCursor
  /\ cachedCompleted \in 0..MaxCursor
  /\ gpuCompleted \in 0..MaxCursor
  /\ admittedCursor \in 0..MaxCursor
  /\ publishedCursor \in 0..MaxCursor
  /\ inTextNv \in BOOLEAN
  /\ atomicInTextNv \in BOOLEAN
  /\ overwroteLiveGpuBytes \in BOOLEAN
  /\ fallbackLeakedCursor \in BOOLEAN

Init ==
  /\ pc = "idle"
  /\ isUp = FALSE
  /\ chunkRecords = 0
  /\ writeCursor = 0
  /\ savedUmaCursor = 0
  /\ cachedCompleted = 0
  /\ gpuCompleted = 0
  /\ admittedCursor = 0
  /\ publishedCursor = 0
  /\ inTextNv = FALSE
  /\ atomicInTextNv = FALSE
  /\ overwroteLiveGpuBytes = FALSE
  /\ fallbackLeakedCursor = FALSE

\* Plane 1 (.textnv): enter steady-state in-chunk draw using cachedCompleted.
EnterDrawPlane1Nv(upFlag) ==
  /\ pc = "idle"
  /\ chunkRecords > 0
  /\ chunkRecords < MaxChunkRecs
  /\ writeCursor < MaxCursor
  /\ isUp' = upFlag
  /\ savedUmaCursor' = writeCursor
  /\ inTextNv' = TRUE
  /\ IF writeCursor + 1 <= cachedCompleted + Capacity THEN
       /\ writeCursor' = writeCursor + 1
       /\ overwroteLiveGpuBytes' =
            (overwroteLiveGpuBytes \/ writeCursor + 1 > gpuCompleted + Capacity)
       /\ pc' = "nv_staged"
     ELSE
       /\ UNCHANGED <<writeCursor, overwroteLiveGpuBytes>>
       /\ pc' = "nv_uma_miss"
  /\ UNCHANGED <<chunkRecords, cachedCompleted, gpuCompleted, admittedCursor,
                 publishedCursor, atomicInTextNv, fallbackLeakedCursor>>

\* Plane 1 (.textnv): regular in-chunk draw completes locally (zero .text call).
Plane1AdmitRegularLocal ==
  /\ pc = "nv_staged"
  /\ ~isUp
  /\ chunkRecords < MaxChunkRecs
  /\ admittedCursor' = writeCursor
  /\ chunkRecords' = chunkRecords + 1
  /\ pc' = "idle"
  /\ inTextNv' = FALSE
  /\ UNCHANGED <<isUp, writeCursor, savedUmaCursor, cachedCompleted,
                 gpuCompleted, publishedCursor, atomicInTextNv,
                 overwroteLiveGpuBytes, fallbackLeakedCursor>>

\* Plane 1 (.textnv): UP draw hands off NeedsCommit to Plane 2 for release publish.
Plane1AdmitUpNeedsCommit ==
  /\ pc = "nv_staged"
  /\ isUp
  /\ chunkRecords < MaxChunkRecs
  /\ IF InjectPublishUpInTextNv THEN
       /\ publishedCursor' = writeCursor
       /\ UNCHANGED admittedCursor
     ELSE
       /\ admittedCursor' = writeCursor
       /\ UNCHANGED publishedCursor
  /\ chunkRecords' = chunkRecords + 1
  /\ pc' = "needs_up_commit"
  /\ inTextNv' = FALSE
  /\ UNCHANGED <<isUp, writeCursor, savedUmaCursor, cachedCompleted,
                 gpuCompleted, atomicInTextNv, overwroteLiveGpuBytes,
                 fallbackLeakedCursor>>

\* Plane 1 exit on admission failure / capacity: rollback writeCursor -> savedUmaCursor.
Plane1AdmitFailOrCapFallback ==
  /\ pc = "nv_staged"
  /\ inTextNv' = FALSE
  /\ pc' = "plane2_fallback"
  /\ IF InjectSkipRollback THEN
       /\ fallbackLeakedCursor' = TRUE
       /\ UNCHANGED writeCursor
     ELSE
       /\ writeCursor' = savedUmaCursor
       /\ UNCHANGED fallbackLeakedCursor
  /\ UNCHANGED <<isUp, chunkRecords, savedUmaCursor, cachedCompleted,
                 gpuCompleted, admittedCursor, publishedCursor,
                 atomicInTextNv, overwroteLiveGpuBytes>>

\* Plane 2 (.text): __ATOMIC_RELEASE publication of admitted sharedUp cursor.
Plane2CommitUpRelease ==
  /\ pc = "needs_up_commit"
  /\ publishedCursor' = writeCursor
  /\ pc' = "idle"
  /\ inTextNv' = FALSE
  /\ UNCHANGED <<isUp, chunkRecords, writeCursor, savedUmaCursor,
                 cachedCompleted, gpuCompleted, admittedCursor,
                 atomicInTextNv, overwroteLiveGpuBytes, fallbackLeakedCursor>>

\* Plane 2 (.text): refresh cachedCompleted from gpuCompleted and finish fallback.
Plane2RefreshAndFallback ==
  /\ pc \in {"nv_uma_miss", "plane2_fallback"}
  /\ cachedCompleted' =
       IF InjectCachedAheadOfGpu /\ gpuCompleted < MaxCursor
       THEN gpuCompleted + 1
       ELSE gpuCompleted
  /\ publishedCursor' =
       IF admittedCursor > publishedCursor THEN admittedCursor ELSE publishedCursor
  /\ chunkRecords' = IF chunkRecords >= MaxChunkRecs THEN 0 ELSE chunkRecords
  /\ pc' = "idle"
  /\ inTextNv' = FALSE
  /\ UNCHANGED <<isUp, writeCursor, savedUmaCursor, gpuCompleted,
                 admittedCursor, atomicInTextNv, overwroteLiveGpuBytes,
                 fallbackLeakedCursor>>

\* Plane 2 (.text): open an empty chunk or flush a non-empty chunk.
Plane2ChunkFlushOrOpen ==
  /\ pc = "idle"
  /\ IF chunkRecords = 0 THEN
       /\ chunkRecords' = 1
       /\ UNCHANGED <<cachedCompleted, publishedCursor>>
     ELSE
       /\ chunkRecords' = 0
       /\ publishedCursor' =
            IF admittedCursor > publishedCursor THEN admittedCursor ELSE publishedCursor
       /\ cachedCompleted' =
            IF InjectCachedAheadOfGpu /\ gpuCompleted < MaxCursor
            THEN gpuCompleted + 1
            ELSE gpuCompleted
  /\ UNCHANGED <<pc, isUp, writeCursor, savedUmaCursor, gpuCompleted,
                 admittedCursor, inTextNv, atomicInTextNv,
                 overwroteLiveGpuBytes, fallbackLeakedCursor>>

GpuConsumeAdvance ==
  /\ gpuCompleted < publishedCursor
  /\ gpuCompleted' = gpuCompleted + 1
  /\ UNCHANGED <<pc, isUp, chunkRecords, writeCursor, savedUmaCursor,
                 cachedCompleted, admittedCursor, publishedCursor,
                 inTextNv, atomicInTextNv, overwroteLiveGpuBytes,
                 fallbackLeakedCursor>>

AtomicFaultInTextNv ==
  /\ InjectAtomicInTextNv
  /\ inTextNv
  /\ atomicInTextNv' = TRUE
  /\ UNCHANGED <<pc, isUp, chunkRecords, writeCursor, savedUmaCursor,
                 cachedCompleted, gpuCompleted, admittedCursor,
                 publishedCursor, inTextNv, overwroteLiveGpuBytes,
                 fallbackLeakedCursor>>

DoneStutter ==
  /\ pc = "idle"
  /\ writeCursor = MaxCursor
  /\ gpuCompleted = publishedCursor
  /\ UNCHANGED vars

Next ==
  \/ \E up \in BOOLEAN : EnterDrawPlane1Nv(up)
  \/ Plane1AdmitRegularLocal
  \/ Plane1AdmitUpNeedsCommit
  \/ Plane1AdmitFailOrCapFallback
  \/ Plane2CommitUpRelease
  \/ Plane2RefreshAndFallback
  \/ Plane2ChunkFlushOrOpen
  \/ GpuConsumeAdvance
  \/ AtomicFaultInTextNv
  \/ DoneStutter

Spec == Init /\ [][Next]_vars

FairSpec ==
  Spec
  /\ WF_vars(Plane1AdmitRegularLocal)
  /\ WF_vars(Plane1AdmitUpNeedsCommit)
  /\ WF_vars(Plane2CommitUpRelease)
  /\ WF_vars(Plane2RefreshAndFallback)
  /\ WF_vars(GpuConsumeAdvance)

\* --- Safety Invariants ---

CachedNeverAheadOfGpu ==
  cachedCompleted <= gpuCompleted

NoOverwriteGpuLiveBytes ==
  ~overwroteLiveGpuBytes

NoAtomicInTextNv ==
  ~atomicInTextNv

PublishedImpliesAdmitted ==
  publishedCursor <= admittedCursor

FallbackRestoresCursor ==
  /\ ~fallbackLeakedCursor
  /\ (pc = "plane2_fallback" => writeCursor = savedUmaCursor)

\* --- Liveness Properties ---

EveryDrawSettles ==
  (pc /= "idle") ~> (pc = "idle")

PublishedEventuallyRetired ==
  \A c \in 1..MaxCursor : (publishedCursor >= c) ~> (gpuCompleted >= c)

====
