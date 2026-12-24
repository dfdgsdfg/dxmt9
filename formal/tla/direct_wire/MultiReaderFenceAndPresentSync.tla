---- MODULE MultiReaderFenceAndPresentSync ----
EXTENDS Naturals, TLC

\* Formal safety model for Tier 1 structural fixes:
\*  1) Multi-reader WAR fence tracking (`readerFences[0..7]` in
\*     `src/dxmt9/metal/dxmt9_tbdr_barrier_tracker.hpp`): concurrent readers on the same
\*     texture register independent fence slots; a subsequent writer must wait on
\*     every active reader fence before overwriting the texture.
\*  2) `Presenter::Metal4PresentSync` (`src/dxmt9/present/dxmt9_presenter.mm`,
\*     `dxmt9_direct_metal_encoder.mm`): Present must wait on the writer fence of
\*     the presented surface instead of skipping synchronization.
\*  3) `hasPresent_` / `hasReadback_` split (`src/d3d9/pe/d3d9_pe_semantic_owner.hpp`,
\*     `d3d9_pe_device_recorder.cpp`): lock-free Present pacing applies only when
\*     `~hasReadback`; any readback chunk must take the synchronous path.

CONSTANTS
  TrackAllReaders,
  WaitPresentFence,
  EnforceReadbackSync

ASSUME TrackAllReaders \in BOOLEAN
ASSUME WaitPresentFence \in BOOLEAN
ASSUME EnforceReadbackSync \in BOOLEAN

MaxStep == 6

VARIABLES
  reader1Active,
  reader2Active,
  reader1FenceTracked,
  reader2FenceTracked,
  writerFencePending,
  surfaceWritten,
  stepCount,
  warHazardFault,
  presentRaceFault,
  readbackSyncFault

vars == <<
  reader1Active, reader2Active, reader1FenceTracked, reader2FenceTracked,
  writerFencePending, surfaceWritten, stepCount,
  warHazardFault, presentRaceFault, readbackSyncFault
>>

Init ==
  /\ reader1Active = FALSE
  /\ reader2Active = FALSE
  /\ reader1FenceTracked = FALSE
  /\ reader2FenceTracked = FALSE
  /\ writerFencePending = FALSE
  /\ surfaceWritten = FALSE
  /\ stepCount = 0
  /\ warHazardFault = FALSE
  /\ presentRaceFault = FALSE
  /\ readbackSyncFault = FALSE

TypeOK ==
  /\ reader1Active \in BOOLEAN
  /\ reader2Active \in BOOLEAN
  /\ reader1FenceTracked \in BOOLEAN
  /\ reader2FenceTracked \in BOOLEAN
  /\ writerFencePending \in BOOLEAN
  /\ surfaceWritten \in BOOLEAN
  /\ stepCount \in 0..MaxStep
  /\ warHazardFault \in BOOLEAN
  /\ presentRaceFault \in BOOLEAN
  /\ readbackSyncFault \in BOOLEAN

StartReader1 ==
  /\ stepCount < MaxStep
  /\ ~reader1Active
  /\ reader1Active' = TRUE
  /\ reader1FenceTracked' = TRUE
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<reader2Active, reader2FenceTracked, writerFencePending, surfaceWritten,
                 warHazardFault, presentRaceFault, readbackSyncFault>>

\* Second concurrent reader on the same texture: if TrackAllReaders is FALSE
\* (the legacy single-slot bug), reader 2 overwrites reader 1's tracked fence.
StartReader2 ==
  /\ stepCount < MaxStep
  /\ reader1Active
  /\ ~reader2Active
  /\ reader2Active' = TRUE
  /\ reader2FenceTracked' = TRUE
  /\ reader1FenceTracked' = IF TrackAllReaders THEN reader1FenceTracked ELSE FALSE
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<reader1Active, writerFencePending, surfaceWritten,
                 warHazardFault, presentRaceFault, readbackSyncFault>>

FinishReader1 ==
  /\ reader1Active
  /\ reader1Active' = FALSE
  /\ reader1FenceTracked' = FALSE
  /\ UNCHANGED <<reader2Active, reader2FenceTracked, writerFencePending, surfaceWritten,
                 stepCount, warHazardFault, presentRaceFault, readbackSyncFault>>

FinishReader2 ==
  /\ reader2Active
  /\ reader2Active' = FALSE
  /\ reader2FenceTracked' = FALSE
  /\ UNCHANGED <<reader1Active, reader1FenceTracked, writerFencePending, surfaceWritten,
                 stepCount, warHazardFault, presentRaceFault, readbackSyncFault>>

\* Writer waits on every tracked reader fence. If an active reader had its fence
\* dropped, writing races with that active reader (WAR hazard).
WriteSurface ==
  /\ stepCount < MaxStep
  /\ LET missedReader == (reader1Active /\ ~reader1FenceTracked)
                         \/ (reader2Active /\ ~reader2FenceTracked)
     IN
     /\ warHazardFault' = (warHazardFault \/ missedReader)
     /\ reader1Active' = IF reader1FenceTracked THEN FALSE ELSE reader1Active
     /\ reader2Active' = IF reader2FenceTracked THEN FALSE ELSE reader2Active
     /\ reader1FenceTracked' = FALSE
     /\ reader2FenceTracked' = FALSE
     /\ writerFencePending' = TRUE
     /\ surfaceWritten' = TRUE
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<presentRaceFault, readbackSyncFault>>

\* Present consumes the written surface. Waiting on writerFencePending prevents RAW race.
PresentSurface ==
  /\ stepCount < MaxStep
  /\ surfaceWritten
  /\ LET raced == writerFencePending /\ ~WaitPresentFence
     IN
     /\ presentRaceFault' = (presentRaceFault \/ raced)
     /\ writerFencePending' = IF WaitPresentFence THEN FALSE ELSE writerFencePending
     /\ surfaceWritten' = FALSE
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<reader1Active, reader2Active, reader1FenceTracked, reader2FenceTracked,
                    warHazardFault, readbackSyncFault>>

\* Submit a chunk that contains both Present and Readback.
SubmitPresentWithReadback ==
  /\ stepCount < MaxStep
  /\ readbackSyncFault' = (readbackSyncFault \/ ~EnforceReadbackSync)
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<reader1Active, reader2Active, reader1FenceTracked, reader2FenceTracked,
                 writerFencePending, surfaceWritten, warHazardFault, presentRaceFault>>

Done ==
  /\ stepCount = MaxStep
  /\ UNCHANGED vars

Next ==
  \/ StartReader1
  \/ StartReader2
  \/ FinishReader1
  \/ FinishReader2
  \/ WriteSurface
  \/ PresentSurface
  \/ SubmitPresentWithReadback
  \/ Done

Spec == Init /\ [][Next]_vars

NoWarHazardFault ==
  /\ (reader1Active => reader1FenceTracked)
  /\ (reader2Active => reader2FenceTracked)
  /\ ~warHazardFault
NoPresentRaceFault == ~presentRaceFault
NoReadbackSyncBypassFault == ~readbackSyncFault

Safety ==
  /\ TypeOK
  /\ NoWarHazardFault
  /\ NoPresentRaceFault
  /\ NoReadbackSyncBypassFault

====
