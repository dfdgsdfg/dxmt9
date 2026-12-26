---- MODULE ArchiveCompactionSafety_Proofs ----
(*
 * Unbounded TLAPS inductive safety proof for ArchiveCompactionSafety.tla.
 * Proves that under the production flag configuration (all five guards TRUE),
 * all safety invariants hold for all MaxDeltaSlots >= 1,
 * MinCapturedForCommit >= 1, and MaxCaptured >= MinCapturedForCommit.
 *
 * TLC continues to own SessionEventuallyCommits and the six named
 * counterexample configurations.
 *)
EXTENDS ArchiveCompactionSafety, TLAPS

Safety ==
  /\ TypeOK
  /\ NoCorruptReaderObservation
  /\ NoShortSessionBaseTruncation
  /\ CompactedBaseRetainsAllSessionPipelines
  /\ DeltaReclaimedOnlyOnValidCompaction
  /\ NoConcurrentArchiveMutation
  /\ NoStaleRemediationOverwrite

IndInv ==
  /\ Safety
  /\ baseState = "valid_full"
  /\ milestoneFlushed = 0
  /\ compactionActive =>
       (serializerBuffered = capturedCount /\ deltaCount = MaxDeltaSlots /\ ~sessionEnded)
  /\ ~compactionActive => sessionEnded
  /\ deltaCount \in {0, MaxDeltaSlots}

LEMMA InitImpliesIndInv ==
  ASSUME MaxDeltaSlots \in Nat, MaxDeltaSlots >= 1,
         MinCapturedForCommit \in Nat, MinCapturedForCommit >= 1,
         MaxCaptured \in Nat, MaxCaptured >= MinCapturedForCommit
  PROVE  Init => IndInv
<1> SUFFICES ASSUME Init PROVE IndInv
  OBVIOUS
<1>1. TypeOK
  <2>1. baseState \in {"valid_full", "writing_inplace", "truncated"}
    BY DEF Init
  <2>2. deltaCount \in 0..MaxDeltaSlots
    BY DEF Init
  <2>3. capturedCount \in 0..MaxCaptured /\ serializerBuffered \in 0..MaxCaptured
        /\ milestoneFlushed \in 0..MaxCaptured /\ baseCommittedCount \in 0..MaxCaptured
    BY DEF Init
  <2>4. compactionActive \in BOOLEAN /\ sessionEnded \in BOOLEAN /\ readerSawCorrupt \in BOOLEAN
        /\ baseTruncated \in BOOLEAN /\ archiveGen \in {1, 2} /\ observedOutdated \in BOOLEAN
        /\ concurrentMutation \in BOOLEAN /\ staleRemediation \in BOOLEAN
    BY Isa DEF Init
  <2>5. QED
    BY <2>1, <2>2, <2>3, <2>4 DEF TypeOK
<1>2. deltaCount # 0
  BY DEF Init
<1>3. NoCorruptReaderObservation /\ NoShortSessionBaseTruncation
  BY DEF Init, NoCorruptReaderObservation, NoShortSessionBaseTruncation
<1>4. CompactedBaseRetainsAllSessionPipelines /\ DeltaReclaimedOnlyOnValidCompaction
  BY <1>2 DEF CompactedBaseRetainsAllSessionPipelines, DeltaReclaimedOnlyOnValidCompaction
<1>5. NoConcurrentArchiveMutation /\ NoStaleRemediationOverwrite
  BY DEF Init, NoConcurrentArchiveMutation, NoStaleRemediationOverwrite
<1>6. QED
  BY <1>1, <1>3, <1>4, <1>5 DEF Init, IndInv, Safety

LEMMA NextPreservesIndInv ==
  ASSUME UseAtomicTempRename = TRUE,
         EnforceCoverageGuard = TRUE,
         SkipMilestoneDuringCompaction = TRUE,
         UseImmutableLockFile = TRUE,
         RevalidateUnderExclusive = TRUE,
         MaxDeltaSlots \in Nat, MaxDeltaSlots >= 1,
         MinCapturedForCommit \in Nat, MinCapturedForCommit >= 1,
         MaxCaptured \in Nat, MaxCaptured >= MinCapturedForCommit
  PROVE  IndInv /\ [Next]_vars => IndInv'
<1> SUFFICES ASSUME IndInv, [Next]_vars
             PROVE  IndInv'
  OBVIOUS
<1>1. CASE CapturePipeline
  BY <1>1 DEF CapturePipeline, IndInv, Safety, TypeOK,
              NoCorruptReaderObservation, NoShortSessionBaseTruncation,
              CompactedBaseRetainsAllSessionPipelines, DeltaReclaimedOnlyOnValidCompaction,
              NoConcurrentArchiveMutation, NoStaleRemediationOverwrite
<1>2. CASE MilestoneSave
  BY <1>2 DEF MilestoneSave
<1>3. CASE ConcurrentReaderLoad
  BY <1>3 DEF ConcurrentReaderLoad, IndInv, Safety, TypeOK,
              NoCorruptReaderObservation, NoShortSessionBaseTruncation,
              CompactedBaseRetainsAllSessionPipelines, DeltaReclaimedOnlyOnValidCompaction,
              NoConcurrentArchiveMutation, NoStaleRemediationOverwrite
<1>4. CASE BeginInPlaceBaseWrite
  BY <1>4 DEF BeginInPlaceBaseWrite
<1>5. CASE FinishInPlaceBaseWrite
  BY <1>5 DEF FinishInPlaceBaseWrite, IndInv
<1>6. CASE ObserveOutdatedArchive
  BY <1>6 DEF ObserveOutdatedArchive, IndInv, Safety, TypeOK,
              NoCorruptReaderObservation, NoShortSessionBaseTruncation,
              CompactedBaseRetainsAllSessionPipelines, DeltaReclaimedOnlyOnValidCompaction,
              NoConcurrentArchiveMutation, NoStaleRemediationOverwrite
<1>7. CASE PeerUpdatesArchive
  BY <1>7 DEF PeerUpdatesArchive, IndInv, Safety, TypeOK,
              NoCorruptReaderObservation, NoShortSessionBaseTruncation,
              CompactedBaseRetainsAllSessionPipelines, DeltaReclaimedOnlyOnValidCompaction,
              NoConcurrentArchiveMutation, NoStaleRemediationOverwrite
<1>8. CASE RemediateOutdated
  <2>1. observedOutdated' = FALSE /\ staleRemediation' = FALSE
    BY <1>8 DEF RemediateOutdated, IndInv, Safety, NoStaleRemediationOverwrite
  <2>2. observedOutdated' \in BOOLEAN /\ staleRemediation' \in BOOLEAN
    BY <2>1, Isa
  <2>3. TypeOK'
    BY <1>8, <2>2 DEF RemediateOutdated, IndInv, Safety, TypeOK
  <2>4. QED
    BY <1>8, <2>1, <2>3 DEF RemediateOutdated, IndInv, Safety,
                            NoCorruptReaderObservation, NoShortSessionBaseTruncation,
                            CompactedBaseRetainsAllSessionPipelines,
                            DeltaReclaimedOnlyOnValidCompaction,
                            NoConcurrentArchiveMutation, NoStaleRemediationOverwrite
<1>9. CASE PeerMutateRenamedInode
  BY <1>9, Isa DEF PeerMutateRenamedInode
<1>10. CASE ShutdownCommit
  <2>0. compactionActive /\ serializerBuffered = capturedCount /\ deltaCount = MaxDeltaSlots
    BY <1>10 DEF ShutdownCommit, IndInv
  <2>1. CASE capturedCount >= MinCapturedForCommit
    <3>1. /\ baseState' = "valid_full"
          /\ baseTruncated' = baseTruncated
          /\ baseCommittedCount' = capturedCount
          /\ serializerBuffered' = 0
          /\ milestoneFlushed' = 0
          /\ deltaCount' = 0
          /\ compactionActive' = FALSE
          /\ sessionEnded' = TRUE
          /\ UNCHANGED <<capturedCount, readerSawCorrupt,
                         archiveGen, observedOutdated, concurrentMutation, staleRemediation>>
      BY <1>10, <2>0, <2>1 DEF ShutdownCommit, IndInv, Safety, TypeOK
    <3>2. TypeOK'
      <4>1. deltaCount' \in 0..MaxDeltaSlots /\ serializerBuffered' \in 0..MaxCaptured
            /\ milestoneFlushed' \in 0..MaxCaptured /\ baseCommittedCount' \in 0..MaxCaptured
        BY <3>1 DEF IndInv, Safety, TypeOK
      <4>2. baseState' \in {"valid_full", "writing_inplace", "truncated"}
            /\ compactionActive' \in BOOLEAN /\ sessionEnded' \in BOOLEAN
        BY <3>1, Isa
      <4>3. QED
        BY <3>1, <4>1, <4>2 DEF IndInv, Safety, TypeOK
    <3>3. Safety'
      BY <2>1, <3>1, <3>2 DEF IndInv, Safety,
                               NoCorruptReaderObservation, NoShortSessionBaseTruncation,
                               CompactedBaseRetainsAllSessionPipelines,
                               DeltaReclaimedOnlyOnValidCompaction,
                               NoConcurrentArchiveMutation, NoStaleRemediationOverwrite
    <3>4. QED
      BY <3>1, <3>3 DEF IndInv
  <2>2. CASE ~(capturedCount >= MinCapturedForCommit)
    <3>1. /\ sessionEnded' = TRUE
          /\ compactionActive' = FALSE
          /\ UNCHANGED <<baseState, deltaCount, capturedCount,
                         serializerBuffered, milestoneFlushed, baseCommittedCount,
                         readerSawCorrupt, baseTruncated,
                         archiveGen, observedOutdated, concurrentMutation, staleRemediation>>
      BY <1>10, <2>0, <2>2 DEF ShutdownCommit
    <3>2. deltaCount' # 0
      BY <2>0, <3>1
    <3>3. TypeOK'
      <4>1. sessionEnded' \in BOOLEAN /\ compactionActive' \in BOOLEAN
        BY <3>1, Isa
      <4>2. QED
        BY <3>1, <4>1 DEF IndInv, Safety, TypeOK
    <3>4. CompactedBaseRetainsAllSessionPipelines' /\ DeltaReclaimedOnlyOnValidCompaction'
      BY <3>2 DEF CompactedBaseRetainsAllSessionPipelines, DeltaReclaimedOnlyOnValidCompaction
    <3>5. QED
      BY <2>0, <3>1, <3>3, <3>4
         DEF IndInv, Safety,
             NoCorruptReaderObservation, NoShortSessionBaseTruncation,
             NoConcurrentArchiveMutation, NoStaleRemediationOverwrite
  <2>3. QED
    BY <2>1, <2>2
<1>11. CASE Done
  BY <1>11 DEF Done, vars, IndInv, Safety, TypeOK,
               NoCorruptReaderObservation, NoShortSessionBaseTruncation,
               CompactedBaseRetainsAllSessionPipelines, DeltaReclaimedOnlyOnValidCompaction,
               NoConcurrentArchiveMutation, NoStaleRemediationOverwrite
<1>12. CASE UNCHANGED vars
  BY <1>12 DEF vars, IndInv, Safety, TypeOK,
               NoCorruptReaderObservation, NoShortSessionBaseTruncation,
               CompactedBaseRetainsAllSessionPipelines, DeltaReclaimedOnlyOnValidCompaction,
               NoConcurrentArchiveMutation, NoStaleRemediationOverwrite
<1>13. QED
  BY <1>1, <1>2, <1>3, <1>4, <1>5, <1>6, <1>7, <1>8, <1>9, <1>10, <1>11, <1>12 DEF Next

THEOREM ValidConfigSafety ==
  ASSUME UseAtomicTempRename = TRUE,
         EnforceCoverageGuard = TRUE,
         SkipMilestoneDuringCompaction = TRUE,
         UseImmutableLockFile = TRUE,
         RevalidateUnderExclusive = TRUE,
         MaxDeltaSlots \in Nat, MaxDeltaSlots >= 1,
         MinCapturedForCommit \in Nat, MinCapturedForCommit >= 1,
         MaxCaptured \in Nat, MaxCaptured >= MinCapturedForCommit
  PROVE  Spec => []Safety
<1>1. Init => IndInv
  BY InitImpliesIndInv
<1>2. IndInv /\ [Next]_vars => IndInv'
  BY NextPreservesIndInv
<1>3. IndInv => Safety
  BY DEF IndInv
<1>4. QED
  BY <1>1, <1>2, <1>3, PTL DEF Spec

====
