----------------------------- MODULE TracingTriggerSidecar -----------------------------
EXTENDS Naturals, FiniteSets, TLC

(***************************************************************************)
(* Bounded safety and liveness model for triggered capture rearm,          *)
(* SessionQuarantine gating, and external xctrace window-pretrigger save   *)
(* finalization (`F-TRACE-2.2`, `R-HARN-TRACE-20.2`–`20.4`, `20.6`).        *)
(* Production binding: `src/dxmt9/tracing/trigger_policy.hpp`,             *)
(* `src/dxmt9/tracing/dxmt9_trace_triggers.hpp`, and                       *)
(* `scripts/tracing/tracing_sidecar.py`.                                   *)
(*                                                                         *)
(* Kept separate from `TracingSessionLifecycle.tla` so the existing        *)
(* session-lifecycle contract and its 5 counterexample configs stay intact.*)
(***************************************************************************)

CONSTANT Mode
Modes == {"Normal", "DoubleFire", "RearmWhileQuarantined",
          "CompleteAfterInterruptedTrim"}

MaxFires == 2
MaxDispatchQueue == 2

VARIABLES
  phase,
  generation,
  quarantined,
  fires,
  dispatchQueued,
  dispatchDrops,
  nextFirePathId,
  usedFirePathIds,
  storageSealed,
  activeWriters,
  sidecarPhase,
  trimInterrupted,
  doubleFireFault,
  rearmQuarantinedFault,
  completeAfterTrimFault,
  appendAfterSealFault

vars == <<
  phase, generation, quarantined, fires, dispatchQueued, dispatchDrops,
  nextFirePathId, usedFirePathIds, storageSealed, activeWriters,
  sidecarPhase, trimInterrupted, doubleFireFault, rearmQuarantinedFault,
  completeAfterTrimFault, appendAfterSealFault
>>

Init ==
  /\ Mode \in Modes
  /\ phase = "Idle"
  /\ generation = 0
  /\ quarantined = FALSE
  /\ fires = 0
  /\ dispatchQueued = 0
  /\ dispatchDrops = 0
  /\ nextFirePathId = 1
  /\ usedFirePathIds = {}
  /\ storageSealed = TRUE
  /\ activeWriters = 0
  /\ sidecarPhase = "Idle"
  /\ trimInterrupted = FALSE
  /\ doubleFireFault = FALSE
  /\ rearmQuarantinedFault = FALSE
  /\ completeAfterTrimFault = FALSE
  /\ appendAfterSealFault = FALSE

TypeOK ==
  /\ phase \in {"Idle", "Armed", "Collecting", "Closing", "Finalizing", "Sealed", "NotFired"}
  /\ generation \in 0..MaxFires
  /\ quarantined \in BOOLEAN
  /\ fires \in 0..(MaxFires + 1)
  /\ dispatchQueued \in 0..MaxDispatchQueue
  /\ dispatchDrops \in 0..MaxFires
  /\ nextFirePathId \in 1..(MaxFires + 2)
  /\ usedFirePathIds \subseteq 1..(MaxFires + 1)
  /\ storageSealed \in BOOLEAN
  /\ activeWriters \in 0..1
  /\ sidecarPhase \in {"Idle", "ArmedWindow", "Saving", "Complete", "Incomplete"}
  /\ trimInterrupted \in BOOLEAN
  /\ doubleFireFault \in BOOLEAN
  /\ rearmQuarantinedFault \in BOOLEAN
  /\ completeAfterTrimFault \in BOOLEAN
  /\ appendAfterSealFault \in BOOLEAN

Arm ==
  /\ phase = "Idle"
  /\ generation < MaxFires
  /\ ~quarantined
  /\ activeWriters = 0
  /\ phase' = "Armed"
  /\ generation' = generation + 1
  /\ storageSealed' = FALSE
  /\ UNCHANGED <<quarantined, fires, dispatchQueued, dispatchDrops,
                 nextFirePathId, usedFirePathIds, activeWriters, sidecarPhase,
                 trimInterrupted, doubleFireFault, rearmQuarantinedFault,
                 completeAfterTrimFault, appendAfterSealFault>>

EnqueueTriggerFire ==
  /\ phase \in {"Armed", "Collecting"}
  /\ fires + dispatchQueued <= MaxFires
  /\ IF dispatchQueued < MaxDispatchQueue
     THEN /\ dispatchQueued' = dispatchQueued + 1
          /\ dispatchDrops' = dispatchDrops
     ELSE /\ dispatchQueued' = dispatchQueued
          /\ dispatchDrops' = IF dispatchDrops < MaxFires THEN dispatchDrops + 1 ELSE dispatchDrops
  /\ UNCHANGED <<phase, generation, quarantined, fires, nextFirePathId, usedFirePathIds,
                 storageSealed, activeWriters, sidecarPhase, trimInterrupted,
                 doubleFireFault, rearmQuarantinedFault, completeAfterTrimFault,
                 appendAfterSealFault>>

FireTrigger ==
  /\ ((phase = "Armed" /\ fires < MaxFires) \/
      (Mode = "DoubleFire" /\ phase = "Collecting" /\ fires <= MaxFires))
  /\ doubleFireFault' = (doubleFireFault \/ (phase # "Armed"))
  /\ phase' = "Collecting"
  /\ fires' = fires + 1
  /\ dispatchQueued' = IF dispatchQueued > 0 THEN dispatchQueued - 1 ELSE 0
  /\ nextFirePathId' = nextFirePathId + 1
  /\ usedFirePathIds' = usedFirePathIds \union {nextFirePathId}
  /\ activeWriters' = 1
  /\ UNCHANGED <<generation, quarantined, dispatchDrops, storageSealed, sidecarPhase,
                 trimInterrupted, rearmQuarantinedFault,
                 completeAfterTrimFault, appendAfterSealFault>>

StopUnfired ==
  /\ phase = "Armed"
  /\ activeWriters = 0
  /\ phase' = "NotFired"
  /\ storageSealed' = TRUE
  /\ UNCHANGED <<generation, quarantined, fires, dispatchQueued, dispatchDrops,
                 nextFirePathId, usedFirePathIds, activeWriters, sidecarPhase,
                 trimInterrupted, doubleFireFault, rearmQuarantinedFault,
                 completeAfterTrimFault, appendAfterSealFault>>

AppendWhileCollecting ==
  /\ phase = "Collecting"
  /\ activeWriters = 1
  /\ appendAfterSealFault' = (appendAfterSealFault \/ storageSealed)
  /\ UNCHANGED <<phase, generation, quarantined, fires, dispatchQueued, dispatchDrops,
                 nextFirePathId, usedFirePathIds, storageSealed,
                 activeWriters, sidecarPhase, trimInterrupted,
                 doubleFireFault, rearmQuarantinedFault,
                 completeAfterTrimFault>>

CloseCapture ==
  /\ phase = "Collecting"
  /\ phase' = "Closing"
  /\ UNCHANGED <<generation, quarantined, fires, dispatchQueued, dispatchDrops,
                 nextFirePathId, usedFirePathIds, storageSealed, activeWriters,
                 sidecarPhase, trimInterrupted, doubleFireFault,
                 rearmQuarantinedFault, completeAfterTrimFault,
                 appendAfterSealFault>>

DrainWriter ==
  /\ phase = "Closing"
  /\ activeWriters = 1
  /\ activeWriters' = 0
  /\ phase' = "Finalizing"
  /\ UNCHANGED <<generation, quarantined, fires, dispatchQueued, dispatchDrops,
                 nextFirePathId, usedFirePathIds, storageSealed, sidecarPhase,
                 trimInterrupted, doubleFireFault, rearmQuarantinedFault,
                 completeAfterTrimFault, appendAfterSealFault>>

\* Permanent SessionQuarantine occurs during export finalization (matches C++).
EnterQuarantine ==
  /\ phase = "Finalizing"
  /\ ~quarantined
  /\ quarantined' = TRUE
  /\ phase' = "Sealed"
  /\ storageSealed' = TRUE
  /\ UNCHANGED <<generation, fires, dispatchQueued, dispatchDrops,
                 nextFirePathId, usedFirePathIds, activeWriters, sidecarPhase,
                 trimInterrupted, doubleFireFault, rearmQuarantinedFault,
                 completeAfterTrimFault, appendAfterSealFault>>

SealCapture ==
  /\ phase = "Finalizing"
  /\ activeWriters = 0
  /\ phase' = "Sealed"
  /\ storageSealed' = TRUE
  /\ UNCHANGED <<generation, quarantined, fires, dispatchQueued, dispatchDrops,
                 nextFirePathId, usedFirePathIds, activeWriters, sidecarPhase,
                 trimInterrupted, doubleFireFault, rearmQuarantinedFault,
                 completeAfterTrimFault, appendAfterSealFault>>

RearmCapture ==
  /\ phase = "Sealed"
  /\ generation < MaxFires
  /\ activeWriters = 0
  /\ (~quarantined \/ Mode = "RearmWhileQuarantined")
  /\ rearmQuarantinedFault' = (rearmQuarantinedFault \/ quarantined)
  /\ phase' = "Armed"
  /\ generation' = generation + 1
  /\ storageSealed' = FALSE
  /\ UNCHANGED <<quarantined, fires, dispatchQueued, dispatchDrops,
                 nextFirePathId, usedFirePathIds, activeWriters, sidecarPhase,
                 trimInterrupted, doubleFireFault, completeAfterTrimFault,
                 appendAfterSealFault>>

SidecarArmWindow ==
  /\ sidecarPhase = "Idle"
  /\ phase \in {"Armed", "Collecting"}
  /\ sidecarPhase' = "ArmedWindow"
  /\ trimInterrupted' = FALSE
  /\ UNCHANGED <<phase, generation, quarantined, fires, dispatchQueued, dispatchDrops,
                 nextFirePathId, usedFirePathIds, storageSealed,
                 activeWriters, doubleFireFault, rearmQuarantinedFault,
                 completeAfterTrimFault, appendAfterSealFault>>

SidecarStartSave ==
  /\ sidecarPhase = "ArmedWindow"
  /\ sidecarPhase' = "Saving"
  /\ UNCHANGED <<phase, generation, quarantined, fires, dispatchQueued, dispatchDrops,
                 nextFirePathId, usedFirePathIds, storageSealed,
                 activeWriters, trimInterrupted, doubleFireFault,
                 rearmQuarantinedFault, completeAfterTrimFault,
                 appendAfterSealFault>>

SidecarInterruptTrim ==
  /\ sidecarPhase = "Saving"
  /\ ~trimInterrupted
  /\ trimInterrupted' = TRUE
  /\ UNCHANGED <<phase, generation, quarantined, fires, dispatchQueued, dispatchDrops,
                 nextFirePathId, usedFirePathIds, storageSealed,
                 activeWriters, sidecarPhase, doubleFireFault,
                 rearmQuarantinedFault, completeAfterTrimFault,
                 appendAfterSealFault>>

SidecarFinishComplete ==
  /\ sidecarPhase = "Saving"
  /\ (~trimInterrupted \/ Mode = "CompleteAfterInterruptedTrim")
  /\ completeAfterTrimFault' = (completeAfterTrimFault \/ trimInterrupted)
  /\ sidecarPhase' = "Complete"
  /\ UNCHANGED <<phase, generation, quarantined, fires, dispatchQueued, dispatchDrops,
                 nextFirePathId, usedFirePathIds, storageSealed,
                 activeWriters, trimInterrupted, doubleFireFault,
                 rearmQuarantinedFault, appendAfterSealFault>>

SidecarFinishIncomplete ==
  /\ sidecarPhase = "Saving"
  /\ trimInterrupted
  /\ sidecarPhase' = "Incomplete"
  /\ UNCHANGED <<phase, generation, quarantined, fires, dispatchQueued, dispatchDrops,
                 nextFirePathId, usedFirePathIds, storageSealed,
                 activeWriters, trimInterrupted, doubleFireFault,
                 rearmQuarantinedFault, completeAfterTrimFault,
                 appendAfterSealFault>>

SidecarResetForNextFire ==
  /\ sidecarPhase \in {"Complete", "Incomplete"}
  /\ phase = "Armed"
  /\ sidecarPhase' = "Idle"
  /\ trimInterrupted' = FALSE
  /\ UNCHANGED <<phase, generation, quarantined, fires, dispatchQueued, dispatchDrops,
                 nextFirePathId, usedFirePathIds, storageSealed,
                 activeWriters, doubleFireFault, rearmQuarantinedFault,
                 completeAfterTrimFault, appendAfterSealFault>>

Next ==
  \/ Arm
  \/ EnqueueTriggerFire
  \/ FireTrigger
  \/ StopUnfired
  \/ AppendWhileCollecting
  \/ CloseCapture
  \/ DrainWriter
  \/ EnterQuarantine
  \/ SealCapture
  \/ RearmCapture
  \/ SidecarArmWindow
  \/ SidecarStartSave
  \/ SidecarInterruptTrim
  \/ SidecarFinishComplete
  \/ SidecarFinishIncomplete
  \/ SidecarResetForNextFire

Spec == Init /\ [][Next]_vars

ProgressSpec ==
  /\ Spec
  /\ WF_vars(CloseCapture)
  /\ WF_vars(DrainWriter)
  /\ WF_vars(SealCapture)
  /\ WF_vars(SidecarStartSave)
  /\ WF_vars(SidecarFinishComplete)
  /\ WF_vars(SidecarFinishIncomplete)

NoAppendAfterSeal ==
  /\ ~appendAfterSealFault
  /\ (storageSealed => activeWriters = 0)

NoDoubleFireOrDoubleArm == ~doubleFireFault

NoRearmWhileQuarantined == ~rearmQuarantinedFault

NoCompleteAfterInterruptedTrim ==
  /\ ~completeAfterTrimFault
  /\ (trimInterrupted => sidecarPhase # "Complete")

FireCountBounded == fires <= MaxFires

UniqueFireOutputPaths == nextFirePathId = fires + 1 /\ Cardinality(usedFirePathIds) = fires

TriggeredCaptureEventuallySettles ==
  /\ (phase = "Collecting" ~> phase = "Sealed")
  /\ (sidecarPhase = "Saving" ~> sidecarPhase \in {"Complete", "Incomplete"})

====
