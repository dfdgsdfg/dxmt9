---- MODULE DirectWireFailStopRecovery ----
EXTENDS Naturals, TLC

\* Formal safety and liveness model for fail-stop recovery (`F6`):
\*   CommandQueue::recoverDirectEncodeQueueFromFailStop +
\*   DirectEncodeQueue::resetAfterFailStop +
\*   prepareDeviceForReset (`src/d3d9/provider/device_c_state.cpp`).
\*
\* Sequence modeled:
\*   pre-fail-stop work -> TriggerFailStop -> JoinWorker -> GPU drain ->
\*   SyncWaterlines -> ResetQueueAndRings (advances deviceEpoch) ->
\*   RestartWorker -> post-recovery admission/submit/GPU completion.
\*
\* All invariants are state-derived (zero fault-only flags).

CONSTANT Mode
ASSUME Mode \in {"Normal", "RestartBeforeRingReset", "SkipGpuDrain", "SkipWaterlineSync", "AdoptBeforeRecover"}

MaxSeq == 3

RecoveryPhases == {"Active", "Joining", "Draining", "WaterlinesSynced", "Resetting", "Recovered"}
WsiStates == {"OldBound", "CandidateAdopted", "RestoredOld", "Unbound"}
CoreResetOutcomes == {"None", "Ok", "Failed"}

VARIABLES
  deviceEpoch,
  recoveryPhase,
  recoveryStarted,
  failStop,
  workerRunning,
  ringResetDone,
  waterlinesSynced,
  wsiState,
  coreResetOutcome,
  adoptBlocked,
  admittedSeq,
  gpuSubmittedSeq,
  gpuCompletedSeq,
  completedSeq,
  postRecoveryAdmittedSeq,
  postRecoveryCompleted

vars == <<
  deviceEpoch, recoveryPhase, recoveryStarted, failStop, workerRunning,
  ringResetDone, waterlinesSynced, wsiState, coreResetOutcome, adoptBlocked,
  admittedSeq, gpuSubmittedSeq, gpuCompletedSeq, completedSeq,
  postRecoveryAdmittedSeq, postRecoveryCompleted
>>

Init ==
  /\ deviceEpoch = 1
  /\ recoveryPhase = "Active"
  /\ recoveryStarted = FALSE
  /\ failStop = FALSE
  /\ workerRunning = TRUE
  /\ ringResetDone = FALSE
  /\ waterlinesSynced = FALSE
  /\ wsiState = "OldBound"
  /\ coreResetOutcome = "None"
  /\ adoptBlocked = FALSE
  /\ admittedSeq = 0
  /\ gpuSubmittedSeq = 0
  /\ gpuCompletedSeq = 0
  /\ completedSeq = 0
  /\ postRecoveryAdmittedSeq = 0
  /\ postRecoveryCompleted = FALSE

TypeOK ==
  /\ deviceEpoch \in 1..2
  /\ recoveryPhase \in RecoveryPhases
  /\ recoveryStarted \in BOOLEAN
  /\ failStop \in BOOLEAN
  /\ workerRunning \in BOOLEAN
  /\ ringResetDone \in BOOLEAN
  /\ waterlinesSynced \in BOOLEAN
  /\ wsiState \in WsiStates
  /\ coreResetOutcome \in CoreResetOutcomes
  /\ adoptBlocked \in BOOLEAN
  /\ admittedSeq \in 0..MaxSeq
  /\ gpuSubmittedSeq \in 0..MaxSeq
  /\ gpuCompletedSeq \in 0..MaxSeq
  /\ completedSeq \in 0..MaxSeq
  /\ postRecoveryAdmittedSeq \in 0..MaxSeq
  /\ postRecoveryCompleted \in BOOLEAN

AdmitPreFailStop ==
  /\ recoveryPhase = "Active"
  /\ ~failStop
  /\ admittedSeq < MaxSeq - 1
  /\ admittedSeq' = admittedSeq + 1
  /\ UNCHANGED <<deviceEpoch, recoveryPhase, recoveryStarted, failStop,
                 workerRunning, ringResetDone, waterlinesSynced,
                 wsiState, coreResetOutcome, adoptBlocked,
                 gpuSubmittedSeq, gpuCompletedSeq, completedSeq,
                 postRecoveryAdmittedSeq, postRecoveryCompleted>>

SubmitToGpu ==
  /\ workerRunning
  /\ ~failStop
  /\ gpuSubmittedSeq < admittedSeq
  /\ gpuSubmittedSeq' = gpuSubmittedSeq + 1
  /\ UNCHANGED <<deviceEpoch, recoveryPhase, recoveryStarted, failStop,
                 workerRunning, ringResetDone, waterlinesSynced,
                 wsiState, coreResetOutcome, adoptBlocked, admittedSeq,
                 gpuCompletedSeq, completedSeq, postRecoveryAdmittedSeq,
                 postRecoveryCompleted>>

GpuComplete ==
  /\ gpuCompletedSeq < gpuSubmittedSeq
  /\ gpuCompletedSeq' = gpuCompletedSeq + 1
  /\ completedSeq' = IF ~failStop /\ gpuCompletedSeq + 1 > completedSeq
                     THEN gpuCompletedSeq + 1
                     ELSE completedSeq
  /\ postRecoveryCompleted' = (postRecoveryCompleted \/
                               (recoveryPhase = "Recovered" /\
                                postRecoveryAdmittedSeq > 0 /\
                                gpuCompletedSeq + 1 >= postRecoveryAdmittedSeq))
  /\ UNCHANGED <<deviceEpoch, recoveryPhase, recoveryStarted, failStop,
                 workerRunning, ringResetDone, waterlinesSynced,
                 wsiState, coreResetOutcome, adoptBlocked, admittedSeq,
                 gpuSubmittedSeq, postRecoveryAdmittedSeq>>

TriggerFailStop ==
  /\ recoveryPhase = "Active"
  /\ ~failStop
  /\ admittedSeq > 0
  /\ failStop' = TRUE
  /\ recoveryStarted' = TRUE
  /\ recoveryPhase' = "Joining"
  /\ UNCHANGED <<deviceEpoch, workerRunning, ringResetDone, waterlinesSynced,
                 wsiState, coreResetOutcome, adoptBlocked,
                 admittedSeq, gpuSubmittedSeq, gpuCompletedSeq, completedSeq,
                 postRecoveryAdmittedSeq, postRecoveryCompleted>>

JoinWorker ==
  /\ recoveryPhase = "Joining"
  /\ workerRunning
  /\ ~adoptBlocked
  /\ workerRunning' = FALSE
  /\ recoveryPhase' = "Draining"
  /\ UNCHANGED <<deviceEpoch, recoveryStarted, failStop, ringResetDone,
                 waterlinesSynced, wsiState, coreResetOutcome, adoptBlocked,
                 admittedSeq, gpuSubmittedSeq,
                 gpuCompletedSeq, completedSeq, postRecoveryAdmittedSeq,
                 postRecoveryCompleted>>

SyncWaterlines ==
  /\ recoveryPhase = "Draining"
  /\ ~workerRunning
  /\ (gpuCompletedSeq = gpuSubmittedSeq \/ Mode = "SkipGpuDrain")
  /\ waterlinesSynced' = TRUE
  /\ completedSeq' = IF Mode = "SkipWaterlineSync" THEN completedSeq ELSE admittedSeq
  /\ recoveryPhase' = "WaterlinesSynced"
  /\ UNCHANGED <<deviceEpoch, recoveryStarted, failStop, workerRunning,
                 ringResetDone, wsiState, coreResetOutcome, adoptBlocked,
                 admittedSeq, gpuSubmittedSeq, gpuCompletedSeq,
                 postRecoveryAdmittedSeq, postRecoveryCompleted>>

ResetQueueAndRings ==
  /\ recoveryPhase = "WaterlinesSynced"
  /\ ~workerRunning
  /\ ringResetDone' = TRUE
  /\ failStop' = FALSE
  /\ deviceEpoch' = 2
  /\ gpuSubmittedSeq' = admittedSeq
  /\ gpuCompletedSeq' = admittedSeq
  /\ completedSeq' = admittedSeq
  /\ recoveryPhase' = "Resetting"
  /\ UNCHANGED <<recoveryStarted, workerRunning, waterlinesSynced,
                 wsiState, coreResetOutcome, adoptBlocked,
                 admittedSeq, postRecoveryAdmittedSeq, postRecoveryCompleted>>

RestartWorker ==
  /\ ~workerRunning
  /\ \/ (recoveryPhase = "Resetting" /\ ringResetDone)
     \/ (Mode = "RestartBeforeRingReset" /\ recoveryPhase \in {"Draining", "WaterlinesSynced"})
  /\ workerRunning' = TRUE
  /\ recoveryPhase' = "Recovered"
  /\ UNCHANGED <<deviceEpoch, recoveryStarted, failStop, ringResetDone,
                 waterlinesSynced, wsiState, coreResetOutcome, adoptBlocked,
                 admittedSeq, gpuSubmittedSeq,
                 gpuCompletedSeq, completedSeq, postRecoveryAdmittedSeq,
                 postRecoveryCompleted>>

AdoptWsiCandidate ==
  \/ /\ Mode = "AdoptBeforeRecover"
     /\ recoveryPhase = "Joining"
     /\ failStop
     /\ ~adoptBlocked
     /\ adoptBlocked' = TRUE
     /\ UNCHANGED <<deviceEpoch, recoveryPhase, recoveryStarted, failStop,
                    workerRunning, ringResetDone, waterlinesSynced,
                    wsiState, coreResetOutcome,
                    admittedSeq, gpuSubmittedSeq, gpuCompletedSeq, completedSeq,
                    postRecoveryAdmittedSeq, postRecoveryCompleted>>
  \/ /\ recoveryPhase = "Recovered"
     /\ ~failStop
     /\ ringResetDone
     /\ wsiState \in {"OldBound", "RestoredOld"}
     /\ wsiState' = "CandidateAdopted"
     /\ coreResetOutcome' = "None"
     /\ UNCHANGED <<deviceEpoch, recoveryPhase, recoveryStarted, failStop,
                    workerRunning, ringResetDone, waterlinesSynced, adoptBlocked,
                    admittedSeq, gpuSubmittedSeq, gpuCompletedSeq, completedSeq,
                    postRecoveryAdmittedSeq, postRecoveryCompleted>>

CoreResetOk ==
  /\ recoveryPhase = "Recovered"
  /\ wsiState = "CandidateAdopted"
  /\ coreResetOutcome = "None"
  /\ coreResetOutcome' = "Ok"
  /\ UNCHANGED <<deviceEpoch, recoveryPhase, recoveryStarted, failStop,
                 workerRunning, ringResetDone, waterlinesSynced,
                 wsiState, adoptBlocked,
                 admittedSeq, gpuSubmittedSeq, gpuCompletedSeq, completedSeq,
                 postRecoveryAdmittedSeq, postRecoveryCompleted>>

CoreResetFail ==
  /\ recoveryPhase = "Recovered"
  /\ wsiState = "CandidateAdopted"
  /\ coreResetOutcome = "None"
  /\ coreResetOutcome' = "Failed"
  /\ UNCHANGED <<deviceEpoch, recoveryPhase, recoveryStarted, failStop,
                 workerRunning, ringResetDone, waterlinesSynced,
                 wsiState, adoptBlocked,
                 admittedSeq, gpuSubmittedSeq, gpuCompletedSeq, completedSeq,
                 postRecoveryAdmittedSeq, postRecoveryCompleted>>

RestoreOldBinding ==
  /\ recoveryPhase = "Recovered"
  /\ wsiState = "CandidateAdopted"
  /\ coreResetOutcome = "Failed"
  /\ wsiState' = "RestoredOld"
  /\ coreResetOutcome' = "None"
  /\ UNCHANGED <<deviceEpoch, recoveryPhase, recoveryStarted, failStop,
                 workerRunning, ringResetDone, waterlinesSynced, adoptBlocked,
                 admittedSeq, gpuSubmittedSeq, gpuCompletedSeq, completedSeq,
                 postRecoveryAdmittedSeq, postRecoveryCompleted>>

AdmitPostRecovery ==
  /\ recoveryPhase = "Recovered"
  /\ ~failStop
  /\ wsiState = "CandidateAdopted"
  /\ coreResetOutcome = "Ok"
  /\ postRecoveryAdmittedSeq = 0
  /\ admittedSeq < MaxSeq
  /\ LET nextSeq == admittedSeq + 1 IN
     /\ admittedSeq' = nextSeq
     /\ postRecoveryAdmittedSeq' = nextSeq
  /\ UNCHANGED <<deviceEpoch, recoveryPhase, recoveryStarted, failStop,
                 workerRunning, ringResetDone, waterlinesSynced,
                 wsiState, coreResetOutcome, adoptBlocked,
                 gpuSubmittedSeq, gpuCompletedSeq, completedSeq,
                 postRecoveryCompleted>>

Done ==
  /\ postRecoveryCompleted
  /\ UNCHANGED vars

Next ==
  \/ AdmitPreFailStop
  \/ SubmitToGpu
  \/ GpuComplete
  \/ TriggerFailStop
  \/ JoinWorker
  \/ SyncWaterlines
  \/ ResetQueueAndRings
  \/ RestartWorker
  \/ AdoptWsiCandidate
  \/ CoreResetOk
  \/ CoreResetFail
  \/ RestoreOldBinding
  \/ AdmitPostRecovery
  \/ Done

Spec == Init /\ [][Next]_vars

NoRestartBeforeRingReset ==
  (recoveryPhase = "Recovered" \/
   (workerRunning /\ recoveryPhase \in {"Draining", "WaterlinesSynced", "Resetting"})) =>
    ringResetDone

NoResetWithUndrainedGpu ==
  (recoveryPhase \in {"WaterlinesSynced", "Resetting"}) => (gpuCompletedSeq = gpuSubmittedSeq)

WaterlineOrder ==
  /\ gpuCompletedSeq <= gpuSubmittedSeq
  /\ completedSeq <= admittedSeq

EpochAdvancesOnRecovery ==
  (recoveryPhase = "Recovered") => (deviceEpoch >= 2)

WaterlinesSyncedMatchesAdmitted ==
  (recoveryPhase = "WaterlinesSynced") => (completedSeq = admittedSeq)

ResetSynchronizesGpuWaterlines ==
  (recoveryPhase = "Resetting") =>
    (completedSeq = admittedSeq /\ gpuSubmittedSeq = admittedSeq /\ gpuCompletedSeq = admittedSeq)

NoAdoptWhileFailStopped ==
  (wsiState = "CandidateAdopted") => (~failStop /\ ringResetDone)

Safety ==
  /\ TypeOK
  /\ NoRestartBeforeRingReset
  /\ NoResetWithUndrainedGpu
  /\ WaterlineOrder
  /\ EpochAdvancesOnRecovery
  /\ WaterlinesSyncedMatchesAdmitted
  /\ ResetSynchronizesGpuWaterlines
  /\ NoAdoptWhileFailStopped

FairSpec ==
  /\ Spec
  /\ WF_vars(JoinWorker)
  /\ WF_vars(GpuComplete)
  /\ WF_vars(SyncWaterlines)
  /\ WF_vars(ResetQueueAndRings)
  /\ WF_vars(RestartWorker)
  /\ WF_vars(AdoptWsiCandidate)
  /\ SF_vars(CoreResetOk)
  /\ WF_vars(RestoreOldBinding)
  /\ WF_vars(AdmitPostRecovery)
  /\ WF_vars(SubmitToGpu)

FailStopEventuallyRecovers ==
  failStop ~> (recoveryPhase = "Recovered" /\ ~failStop /\ workerRunning)

PostRecoveryWorkEventuallyCompletes ==
  (recoveryPhase = "Recovered") ~> postRecoveryCompleted

====
