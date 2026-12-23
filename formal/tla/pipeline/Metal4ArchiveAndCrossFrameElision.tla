---- MODULE Metal4ArchiveAndCrossFrameElision ----
EXTENDS Naturals, TLC

\* Formal safety model for Tiers 3 & 4 stateful structures:
\*  1) D3D9-discard-only cross-frame store elision policy (`d3d9CrossFrameDiscardMask`,
\*     `MetalDirectBackendOps::resolveSurfaceCrossFrameDiscardMask`):
\*     - With `RequireExplicitD3d9Discard = TRUE` (production, post-R1/F1), Present
\*       elides a surface store ONLY when `isD3d9Discardable = TRUE`.
\*     - With `RequireExplicitD3d9Discard = FALSE` (the removed speculative clear-first
\*       history policy), a non-discardable surface cleared for `MinFrames` consecutive
\*       frames is elided on Present and then corrupted by a future `NoteReadBeforeClear`
\*       on step 8 (violating `NoCorruptedElisionFault`).
\*  2) Layered `MTL4Archive` persistence (`src/dxmt9/pipeline/dxmt9_shader_archive.mm`,
\*     `dxmt9_archive_prewarm.mm`): cold boot writes base; warm boot with an
\*     existing base writes only `.delta` and never overwrites/truncates base.
\*  3) `MTL4CounterHeap` GPU timestamp publication (`src/dxmt9/metal/dxmt9_direct_metal_encoder.mm`):
\*     timestamp heap entries are resolved and published before invalidating and
\*     returning the counter heap to the free pool.

CONSTANTS
  RequireExplicitD3d9Discard,
  PreserveBaseOnWarm,
  ResolveBeforeRecycle

ASSUME RequireExplicitD3d9Discard \in BOOLEAN
ASSUME PreserveBaseOnWarm \in BOOLEAN
ASSUME ResolveBeforeRecycle \in BOOLEAN

MinFrames == 3
MaxStep == 8

VARIABLES
  \* Cross-frame elision state for a surface aspect
  isD3d9Discardable,
  streak,
  touchedThisFrame,
  everReadBeforeClear,
  elidedSinceLastWrite,
  readElidedData,
  \* Layered MTL4Archive state
  baseExists,
  baseIntact,
  deltaEntries,
  \* MTL4CounterHeap timestamp state
  tsPending,
  tsResolved,
  tsHeapRecycled,
  stepCount

vars == <<
  isD3d9Discardable, streak, touchedThisFrame, everReadBeforeClear,
  elidedSinceLastWrite, readElidedData,
  baseExists, baseIntact, deltaEntries,
  tsPending, tsResolved, tsHeapRecycled,
  stepCount
>>

Init ==
  /\ isD3d9Discardable \in BOOLEAN
  /\ streak = 0
  /\ touchedThisFrame = FALSE
  /\ everReadBeforeClear = FALSE
  /\ elidedSinceLastWrite = FALSE
  /\ readElidedData = FALSE
  /\ baseExists = FALSE
  /\ baseIntact = TRUE
  /\ deltaEntries = 0
  /\ tsPending = FALSE
  /\ tsResolved = FALSE
  /\ tsHeapRecycled = FALSE
  /\ stepCount = 0

TypeOK ==
  /\ isD3d9Discardable \in BOOLEAN
  /\ streak \in 0..MaxStep
  /\ touchedThisFrame \in BOOLEAN
  /\ everReadBeforeClear \in BOOLEAN
  /\ elidedSinceLastWrite \in BOOLEAN
  /\ readElidedData \in BOOLEAN
  /\ baseExists \in BOOLEAN
  /\ baseIntact \in BOOLEAN
  /\ deltaEntries \in 0..MaxStep
  /\ tsPending \in BOOLEAN
  /\ tsResolved \in BOOLEAN
  /\ tsHeapRecycled \in BOOLEAN
  /\ stepCount \in 0..MaxStep

\* Full clear on the surface aspect before any read in this frame.
NoteFullClear ==
  /\ stepCount < MaxStep
  /\ ~touchedThisFrame
  /\ touchedThisFrame' = TRUE
  /\ elidedSinceLastWrite' = FALSE
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<isD3d9Discardable, streak, everReadBeforeClear, readElidedData,
                 baseExists, baseIntact, deltaEntries,
                 tsPending, tsResolved, tsHeapRecycled>>

\* Read/Load/Sample before clear in this frame.
\* Reading a non-discardable surface whose prior Present store was elided observes lost data.
NoteReadBeforeClear ==
  /\ stepCount < MaxStep
  /\ ~touchedThisFrame
  /\ touchedThisFrame' = TRUE
  /\ everReadBeforeClear' = TRUE
  /\ streak' = 0
  /\ readElidedData' = (readElidedData \/ (~isD3d9Discardable /\ elidedSinceLastWrite))
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<isD3d9Discardable, elidedSinceLastWrite,
                 baseExists, baseIntact, deltaEntries,
                 tsPending, tsResolved, tsHeapRecycled>>

\* Present evaluates elision eligibility and advances frame boundary.
PresentAndAdvanceFrame ==
  /\ stepCount < MaxStep
  /\ LET eligible == IF RequireExplicitD3d9Discard
                     THEN isD3d9Discardable
                     ELSE (isD3d9Discardable \/ (~everReadBeforeClear /\ streak >= MinFrames))
         nextStreak == IF touchedThisFrame /\ ~everReadBeforeClear
                       THEN (IF streak < MaxStep THEN streak + 1 ELSE streak)
                       ELSE 0
     IN
     /\ elidedSinceLastWrite' = (elidedSinceLastWrite \/ (eligible /\ ~isD3d9Discardable))
     /\ streak' = nextStreak
     /\ touchedThisFrame' = FALSE
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<isD3d9Discardable, everReadBeforeClear, readElidedData,
                    baseExists, baseIntact, deltaEntries,
                    tsPending, tsResolved, tsHeapRecycled>>

\* Cold boot persists base archive.
PersistColdBaseArchive ==
  /\ stepCount < MaxStep
  /\ ~baseExists
  /\ baseExists' = TRUE
  /\ baseIntact' = TRUE
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<isD3d9Discardable, streak, touchedThisFrame, everReadBeforeClear,
                 elidedSinceLastWrite, readElidedData, deltaEntries,
                 tsPending, tsResolved, tsHeapRecycled>>

\* Warm boot compiles new PSOs and persists delta without overwriting base.
PersistWarmDeltaArchive ==
  /\ stepCount < MaxStep
  /\ baseExists
  /\ IF PreserveBaseOnWarm
     THEN /\ deltaEntries' = deltaEntries + 1
          /\ baseIntact' = baseIntact
     ELSE /\ deltaEntries' = deltaEntries
          /\ baseIntact' = FALSE
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<isD3d9Discardable, streak, touchedThisFrame, everReadBeforeClear,
                 elidedSinceLastWrite, readElidedData, baseExists,
                 tsPending, tsResolved, tsHeapRecycled>>

\* Issue a Metal 4 GPU timestamp into a counter heap.
IssueTimestamp ==
  /\ stepCount < MaxStep
  /\ ~tsPending
  /\ tsPending' = TRUE
  /\ tsResolved' = FALSE
  /\ tsHeapRecycled' = FALSE
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<isD3d9Discardable, streak, touchedThisFrame, everReadBeforeClear,
                 elidedSinceLastWrite, readElidedData,
                 baseExists, baseIntact, deltaEntries>>

\* Complete CB: resolve counter heap before invalidating/recycling it.
CompleteTimestampCb ==
  /\ stepCount < MaxStep
  /\ tsPending
  /\ IF ResolveBeforeRecycle
     THEN /\ tsResolved' = TRUE
          /\ tsHeapRecycled' = TRUE
          /\ tsPending' = FALSE
     ELSE /\ tsHeapRecycled' = TRUE
          /\ tsResolved' = FALSE
          /\ tsPending' = FALSE
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<isD3d9Discardable, streak, touchedThisFrame, everReadBeforeClear,
                 elidedSinceLastWrite, readElidedData,
                 baseExists, baseIntact, deltaEntries>>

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

NoCorruptedElisionFault == ~readElidedData
NoBaseArchiveLossFault == baseIntact
NoTimestampUseAfterRecycleFault == tsHeapRecycled => tsResolved

Safety ==
  /\ TypeOK
  /\ NoCorruptedElisionFault
  /\ NoBaseArchiveLossFault
  /\ NoTimestampUseAfterRecycleFault

====
