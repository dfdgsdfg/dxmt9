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
\*     new base retains the full compacted pipeline set.

CONSTANTS
  UseAtomicTempRename,
  EnforceCoverageGuard

ASSUME UseAtomicTempRename \in BOOLEAN
ASSUME EnforceCoverageGuard \in BOOLEAN

MaxDeltaSlots == 4
MinCapturedForCommit == 2
FullPipelineSet == {1, 2, 3}

VARIABLES
  baseState,        \* "valid_full" | "writing_inplace" | "truncated"
  deltaCount,       \* 0..MaxDeltaSlots
  compactionActive, \* BOOLEAN
  capturedCount,    \* 0..3
  sessionEnded,     \* BOOLEAN
  readerSawCorrupt, \* BOOLEAN
  baseTruncated     \* BOOLEAN

vars == <<baseState, deltaCount, compactionActive, capturedCount,
          sessionEnded, readerSawCorrupt, baseTruncated>>

Init ==
  /\ baseState = "valid_full"
  /\ deltaCount = MaxDeltaSlots
  /\ compactionActive = TRUE
  /\ capturedCount = 0
  /\ sessionEnded = FALSE
  /\ readerSawCorrupt = FALSE
  /\ baseTruncated = FALSE

TypeOK ==
  /\ baseState \in {"valid_full", "writing_inplace", "truncated"}
  /\ deltaCount \in 0..MaxDeltaSlots
  /\ compactionActive \in BOOLEAN
  /\ capturedCount \in 0..3
  /\ sessionEnded \in BOOLEAN
  /\ readerSawCorrupt \in BOOLEAN
  /\ baseTruncated \in BOOLEAN

CapturePipeline ==
  /\ ~sessionEnded
  /\ compactionActive
  /\ capturedCount < 3
  /\ capturedCount' = capturedCount + 1
  /\ UNCHANGED <<baseState, deltaCount, compactionActive, sessionEnded,
                 readerSawCorrupt, baseTruncated>>

\* Concurrent reader opens base archive at any time.
ConcurrentReaderLoad ==
  /\ readerSawCorrupt' = (readerSawCorrupt \/ baseState = "writing_inplace")
  /\ UNCHANGED <<baseState, deltaCount, compactionActive, capturedCount,
                 sessionEnded, baseTruncated>>

\* Non-atomic writer starts overwriting base in-place (broken path).
BeginInPlaceBaseWrite ==
  /\ ~sessionEnded
  /\ ~UseAtomicTempRename
  /\ baseState = "valid_full"
  /\ capturedCount >= MinCapturedForCommit
  /\ baseState' = "writing_inplace"
  /\ UNCHANGED <<deltaCount, compactionActive, capturedCount,
                 sessionEnded, readerSawCorrupt, baseTruncated>>

FinishInPlaceBaseWrite ==
  /\ baseState = "writing_inplace"
  /\ baseState' = "valid_full"
  /\ deltaCount' = 0
  /\ compactionActive' = FALSE
  /\ sessionEnded' = TRUE
  /\ UNCHANGED <<capturedCount, readerSawCorrupt, baseTruncated>>

\* Shutdown commit decision (atomic temp-file + rename when UseAtomicTempRename = TRUE).
ShutdownCommit ==
  /\ ~sessionEnded
  /\ baseState = "valid_full"
  /\ IF compactionActive /\ (~EnforceCoverageGuard \/ capturedCount >= MinCapturedForCommit)
     THEN IF UseAtomicTempRename
          THEN /\ IF capturedCount < MinCapturedForCommit
                  THEN /\ baseState' = "truncated"
                       /\ baseTruncated' = TRUE
                  ELSE /\ baseState' = "valid_full"
                       /\ baseTruncated' = baseTruncated
               /\ deltaCount' = 0
               /\ compactionActive' = FALSE
               /\ sessionEnded' = TRUE
               /\ UNCHANGED <<capturedCount, readerSawCorrupt>>
          ELSE /\ FALSE \* must go through BeginInPlaceBaseWrite / FinishInPlaceBaseWrite
     ELSE \* Short session falls back to delta write; base and existing deltas remain intact.
          /\ sessionEnded' = TRUE
          /\ compactionActive' = FALSE
          /\ UNCHANGED <<baseState, deltaCount, capturedCount,
                         readerSawCorrupt, baseTruncated>>

Done ==
  /\ sessionEnded
  /\ UNCHANGED vars

Next ==
  \/ CapturePipeline
  \/ ConcurrentReaderLoad
  \/ BeginInPlaceBaseWrite
  \/ FinishInPlaceBaseWrite
  \/ ShutdownCommit
  \/ Done

Spec == Init /\ [][Next]_vars

NoCorruptReaderObservation == ~readerSawCorrupt
NoShortSessionBaseTruncation == ~baseTruncated /\ baseState # "truncated"
DeltaReclaimedOnlyOnValidCompaction ==
  (deltaCount = 0) => (baseState = "valid_full" /\ capturedCount >= MinCapturedForCommit)

====
