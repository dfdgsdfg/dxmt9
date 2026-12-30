----------------------------- MODULE TracingTriggerSidecar -----------------------------
EXTENDS Naturals, TLC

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

VARIABLES
  phase,
  generation,
  quarantined,
  fires,
  storageSealed,
  activeWriters,
  sidecarPhase,
  trimInterrupted,
  doubleFireFault,
  rearmQuarantinedFault,
  completeAfterTrimFault,
  appendAfterSealFault

vars == <<
  phase, generation, quarantined, fires, storageSealed, activeWriters,
  sidecarPhase, trimInterrupted, doubleFireFault, rearmQuarantinedFault,
  completeAfterTrimFault, appendAfterSealFault
>>

Init ==
  /\ Mode \in Modes
  /\ phase = "Idle"
  /\ generation = 0
  /\ quarantined = FALSE
  /\ fires = 0
  /\ storageSealed = TRUE
  /\ activeWriters = 0
  /\ sidecarPhase = "Idle"
  /\ trimInterrupted = FALSE
  /\ doubleFireFault = FALSE
  /\ rearmQuarantinedFault = FALSE
  /\ completeAfterTrimFault = FALSE
  /\ appendAfterSealFault = FALSE

TypeOK ==
  /\ phase \in {"Idle", "Armed", "Collecting", "Closing", "Sealed"}
  /\ generation \in 0..MaxFires
  /\ quarantined \in BOOLEAN
  /\ fires \in 0..(MaxFires + 1)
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
  /\ UNCHANGED <<quarantined, fires, activeWriters, sidecarPhase,
                 trimInterrupted, doubleFireFault, rearmQuarantinedFault,
                 completeAfterTrimFault, appendAfterSealFault>>

FireTrigger ==
  /\ ((phase = "Armed" /\ fires < MaxFires) \/
      (Mode = "DoubleFire" /\ phase = "Collecting" /\ fires <= MaxFires))
  /\ doubleFireFault' = (doubleFireFault \/ (phase # "Armed"))
  /\ phase' = "Collecting"
  /\ fires' = fires + 1
  /\ activeWriters' = 1
  /\ UNCHANGED <<generation, quarantined, storageSealed, sidecarPhase,
                 trimInterrupted, rearmQuarantinedFault,
                 completeAfterTrimFault, appendAfterSealFault>>

AppendWhileCollecting ==
  /\ phase = "Collecting"
  /\ activeWriters = 1
  /\ appendAfterSealFault' = (appendAfterSealFault \/ storageSealed)
  /\ UNCHANGED <<phase, generation, quarantined, fires, storageSealed,
                 activeWriters, sidecarPhase, trimInterrupted,
                 doubleFireFault, rearmQuarantinedFault,
                 completeAfterTrimFault>>

CloseCapture ==
  /\ phase = "Collecting"
  /\ phase' = "Closing"
  /\ UNCHANGED <<generation, quarantined, fires, storageSealed, activeWriters,
                 sidecarPhase, trimInterrupted, doubleFireFault,
                 rearmQuarantinedFault, completeAfterTrimFault,
                 appendAfterSealFault>>

DrainWriter ==
  /\ phase = "Closing"
  /\ activeWriters = 1
  /\ activeWriters' = 0
  /\ UNCHANGED <<phase, generation, quarantined, fires, storageSealed,
                 sidecarPhase, trimInterrupted, doubleFireFault,
                 rearmQuarantinedFault, completeAfterTrimFault,
                 appendAfterSealFault>>

SealCapture ==
  /\ phase = "Closing"
  /\ activeWriters = 0
  /\ phase' = "Sealed"
  /\ storageSealed' = TRUE
  /\ UNCHANGED <<generation, quarantined, fires, activeWriters, sidecarPhase,
                 trimInterrupted, doubleFireFault, rearmQuarantinedFault,
                 completeAfterTrimFault, appendAfterSealFault>>

EnterQuarantine ==
  /\ phase = "Sealed"
  /\ ~quarantined
  /\ generation < MaxFires
  /\ quarantined' = TRUE
  /\ UNCHANGED <<phase, generation, fires, storageSealed, activeWriters,
                 sidecarPhase, trimInterrupted, doubleFireFault,
                 rearmQuarantinedFault, completeAfterTrimFault,
                 appendAfterSealFault>>

ClearQuarantine ==
  /\ quarantined
  /\ quarantined' = FALSE
  /\ UNCHANGED <<phase, generation, fires, storageSealed, activeWriters,
                 sidecarPhase, trimInterrupted, doubleFireFault,
                 rearmQuarantinedFault, completeAfterTrimFault,
                 appendAfterSealFault>>

RearmCapture ==
  /\ phase = "Sealed"
  /\ generation < MaxFires
  /\ activeWriters = 0
  /\ (~quarantined \/ Mode = "RearmWhileQuarantined")
  /\ rearmQuarantinedFault' = (rearmQuarantinedFault \/ quarantined)
  /\ phase' = "Armed"
  /\ generation' = generation + 1
  /\ storageSealed' = FALSE
  /\ UNCHANGED <<quarantined, fires, activeWriters, sidecarPhase,
                 trimInterrupted, doubleFireFault, completeAfterTrimFault,
                 appendAfterSealFault>>

SidecarArmWindow ==
  /\ sidecarPhase = "Idle"
  /\ phase \in {"Armed", "Collecting"}
  /\ sidecarPhase' = "ArmedWindow"
  /\ trimInterrupted' = FALSE
  /\ UNCHANGED <<phase, generation, quarantined, fires, storageSealed,
                 activeWriters, doubleFireFault, rearmQuarantinedFault,
                 completeAfterTrimFault, appendAfterSealFault>>

SidecarStartSave ==
  /\ sidecarPhase = "ArmedWindow"
  /\ sidecarPhase' = "Saving"
  /\ UNCHANGED <<phase, generation, quarantined, fires, storageSealed,
                 activeWriters, trimInterrupted, doubleFireFault,
                 rearmQuarantinedFault, completeAfterTrimFault,
                 appendAfterSealFault>>

SidecarInterruptTrim ==
  /\ sidecarPhase = "Saving"
  /\ ~trimInterrupted
  /\ trimInterrupted' = TRUE
  /\ UNCHANGED <<phase, generation, quarantined, fires, storageSealed,
                 activeWriters, sidecarPhase, doubleFireFault,
                 rearmQuarantinedFault, completeAfterTrimFault,
                 appendAfterSealFault>>

SidecarFinishComplete ==
  /\ sidecarPhase = "Saving"
  /\ (~trimInterrupted \/ Mode = "CompleteAfterInterruptedTrim")
  /\ completeAfterTrimFault' = (completeAfterTrimFault \/ trimInterrupted)
  /\ sidecarPhase' = "Complete"
  /\ UNCHANGED <<phase, generation, quarantined, fires, storageSealed,
                 activeWriters, trimInterrupted, doubleFireFault,
                 rearmQuarantinedFault, appendAfterSealFault>>

SidecarFinishIncomplete ==
  /\ sidecarPhase = "Saving"
  /\ trimInterrupted
  /\ sidecarPhase' = "Incomplete"
  /\ UNCHANGED <<phase, generation, quarantined, fires, storageSealed,
                 activeWriters, trimInterrupted, doubleFireFault,
                 rearmQuarantinedFault, completeAfterTrimFault,
                 appendAfterSealFault>>

Next ==
  \/ Arm
  \/ FireTrigger
  \/ AppendWhileCollecting
  \/ CloseCapture
  \/ DrainWriter
  \/ SealCapture
  \/ EnterQuarantine
  \/ ClearQuarantine
  \/ RearmCapture
  \/ SidecarArmWindow
  \/ SidecarStartSave
  \/ SidecarInterruptTrim
  \/ SidecarFinishComplete
  \/ SidecarFinishIncomplete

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

TriggeredCaptureEventuallySettles ==
  /\ (phase = "Collecting" ~> phase = "Sealed")
  /\ (sidecarPhase = "Saving" ~> sidecarPhase \in {"Complete", "Incomplete"})

====
