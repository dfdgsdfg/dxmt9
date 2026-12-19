---- MODULE DeviceResetDrain ----
(*
 * dxmt9 Device Reset In-Flight Drain & Epoch Publication - TLA+ Specification
 *
 * Formal obligation: F-CORE-2.3 (complementary temporal model to Lean 4
 * `Dxmt9Semantics.DeviceLifecycle`, F-CORE-2.1..2.2; traceability R-CORE-2.3,
 * R-CORE-2.8, R-CORE-4.3).
 *
 * Models the concurrent interaction between draw submission, GPU sequence-ID
 * completion, and device Reset()/ResetEx():
 *   1. BeginReset pauses draw admission and enters Draining.
 *   2. ReclaimOldBacking may retire the old implicit swapchain/default-pool
 *      backing strictly after `completedSeq >= backingLastUsedSeq`.
 *   3. PublishResetEpoch installs the new backing, strictly advances `epoch`,
 *      and resumes draw admission in Idle.
 *
 * Named negative controls:
 *   - ALLOW_PREMATURE_RECLAIM = TRUE  -> violates NoPrematureResetReclaim
 *   - ALLOW_STALE_EPOCH_DRAW  = TRUE  -> violates NoStaleEpochDrawAdmitted
 *
 * Bounds (cfg): MAX_SEQ = 3, MAX_EPOCH = 3 (production uses uint64_t seqId and
 * monotonic uint64_t device epoch; bounded exploration proves protocol safety
 * across multi-reset wrapless transitions without claiming hardware memory
 * ordering or Metal driver internals).
 *)

EXTENDS Naturals

CONSTANTS
  MAX_SEQ,
  MAX_EPOCH,
  ALLOW_PREMATURE_RECLAIM,
  ALLOW_STALE_EPOCH_DRAW

ASSUME MAX_SEQ \in Nat /\ MAX_SEQ >= 2
ASSUME MAX_EPOCH \in Nat /\ MAX_EPOCH >= 2
ASSUME ALLOW_PREMATURE_RECLAIM \in BOOLEAN
ASSUME ALLOW_STALE_EPOCH_DRAW \in BOOLEAN

ResetPhases == {"Idle", "Draining", "Reclaiming"}

VARIABLES
  epoch,
  resetPhase,
  submittedSeq,
  completedSeq,
  backingLastUsedSeq,
  backingAlive,
  reclaimedWhileInUse,
  staleDrawAdmitted

vars ==
  << epoch,
     resetPhase,
     submittedSeq,
     completedSeq,
     backingLastUsedSeq,
     backingAlive,
     reclaimedWhileInUse,
     staleDrawAdmitted >>

Init ==
  /\ epoch = 1
  /\ resetPhase = "Idle"
  /\ submittedSeq = 0
  /\ completedSeq = 0
  /\ backingLastUsedSeq = 0
  /\ backingAlive = TRUE
  /\ reclaimedWhileInUse = FALSE
  /\ staleDrawAdmitted = FALSE

AdmitDraw ==
  /\ resetPhase = "Idle"
  /\ backingAlive
  /\ submittedSeq < MAX_SEQ
  /\ submittedSeq' = submittedSeq + 1
  /\ backingLastUsedSeq' = submittedSeq + 1
  /\ UNCHANGED << epoch, resetPhase, completedSeq, backingAlive,
                  reclaimedWhileInUse, staleDrawAdmitted >>

BuggyAdmitStaleEpochDraw ==
  /\ ALLOW_STALE_EPOCH_DRAW
  /\ resetPhase # "Idle"
  /\ submittedSeq < MAX_SEQ
  /\ submittedSeq' = submittedSeq + 1
  /\ staleDrawAdmitted' = TRUE
  /\ UNCHANGED << epoch, resetPhase, completedSeq, backingLastUsedSeq,
                  backingAlive, reclaimedWhileInUse >>

GpuComplete ==
  /\ completedSeq < submittedSeq
  /\ completedSeq' = completedSeq + 1
  /\ UNCHANGED << epoch, resetPhase, submittedSeq, backingLastUsedSeq,
                  backingAlive, reclaimedWhileInUse, staleDrawAdmitted >>

BeginReset ==
  /\ resetPhase = "Idle"
  /\ epoch < MAX_EPOCH
  /\ resetPhase' = "Draining"
  /\ UNCHANGED << epoch, submittedSeq, completedSeq, backingLastUsedSeq,
                  backingAlive, reclaimedWhileInUse, staleDrawAdmitted >>

ReclaimOldBacking ==
  /\ resetPhase = "Draining"
  /\ backingAlive
  /\ (ALLOW_PREMATURE_RECLAIM \/ completedSeq >= backingLastUsedSeq)
  /\ backingAlive' = FALSE
  /\ resetPhase' = "Reclaiming"
  /\ reclaimedWhileInUse' = (reclaimedWhileInUse \/ (completedSeq < backingLastUsedSeq))
  /\ UNCHANGED << epoch, submittedSeq, completedSeq, backingLastUsedSeq,
                  staleDrawAdmitted >>

PublishResetEpoch ==
  /\ resetPhase = "Reclaiming"
  /\ ~backingAlive
  /\ epoch < MAX_EPOCH
  /\ epoch' = epoch + 1
  /\ backingAlive' = TRUE
  /\ backingLastUsedSeq' = completedSeq
  /\ resetPhase' = "Idle"
  /\ UNCHANGED << submittedSeq, completedSeq, reclaimedWhileInUse,
                  staleDrawAdmitted >>

Stutter ==
  UNCHANGED vars

Next ==
  \/ AdmitDraw
  \/ BuggyAdmitStaleEpochDraw
  \/ GpuComplete
  \/ BeginReset
  \/ ReclaimOldBacking
  \/ PublishResetEpoch
  \/ Stutter

Spec ==
  Init /\ [][Next]_vars

TypeOK ==
  /\ epoch \in 1 .. MAX_EPOCH
  /\ resetPhase \in ResetPhases
  /\ submittedSeq \in 0 .. MAX_SEQ
  /\ completedSeq \in 0 .. MAX_SEQ
  /\ backingLastUsedSeq \in 0 .. MAX_SEQ
  /\ backingAlive \in BOOLEAN
  /\ reclaimedWhileInUse \in BOOLEAN
  /\ staleDrawAdmitted \in BOOLEAN

WaterlineOrder ==
  completedSeq <= submittedSeq

NoPrematureResetReclaim ==
  ~reclaimedWhileInUse

NoStaleEpochDrawAdmitted ==
  ~staleDrawAdmitted

IdleHasLiveBacking ==
  resetPhase = "Idle" => backingAlive

FairSpec ==
  /\ Spec
  /\ WF_vars(GpuComplete)
  /\ WF_vars(ReclaimOldBacking)
  /\ WF_vars(PublishResetEpoch)

StalledDrainSpec ==
  /\ Spec
  /\ WF_vars(ReclaimOldBacking)
  /\ WF_vars(PublishResetEpoch)

ResetEventuallyCompletes ==
  (resetPhase = "Draining") ~> (resetPhase = "Idle")

====
