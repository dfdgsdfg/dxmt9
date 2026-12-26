---- MODULE ArchiveCompactionSafety ----
EXTENDS Naturals, FiniteSets

\* Formal safety model for rolling `.delta.0..3` Metal 4 archive compaction
\* (`src/dxmt9/pipeline/dxmt9_archive_prewarm.mm`,
\*  `src/dxmt9/pipeline/dxmt9_metal_async_compile.mm`,
\*  `src/dxmt9/pipeline/dxmt9_shader_archive.mm`):
\*  1) Atomic temp-file + rename prevents concurrent readers from observing a
\*     half-written or empty base archive.
\*  2) Coverage guard (`shouldCommitCompactedBase`) prevents a short-lived
\*     compacting session from truncating a populated base archive or unlinking
\*     `.delta.0..3` before sufficient pipelines are captured.
\*  3) Once a qualified compaction commits, `.delta.0..3` are reclaimed and the
\*     new base retains the full compacted pipeline set — because Metal 4's
\*     `serializeAsArchiveAndFlushToURL:` drains and overwrites, mid-session
\*     milestone saves MUST be deferred while compaction is active
\*     (`SkipMilestoneDuringCompaction = TRUE`).

CONSTANTS
  UseAtomicTempRename,
  EnforceCoverageGuard,
  SkipMilestoneDuringCompaction,
  UseImmutableLockFile,
  RevalidateUnderExclusive,
  MaxDeltaSlots,
  MinCapturedForCommit,
  MaxCaptured

ASSUME UseAtomicTempRename \in BOOLEAN
ASSUME EnforceCoverageGuard \in BOOLEAN
ASSUME SkipMilestoneDuringCompaction \in BOOLEAN
ASSUME UseImmutableLockFile \in BOOLEAN
ASSUME RevalidateUnderExclusive \in BOOLEAN
ASSUME MaxDeltaSlots \in Nat /\ MaxDeltaSlots >= 1
ASSUME MinCapturedForCommit \in Nat /\ MinCapturedForCommit >= 1
ASSUME MaxCaptured \in Nat /\ MaxCaptured >= MinCapturedForCommit

FullPipelineSet == 1..MaxCaptured

VARIABLES
  baseState,             \* "valid_full" | "writing_inplace" | "truncated"
  deltaCount,            \* 0..MaxDeltaSlots
  compactionActive,      \* BOOLEAN
  capturedCount,         \* 0..3 (total session captures)
  serializerBuffered,    \* 0..3 (not yet drained by milestone save)
  milestoneFlushed,      \* 0..3 (drained into session delta slot)
  baseCommittedCount,    \* 0..3 (pipelines present in promoted compacted base)
  sessionEnded,          \* BOOLEAN
  readerSawCorrupt,      \* BOOLEAN
  baseTruncated,         \* BOOLEAN
  archiveGen,            \* 1 | 2 (peer archive upgrade generation)
  observedOutdated,      \* BOOLEAN (shared-lock check saw outdated archive)
  concurrentMutation,    \* BOOLEAN (flock on renamed/unlinked inode race)
  staleRemediation       \* BOOLEAN (remediated stale generation without revalidate)

vars == <<baseState, deltaCount, compactionActive, capturedCount,
          serializerBuffered, milestoneFlushed, baseCommittedCount,
          sessionEnded, readerSawCorrupt, baseTruncated,
          archiveGen, observedOutdated, concurrentMutation, staleRemediation>>

Init ==
  /\ baseState = "valid_full"
  /\ deltaCount = MaxDeltaSlots
  /\ compactionActive = TRUE
  /\ capturedCount = 0
  /\ serializerBuffered = 0
  /\ milestoneFlushed = 0
  /\ baseCommittedCount = MaxCaptured
  /\ sessionEnded = FALSE
  /\ readerSawCorrupt = FALSE
  /\ baseTruncated = FALSE
  /\ archiveGen = 1
  /\ observedOutdated = FALSE
  /\ concurrentMutation = FALSE
  /\ staleRemediation = FALSE

TypeOK ==
  /\ baseState \in {"valid_full", "writing_inplace", "truncated"}
  /\ deltaCount \in 0..MaxDeltaSlots
  /\ compactionActive \in BOOLEAN
  /\ capturedCount \in 0..MaxCaptured
  /\ serializerBuffered \in 0..MaxCaptured
  /\ milestoneFlushed \in 0..MaxCaptured
  /\ baseCommittedCount \in 0..MaxCaptured
  /\ sessionEnded \in BOOLEAN
  /\ readerSawCorrupt \in BOOLEAN
  /\ baseTruncated \in BOOLEAN
  /\ archiveGen \in {1, 2}
  /\ observedOutdated \in BOOLEAN
  /\ concurrentMutation \in BOOLEAN
  /\ staleRemediation \in BOOLEAN

CapturePipeline ==
  /\ ~sessionEnded
  /\ compactionActive
  /\ capturedCount < MaxCaptured
  /\ capturedCount' = capturedCount + 1
  /\ serializerBuffered' = serializerBuffered + 1
  /\ UNCHANGED <<baseState, deltaCount, compactionActive, milestoneFlushed,
                 baseCommittedCount, sessionEnded, readerSawCorrupt, baseTruncated,
                 archiveGen, observedOutdated, concurrentMutation, staleRemediation>>

\* Mid-session milestone save drains the Metal 4 serializer buffer into a
\* delta slot. Under `SkipMilestoneDuringCompaction = TRUE`, `Archive::notePresent`
\* defers milestone saves while compaction is active so all session pipelines
\* remain buffered for the single atomic compacted-base promotion at shutdown.
MilestoneSave ==
  /\ ~sessionEnded
  /\ compactionActive
  /\ ~SkipMilestoneDuringCompaction
  /\ serializerBuffered > 0
  /\ milestoneFlushed' = milestoneFlushed + serializerBuffered
  /\ serializerBuffered' = 0
  /\ UNCHANGED <<baseState, deltaCount, compactionActive, capturedCount,
                 baseCommittedCount, sessionEnded, readerSawCorrupt, baseTruncated,
                 archiveGen, observedOutdated, concurrentMutation, staleRemediation>>

\* Concurrent reader opens base archive at any time.
ConcurrentReaderLoad ==
  /\ readerSawCorrupt' = (readerSawCorrupt \/ baseState = "writing_inplace")
  /\ UNCHANGED <<baseState, deltaCount, compactionActive, capturedCount,
                 serializerBuffered, milestoneFlushed, baseCommittedCount,
                 sessionEnded, baseTruncated,
                 archiveGen, observedOutdated, concurrentMutation, staleRemediation>>

\* Non-atomic writer starts overwriting base in-place (broken path).
BeginInPlaceBaseWrite ==
  /\ ~sessionEnded
  /\ ~UseAtomicTempRename
  /\ baseState = "valid_full"
  /\ capturedCount >= MinCapturedForCommit
  /\ baseState' = "writing_inplace"
  /\ UNCHANGED <<deltaCount, compactionActive, capturedCount,
                 serializerBuffered, milestoneFlushed, baseCommittedCount,
                 sessionEnded, readerSawCorrupt, baseTruncated,
                 archiveGen, observedOutdated, concurrentMutation, staleRemediation>>

FinishInPlaceBaseWrite ==
  /\ baseState = "writing_inplace"
  /\ baseState' = "valid_full"
  /\ deltaCount' = 0
  /\ compactionActive' = FALSE
  /\ baseCommittedCount' = serializerBuffered
  /\ serializerBuffered' = 0
  /\ milestoneFlushed' = 0
  /\ sessionEnded' = TRUE
  /\ UNCHANGED <<capturedCount, readerSawCorrupt, baseTruncated,
                 archiveGen, observedOutdated, concurrentMutation, staleRemediation>>

\* Shared-lock read observes outdated archive (gen 1) before lock upgrade.
ObserveOutdatedArchive ==
  /\ ~sessionEnded
  /\ ~observedOutdated
  /\ archiveGen = 1
  /\ observedOutdated' = TRUE
  /\ UNCHANGED <<baseState, deltaCount, compactionActive, capturedCount,
                 serializerBuffered, milestoneFlushed, baseCommittedCount,
                 sessionEnded, readerSawCorrupt, baseTruncated,
                 archiveGen, concurrentMutation, staleRemediation>>

\* Peer upgrades archive to gen 2 while another process is between shared read
\* and exclusive lock acquisition.
PeerUpdatesArchive ==
  /\ ~sessionEnded
  /\ archiveGen = 1
  /\ archiveGen' = 2
  /\ UNCHANGED <<baseState, deltaCount, compactionActive, capturedCount,
                 serializerBuffered, milestoneFlushed, baseCommittedCount,
                 sessionEnded, readerSawCorrupt, baseTruncated,
                 observedOutdated, concurrentMutation, staleRemediation>>

\* Exclusive lock upgrade either revalidates archiveGen (safe) or blindly
\* remediates the stale observation (broken path).
RemediateOutdated ==
  /\ ~sessionEnded
  /\ observedOutdated
  /\ observedOutdated' = FALSE
  /\ staleRemediation' = (staleRemediation \/ (archiveGen = 2 /\ ~RevalidateUnderExclusive))
  /\ UNCHANGED <<baseState, deltaCount, compactionActive, capturedCount,
                 serializerBuffered, milestoneFlushed, baseCommittedCount,
                 sessionEnded, readerSawCorrupt, baseTruncated,
                 archiveGen, concurrentMutation>>

\* Peer acquires flock on a renamed/unlinked archive inode rather than the
\* immutable `.lock` sidecar while compaction swaps files.
PeerMutateRenamedInode ==
  /\ ~sessionEnded
  /\ ~UseImmutableLockFile
  /\ ~concurrentMutation
  /\ capturedCount >= MinCapturedForCommit
  /\ concurrentMutation' = TRUE
  /\ UNCHANGED <<baseState, deltaCount, compactionActive, capturedCount,
                 serializerBuffered, milestoneFlushed, baseCommittedCount,
                 sessionEnded, readerSawCorrupt, baseTruncated,
                 archiveGen, observedOutdated, staleRemediation>>

\* Shutdown commit decision (atomic temp-file + rename when UseAtomicTempRename = TRUE).
ShutdownCommit ==
  /\ ~sessionEnded
  /\ baseState = "valid_full"
  /\ IF compactionActive /\ (~EnforceCoverageGuard \/ capturedCount >= MinCapturedForCommit)
     THEN IF UseAtomicTempRename
          THEN LET promoted == serializerBuffered
               IN
               /\ IF capturedCount < MinCapturedForCommit \/ promoted < capturedCount
                  THEN /\ baseState' = "truncated"
                       /\ baseTruncated' = TRUE
                  ELSE /\ baseState' = "valid_full"
                       /\ baseTruncated' = baseTruncated
               /\ baseCommittedCount' = promoted
               /\ serializerBuffered' = 0
               /\ milestoneFlushed' = 0
               /\ deltaCount' = 0
               /\ compactionActive' = FALSE
               /\ sessionEnded' = TRUE
               /\ UNCHANGED <<capturedCount, readerSawCorrupt,
                              archiveGen, observedOutdated, concurrentMutation, staleRemediation>>
          ELSE /\ FALSE \* must go through BeginInPlaceBaseWrite / FinishInPlaceBaseWrite
     ELSE \* Short session falls back to delta write; base and existing deltas remain intact.
          /\ sessionEnded' = TRUE
          /\ compactionActive' = FALSE
          /\ UNCHANGED <<baseState, deltaCount, capturedCount,
                         serializerBuffered, milestoneFlushed, baseCommittedCount,
                         readerSawCorrupt, baseTruncated,
                         archiveGen, observedOutdated, concurrentMutation, staleRemediation>>

Done ==
  /\ sessionEnded
  /\ UNCHANGED vars

Next ==
  \/ CapturePipeline
  \/ MilestoneSave
  \/ ConcurrentReaderLoad
  \/ BeginInPlaceBaseWrite
  \/ FinishInPlaceBaseWrite
  \/ ObserveOutdatedArchive
  \/ PeerUpdatesArchive
  \/ RemediateOutdated
  \/ PeerMutateRenamedInode
  \/ ShutdownCommit
  \/ Done

Spec == Init /\ [][Next]_vars

NoCorruptReaderObservation == ~readerSawCorrupt
NoShortSessionBaseTruncation == ~baseTruncated /\ baseState # "truncated"
CompactedBaseRetainsAllSessionPipelines ==
  (deltaCount = 0) => (baseCommittedCount = capturedCount)
DeltaReclaimedOnlyOnValidCompaction ==
  (deltaCount = 0) => (baseState = "valid_full" /\ capturedCount >= MinCapturedForCommit)
NoConcurrentArchiveMutation == ~concurrentMutation
NoStaleRemediationOverwrite == ~staleRemediation

FairSpec ==
  /\ Spec
  /\ WF_vars(ShutdownCommit)
  /\ WF_vars(FinishInPlaceBaseWrite)

StalledShutdownSpec == Spec

SessionEventuallyCommits ==
  <>sessionEnded

====
