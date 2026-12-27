---- MODULE DeviceResetDrain_Proofs ----
(*
 * Unbounded TLAPS inductive safety proof for DeviceResetDrain.tla.
 * Proves that under ALLOW_PREMATURE_RECLAIM = FALSE and
 * ALLOW_STALE_EPOCH_DRAW = FALSE, all safety invariants hold for all
 * MAX_SEQ >= 2 and MAX_EPOCH >= 2.
 *
 * TLC continues to own ResetEventuallyCompletes and the two named negative
 * control configurations.
 *)
EXTENDS DeviceResetDrain, TLAPS

Safety ==
  /\ TypeOK
  /\ WaterlineOrder
  /\ NoPrematureResetReclaim
  /\ NoStaleEpochDrawAdmitted
  /\ IdleHasLiveBacking
  /\ EpochAdvancesEveryReset

IndInv ==
  /\ Safety
  /\ backingLastUsedSeq <= submittedSeq
  /\ resetPhase = "Draining" => backingAlive
  /\ resetPhase = "Reclaiming" => ~backingAlive
  /\ resetPhase \in {"Draining", "Reclaiming"} => epoch < MAX_EPOCH

LEMMA InitImpliesIndInv ==
  ASSUME MAX_SEQ \in Nat, MAX_SEQ >= 2,
         MAX_EPOCH \in Nat, MAX_EPOCH >= 2
  PROVE  Init => IndInv
<1> SUFFICES ASSUME Init PROVE IndInv
  OBVIOUS
<1>1. TypeOK
  <2>1. /\ epoch \in 1 .. MAX_EPOCH
        /\ submittedSeq \in 0 .. MAX_SEQ
        /\ completedSeq \in 0 .. MAX_SEQ
        /\ backingLastUsedSeq \in 0 .. MAX_SEQ
        /\ completedResets \in 0 .. (MAX_EPOCH - 1)
    BY DEF Init
  <2>2. resetPhase \in ResetPhases /\ lastAdmittedDrawPhase \in ResetPhases
    BY DEF Init, ResetPhases
  <2>3. backingAlive \in BOOLEAN
    BY Isa DEF Init
  <2>4. QED
    BY <2>1, <2>2, <2>3 DEF TypeOK
<1>2. QED
  BY <1>1 DEF Init, IndInv, Safety, ResetPhases,
              WaterlineOrder, NoPrematureResetReclaim,
              NoStaleEpochDrawAdmitted, IdleHasLiveBacking,
              EpochAdvancesEveryReset

LEMMA NextPreservesIndInv ==
  ASSUME ALLOW_PREMATURE_RECLAIM = FALSE,
         ALLOW_STALE_EPOCH_DRAW = FALSE,
         MAX_SEQ \in Nat, MAX_SEQ >= 2,
         MAX_EPOCH \in Nat, MAX_EPOCH >= 2
  PROVE  IndInv /\ [Next]_vars => IndInv'
<1> SUFFICES ASSUME IndInv, [Next]_vars
             PROVE  IndInv'
  OBVIOUS
<1>1. CASE AdmitDraw
  BY <1>1 DEF AdmitDraw, IndInv, Safety, TypeOK, ResetPhases,
              WaterlineOrder, NoPrematureResetReclaim,
              NoStaleEpochDrawAdmitted, IdleHasLiveBacking,
              EpochAdvancesEveryReset
<1>2. CASE GpuComplete
  BY <1>2 DEF GpuComplete, IndInv, Safety, TypeOK, ResetPhases,
              WaterlineOrder, NoPrematureResetReclaim,
              NoStaleEpochDrawAdmitted, IdleHasLiveBacking,
              EpochAdvancesEveryReset
<1>3. CASE BeginReset
  BY <1>3 DEF BeginReset, IndInv, Safety, TypeOK, ResetPhases,
              WaterlineOrder, NoPrematureResetReclaim,
              NoStaleEpochDrawAdmitted, IdleHasLiveBacking,
              EpochAdvancesEveryReset
<1>4. CASE ReclaimOldBacking
  <2>1a. /\ epoch' \in 1 .. MAX_EPOCH
         /\ completedResets' \in 0 .. (MAX_EPOCH - 1)
         /\ submittedSeq' \in 0 .. MAX_SEQ
         /\ completedSeq' \in 0 .. MAX_SEQ
         /\ backingLastUsedSeq' \in 0 .. MAX_SEQ
    BY <1>4 DEF ReclaimOldBacking, IndInv, Safety, TypeOK
  <2>1b. resetPhase' \in ResetPhases /\ lastAdmittedDrawPhase' \in ResetPhases /\ backingAlive' \in BOOLEAN
    BY <1>4, Isa DEF ReclaimOldBacking, IndInv, Safety, TypeOK, ResetPhases
  <2>1. TypeOK'
    BY <2>1a, <2>1b DEF TypeOK
  <2>2. WaterlineOrder' /\ NoPrematureResetReclaim' /\ NoStaleEpochDrawAdmitted'
    BY <1>4 DEF ReclaimOldBacking, IndInv, Safety, TypeOK,
                WaterlineOrder, NoPrematureResetReclaim, NoStaleEpochDrawAdmitted
  <2>3. IdleHasLiveBacking' /\ EpochAdvancesEveryReset'
    BY <1>4 DEF ReclaimOldBacking, IndInv, Safety, TypeOK,
                IdleHasLiveBacking, EpochAdvancesEveryReset
  <2>4. QED
    BY <1>4, <2>1, <2>2, <2>3 DEF ReclaimOldBacking, IndInv, Safety
<1>5. CASE PublishResetEpoch
  <2>1a. /\ epoch' \in 1 .. MAX_EPOCH
         /\ completedResets' \in 0 .. (MAX_EPOCH - 1)
         /\ submittedSeq' \in 0 .. MAX_SEQ
         /\ completedSeq' \in 0 .. MAX_SEQ
         /\ backingLastUsedSeq' \in 0 .. MAX_SEQ
    BY <1>5 DEF PublishResetEpoch, IndInv, Safety, TypeOK, EpochAdvancesEveryReset
  <2>1b. resetPhase' \in ResetPhases /\ lastAdmittedDrawPhase' \in ResetPhases /\ backingAlive' \in BOOLEAN
    BY <1>5, Isa DEF PublishResetEpoch, IndInv, Safety, TypeOK, ResetPhases
  <2>1. TypeOK'
    BY <2>1a, <2>1b DEF TypeOK
  <2>2. WaterlineOrder' /\ NoPrematureResetReclaim' /\ NoStaleEpochDrawAdmitted'
    BY <1>5 DEF PublishResetEpoch, IndInv, Safety, TypeOK,
                WaterlineOrder, NoPrematureResetReclaim, NoStaleEpochDrawAdmitted
  <2>3. IdleHasLiveBacking' /\ EpochAdvancesEveryReset'
    BY <1>5 DEF PublishResetEpoch, IndInv, Safety, TypeOK,
                IdleHasLiveBacking, EpochAdvancesEveryReset
  <2>4. QED
    BY <1>5, <2>1, <2>2, <2>3 DEF PublishResetEpoch, IndInv, Safety, WaterlineOrder
<1>6. CASE Stutter
  BY <1>6 DEF Stutter, vars, IndInv, Safety, TypeOK, ResetPhases,
              WaterlineOrder, NoPrematureResetReclaim,
              NoStaleEpochDrawAdmitted, IdleHasLiveBacking,
              EpochAdvancesEveryReset
<1>7. CASE UNCHANGED vars
  BY <1>7 DEF vars, IndInv, Safety, TypeOK, ResetPhases,
              WaterlineOrder, NoPrematureResetReclaim,
              NoStaleEpochDrawAdmitted, IdleHasLiveBacking,
              EpochAdvancesEveryReset
<1>8. QED
  BY <1>1, <1>2, <1>3, <1>4, <1>5, <1>6, <1>7 DEF Next

THEOREM NormalSafety ==
  ASSUME ALLOW_PREMATURE_RECLAIM = FALSE,
         ALLOW_STALE_EPOCH_DRAW = FALSE,
         MAX_SEQ \in Nat, MAX_SEQ >= 2,
         MAX_EPOCH \in Nat, MAX_EPOCH >= 2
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
