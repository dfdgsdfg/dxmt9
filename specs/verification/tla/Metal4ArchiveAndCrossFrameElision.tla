---- MODULE Metal4ArchiveAndCrossFrameElision ----
EXTENDS Naturals, TLC

\* Formal safety model for Tiers 3 & 4 stateful structures:
\*  1) `CrossFrameTransientLedger` (`src/dxmt9/metal/dxmt9_cross_frame_elision.hpp`):
\*     an aspect is eligible for Present-boundary `MTLStoreActionDontCare` only
\*     when `~everReadBeforeClear /\ streak >= MinFrames`. Any read/load/sample
\*     before clear permanently sets `everReadBeforeClear = TRUE` and forces
\*     `MTLStoreActionStore` so temporal history buffers can never be elided.
\*  2) Layered `MTL4Archive` persistence (`src/dxmt9/pipeline/dxmt9_shader_archive.mm`,
\*     `dxmt9_archive_prewarm.mm`): cold boot writes base; warm boot with an
\*     existing base writes only `.delta` and never overwrites/truncates base.
\*  3) `MTL4CounterHeap` GPU timestamp publication (`src/dxmt9/metal/dxmt9_direct_metal_encoder.mm`):
\*     timestamp heap entries are resolved and published before invalidating and
\*     returning the counter heap to the free pool.

CONSTANTS
  EnforceStickyReadPin,
  PreserveBaseOnWarm,
  ResolveBeforeRecycle

ASSUME EnforceStickyReadPin \in BOOLEAN
ASSUME PreserveBaseOnWarm \in BOOLEAN
ASSUME ResolveBeforeRecycle \in BOOLEAN

MinFrames == 3
MaxStep == 7

VARIABLES
  \* Cross-frame ledger state for a surface aspect
  streak,
  touchedThisFrame,
  everReadBeforeClear,
  \* Layered MTL4Archive state
  baseExists,
  baseIntact,
  deltaEntries,
  \* MTL4CounterHeap timestamp state
  tsPending,
  tsResolved,
  tsHeapRecycled,
  stepCount,
  corruptedElisionFault,
  baseArchiveLossFault,
  timestampRecycleFault

vars == <<
  streak, touchedThisFrame, everReadBeforeClear,
  baseExists, baseIntact, deltaEntries,
  tsPending, tsResolved, tsHeapRecycled,
  stepCount, corruptedElisionFault, baseArchiveLossFault, timestampRecycleFault
>>

Init ==
  /\ streak = 0
  /\ touchedThisFrame = FALSE
  /\ everReadBeforeClear = FALSE
  /\ baseExists = FALSE
  /\ baseIntact = TRUE
  /\ deltaEntries = 0
  /\ tsPending = FALSE
  /\ tsResolved = FALSE
  /\ tsHeapRecycled = FALSE
  /\ stepCount = 0
  /\ corruptedElisionFault = FALSE
  /\ baseArchiveLossFault = FALSE
  /\ timestampRecycleFault = FALSE

TypeOK ==
  /\ streak \in 0..MaxStep
  /\ touchedThisFrame \in BOOLEAN
  /\ everReadBeforeClear \in BOOLEAN
  /\ baseExists \in BOOLEAN
  /\ baseIntact \in BOOLEAN
  /\ deltaEntries \in 0..MaxStep
  /\ tsPending \in BOOLEAN
  /\ tsResolved \in BOOLEAN
  /\ tsHeapRecycled \in BOOLEAN
  /\ stepCount \in 0..MaxStep
  /\ corruptedElisionFault \in BOOLEAN
  /\ baseArchiveLossFault \in BOOLEAN
  /\ timestampRecycleFault \in BOOLEAN

\* Full clear on the surface aspect before any read in this frame.
NoteFullClear ==
  /\ stepCount < MaxStep
  /\ ~touchedThisFrame
  /\ touchedThisFrame' = TRUE
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<streak, everReadBeforeClear, baseExists, baseIntact, deltaEntries,
                 tsPending, tsResolved, tsHeapRecycled,
                 corruptedElisionFault, baseArchiveLossFault, timestampRecycleFault>>

\* Read/Load/Sample before clear in this frame -> sticky pin!
NoteReadBeforeClear ==
  /\ stepCount < MaxStep
  /\ ~touchedThisFrame
  /\ touchedThisFrame' = TRUE
  /\ everReadBeforeClear' = TRUE
  /\ streak' = 0
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<baseExists, baseIntact, deltaEntries,
                 tsPending, tsResolved, tsHeapRecycled,
                 corruptedElisionFault, baseArchiveLossFault, timestampRecycleFault>>

\* Present evaluates elision eligibility and advances frame boundary.
PresentAndAdvanceFrame ==
  /\ stepCount < MaxStep
  /\ LET eligible == IF EnforceStickyReadPin
                     THEN (~everReadBeforeClear /\ streak >= MinFrames)
                     ELSE (streak >= MinFrames \/ everReadBeforeClear)
         badElide == eligible /\ everReadBeforeClear
         nextStreak == IF touchedThisFrame /\ ~everReadBeforeClear
                       THEN (IF streak < MaxStep THEN streak + 1 ELSE streak)
                       ELSE 0
     IN
     /\ corruptedElisionFault' = (corruptedElisionFault \/ badElide)
     /\ streak' = nextStreak
     /\ touchedThisFrame' = FALSE
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<everReadBeforeClear, baseExists, baseIntact, deltaEntries,
                    tsPending, tsResolved, tsHeapRecycled,
                    baseArchiveLossFault, timestampRecycleFault>>

\* Cold boot persists base archive.
PersistColdBaseArchive ==
  /\ stepCount < MaxStep
  /\ ~baseExists
  /\ baseExists' = TRUE
  /\ baseIntact' = TRUE
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<streak, touchedThisFrame, everReadBeforeClear, deltaEntries,
                 tsPending, tsResolved, tsHeapRecycled,
                 corruptedElisionFault, baseArchiveLossFault, timestampRecycleFault>>

\* Warm boot compiles new PSOs and persists delta without overwriting base.
PersistWarmDeltaArchive ==
  /\ stepCount < MaxStep
  /\ baseExists
  /\ IF PreserveBaseOnWarm
     THEN /\ deltaEntries' = deltaEntries + 1
          /\ baseIntact' = baseIntact
          /\ baseArchiveLossFault' = baseArchiveLossFault
     ELSE /\ deltaEntries' = deltaEntries
          /\ baseIntact' = FALSE
          /\ baseArchiveLossFault' = TRUE
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<streak, touchedThisFrame, everReadBeforeClear, baseExists,
                 tsPending, tsResolved, tsHeapRecycled,
                 corruptedElisionFault, timestampRecycleFault>>

\* Issue a Metal 4 GPU timestamp into a counter heap.
IssueTimestamp ==
  /\ stepCount < MaxStep
  /\ ~tsPending
  /\ tsPending' = TRUE
  /\ tsResolved' = FALSE
  /\ tsHeapRecycled' = FALSE
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<streak, touchedThisFrame, everReadBeforeClear,
                 baseExists, baseIntact, deltaEntries,
                 corruptedElisionFault, baseArchiveLossFault, timestampRecycleFault>>

\* Complete CB: resolve counter heap before invalidating/recycling it.
CompleteTimestampCb ==
  /\ stepCount < MaxStep
  /\ tsPending
  /\ IF ResolveBeforeRecycle
     THEN /\ tsResolved' = TRUE
          /\ tsHeapRecycled' = TRUE
          /\ tsPending' = FALSE
          /\ timestampRecycleFault' = timestampRecycleFault
     ELSE /\ tsHeapRecycled' = TRUE
          /\ tsResolved' = FALSE
          /\ tsPending' = FALSE
          /\ timestampRecycleFault' = TRUE
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<streak, touchedThisFrame, everReadBeforeClear,
                 baseExists, baseIntact, deltaEntries,
                 corruptedElisionFault, baseArchiveLossFault>>

Done ==
  /\ stepCount = MaxStep
  /\ UNCHANGED vars

Next ==
  \/ NoteFullClear
  \/ NoteReadBeforeClear
  \/ PresentAndAdvanceFrame
  \/ PersistColdBaseArchive
  \/ PersistWarmDeltaArchive
  \/ IssueTimestamp
  \/ CompleteTimestampCb
  \/ Done

Spec == Init /\ [][Next]_vars

NoCorruptedElisionFault == ~corruptedElisionFault
NoBaseArchiveLossFault == ~baseArchiveLossFault /\ baseIntact
NoTimestampUseAfterRecycleFault == ~timestampRecycleFault

Safety ==
  /\ TypeOK
  /\ NoCorruptedElisionFault
  /\ NoBaseArchiveLossFault
  /\ NoTimestampUseAfterRecycleFault

====
