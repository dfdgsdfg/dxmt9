---- MODULE LayeredArchiveMultiGenAndSubBankConsts ----
EXTENDS Naturals, TLC

\* Formal safety model for Stages 1B & 2A stateful mechanisms:
\*  1) Detached prewarm archive handoff (`src/dxmt9/pipeline/dxmt9_archive_prewarm.mm`,
\*     `src/dxmt9/pipeline/dxmt9_pipeline_cache.mm`): compile/prefetch workers await
\*     in-flight archive load outside `cache.mutex` and resolve a non-null
\*     device-matched archive snapshot instead of racing against prewarm.
\*  2) Multi-generation rolling `.delta.0..3` archives
\*     (`src/dxmt9/pipeline/dxmt9_metal_async_compile.mm`): consecutive warm runs write
\*     new pipelines into distinct rolling delta slots without clobbering
\*     earlier warm sessions' compiled pipelines.
\*  3) 11-bank VS Bank 0 sub-bank split + cross-CB const shadow retention
\*     (`src/dxmt9/metal/dxmt9_direct_metal_draw.mm`): cached sub-bank GPU addresses
\*     are reused across non-wrap CBs only when `wrapEpoch` matches and
\*     `extendSpanForCb(activeCbEpoch)` extends slice lifetime; a ring wrap
\*     invalidates cached sub-bank addresses.

CONSTANTS
  WaitPrewarmBeforeCompile,
  UseRollingDeltaSlots,
  TrackSubBankWrapEpoch

ASSUME WaitPrewarmBeforeCompile \in BOOLEAN
ASSUME UseRollingDeltaSlots \in BOOLEAN
ASSUME TrackSubBankWrapEpoch \in BOOLEAN

MaxStep == 7
MaxDeltaSlots == 4

VARIABLES
  \* Prewarm handoff state
  prewarmStarted,
  prewarmFinished,
  \* Multi-generation delta archive state
  sessionCount,
  savedSession1Entry,
  savedSession2Entry,
  \* Sub-bank cross-CB retention state
  ringWrapEpoch,
  subBankValid,
  subBankWrapEpoch,
  subBankLastCbEpoch,
  activeCbEpoch,
  stepCount,
  nullPrewarmRaceFault,
  deltaSessionClobberFault,
  staleSubBankAddressFault

vars == <<
  prewarmStarted, prewarmFinished,
  sessionCount, savedSession1Entry, savedSession2Entry,
  ringWrapEpoch, subBankValid, subBankWrapEpoch, subBankLastCbEpoch, activeCbEpoch,
  stepCount,
  nullPrewarmRaceFault, deltaSessionClobberFault, staleSubBankAddressFault
>>

Init ==
  /\ prewarmStarted = TRUE
  /\ prewarmFinished = FALSE
  /\ sessionCount = 0
  /\ savedSession1Entry = FALSE
  /\ savedSession2Entry = FALSE
  /\ ringWrapEpoch = 1
  /\ subBankValid = FALSE
  /\ subBankWrapEpoch = 0
  /\ subBankLastCbEpoch = 0
  /\ activeCbEpoch = 1
  /\ stepCount = 0
  /\ nullPrewarmRaceFault = FALSE
  /\ deltaSessionClobberFault = FALSE
  /\ staleSubBankAddressFault = FALSE

TypeOK ==
  /\ prewarmStarted \in BOOLEAN
  /\ prewarmFinished \in BOOLEAN
  /\ sessionCount \in 0..MaxDeltaSlots
  /\ savedSession1Entry \in BOOLEAN
  /\ savedSession2Entry \in BOOLEAN
  /\ ringWrapEpoch \in 1..(MaxStep + 1)
  /\ subBankValid \in BOOLEAN
  /\ subBankWrapEpoch \in 0..(MaxStep + 1)
  /\ subBankLastCbEpoch \in 0..(MaxStep + 1)
  /\ activeCbEpoch \in 1..(MaxStep + 1)
  /\ stepCount \in 0..MaxStep
  /\ nullPrewarmRaceFault \in BOOLEAN
  /\ deltaSessionClobberFault \in BOOLEAN
  /\ staleSubBankAddressFault \in BOOLEAN

\* Background prewarm finishes loading base + .delta.0..3 archives.
FinishPrewarm ==
  /\ stepCount < MaxStep
  /\ prewarmStarted
  /\ ~prewarmFinished
  /\ prewarmFinished' = TRUE
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<prewarmStarted, sessionCount, savedSession1Entry, savedSession2Entry,
                 ringWrapEpoch, subBankValid, subBankWrapEpoch, subBankLastCbEpoch, activeCbEpoch,
                 nullPrewarmRaceFault, deltaSessionClobberFault, staleSubBankAddressFault>>

\* Worker resolves archive before compiling PSO.
WorkerCompilePso ==
  /\ stepCount < MaxStep
  /\ IF WaitPrewarmBeforeCompile
     THEN /\ prewarmFinished
          /\ nullPrewarmRaceFault' = nullPrewarmRaceFault
     ELSE /\ nullPrewarmRaceFault' = (nullPrewarmRaceFault \/ ~prewarmFinished)
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<prewarmStarted, prewarmFinished,
                 sessionCount, savedSession1Entry, savedSession2Entry,
                 ringWrapEpoch, subBankValid, subBankWrapEpoch, subBankLastCbEpoch, activeCbEpoch,
                 deltaSessionClobberFault, staleSubBankAddressFault>>

\* Warm session 1 saves its newly compiled pipeline into a delta slot.
WarmSession1SaveDelta ==
  /\ stepCount < MaxStep
  /\ sessionCount = 0
  /\ sessionCount' = 1
  /\ savedSession1Entry' = TRUE
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<prewarmStarted, prewarmFinished, savedSession2Entry,
                 ringWrapEpoch, subBankValid, subBankWrapEpoch, subBankLastCbEpoch, activeCbEpoch,
                 nullPrewarmRaceFault, deltaSessionClobberFault, staleSubBankAddressFault>>

\* Warm session 2 saves its newly compiled pipeline into next rolling delta slot (or clobbers single .delta).
WarmSession2SaveDelta ==
  /\ stepCount < MaxStep
  /\ sessionCount = 1
  /\ sessionCount' = 2
  /\ savedSession2Entry' = TRUE
  /\ IF UseRollingDeltaSlots
     THEN /\ savedSession1Entry' = savedSession1Entry
          /\ deltaSessionClobberFault' = deltaSessionClobberFault
     ELSE /\ savedSession1Entry' = FALSE
          /\ deltaSessionClobberFault' = (deltaSessionClobberFault \/ savedSession1Entry)
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<prewarmStarted, prewarmFinished,
                 ringWrapEpoch, subBankValid, subBankWrapEpoch, subBankLastCbEpoch, activeCbEpoch,
                 nullPrewarmRaceFault, staleSubBankAddressFault>>

\* Upload one VS Bank 0 sub-bank (c0..c7) into constRing_.
UploadVsSubBank ==
  /\ stepCount < MaxStep
  /\ subBankValid' = TRUE
  /\ subBankWrapEpoch' = ringWrapEpoch
  /\ subBankLastCbEpoch' = activeCbEpoch
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<prewarmStarted, prewarmFinished,
                 sessionCount, savedSession1Entry, savedSession2Entry,
                 ringWrapEpoch, activeCbEpoch,
                 nullPrewarmRaceFault, deltaSessionClobberFault, staleSubBankAddressFault>>

\* Begin a new command buffer (non-wrapping); shadow may be retained if wrapEpoch matches.
AdvanceCbNoWrap ==
  /\ stepCount < MaxStep
  /\ activeCbEpoch' = activeCbEpoch + 1
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<prewarmStarted, prewarmFinished,
                 sessionCount, savedSession1Entry, savedSession2Entry,
                 ringWrapEpoch, subBankValid, subBankWrapEpoch, subBankLastCbEpoch,
                 nullPrewarmRaceFault, deltaSessionClobberFault, staleSubBankAddressFault>>

\* Const ring wraps around (new wrapEpoch).
WrapConstRing ==
  /\ stepCount < MaxStep
  /\ ringWrapEpoch' = ringWrapEpoch + 1
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<prewarmStarted, prewarmFinished,
                 sessionCount, savedSession1Entry, savedSession2Entry,
                 subBankValid, subBankWrapEpoch, subBankLastCbEpoch, activeCbEpoch,
                 nullPrewarmRaceFault, deltaSessionClobberFault, staleSubBankAddressFault>>

\* Draw attempts to reuse cached VS sub-bank GPU address.
DrawReuseSubBank ==
  /\ stepCount < MaxStep
  /\ subBankValid
  /\ LET canReuse == IF TrackSubBankWrapEpoch
                     THEN (subBankWrapEpoch = ringWrapEpoch)
                     ELSE TRUE
         badReuse == canReuse /\ (subBankWrapEpoch < ringWrapEpoch)
     IN
     /\ staleSubBankAddressFault' = (staleSubBankAddressFault \/ badReuse)
     /\ subBankLastCbEpoch' = IF canReuse THEN activeCbEpoch ELSE subBankLastCbEpoch
     /\ subBankWrapEpoch' = IF canReuse THEN subBankWrapEpoch ELSE ringWrapEpoch
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<prewarmStarted, prewarmFinished,
                    sessionCount, savedSession1Entry, savedSession2Entry,
                    ringWrapEpoch, subBankValid, activeCbEpoch,
                    nullPrewarmRaceFault, deltaSessionClobberFault>>

Done ==
  /\ stepCount = MaxStep
  /\ UNCHANGED vars

Next ==
  \/ FinishPrewarm
  \/ WorkerCompilePso
  \/ WarmSession1SaveDelta
  \/ WarmSession2SaveDelta
  \/ UploadVsSubBank
  \/ AdvanceCbNoWrap
  \/ WrapConstRing
  \/ DrawReuseSubBank
  \/ Done

Spec == Init /\ [][Next]_vars

NoNullPrewarmRaceFault == ~nullPrewarmRaceFault
NoDeltaSessionClobberFault == ~deltaSessionClobberFault
NoStaleSubBankAddressFault == ~staleSubBankAddressFault

====
