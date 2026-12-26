---- MODULE ResourceLifetime_Proofs ----
(*
 * Unbounded TLAPS inductive safety proof for ResourceLifetime.tla.
 * Proves that under Implementation = "Retained", all five safety invariants
 * hold for every non-empty Resources set and every MAX_SEQID \in Nat \ {0}.
 *
 * TLC continues to own bounded liveness properties and the Bare-handle
 * counterexample configuration.
 *)
EXTENDS ResourceLifetime, TLAPS

Safety ==
  /\ TypeOK
  /\ NoUseAfterFree
  /\ PrematureFreeImpossible
  /\ InitializerReferenceSafety
  /\ MetalReleaseAfterAllOwners

IndInv == Safety

LEMMA InitImpliesIndInv ==
  Init => IndInv
BY DEF Init, IndInv, Safety, TypeOK, ResourceStates, InitializerStates,
       NoUseAfterFree, PrematureFreeImpossible,
       InitializerReferenceSafety, MetalReleaseAfterAllOwners

LEMMA NextPreservesIndInv ==
  ASSUME Implementation = "Retained"
  PROVE  IndInv /\ [Next]_vars => IndInv'
<1> SUFFICES ASSUME IndInv, [Next]_vars
             PROVE  IndInv'
  OBVIOUS
<1>1. CASE CommitChunk
  BY <1>1 DEF IndInv, Safety, TypeOK, CommitChunk,
              NoUseAfterFree, PrematureFreeImpossible,
              InitializerReferenceSafety, MetalReleaseAfterAllOwners
<1>2. CASE DrainCommit
  BY <1>2 DEF IndInv, Safety, TypeOK, DrainCommit,
              NoUseAfterFree, PrematureFreeImpossible,
              InitializerReferenceSafety, MetalReleaseAfterAllOwners
<1>3. CASE GPUComplete
  BY <1>3 DEF IndInv, Safety, TypeOK, GPUComplete,
              NoUseAfterFree, PrematureFreeImpossible,
              InitializerReferenceSafety, MetalReleaseAfterAllOwners
<1>4. CASE \E r \in Resources :
             \/ UseResource(r)
             \/ StageInitializerUpload(r)
             \/ SubmitInitializerUpload(r)
             \/ SettleInitializerUpload(r)
             \/ AbortInitializerUpload(r)
             \/ DestroyResource(r)
             \/ FreeResource(r)
             \/ ReleaseMetalObject(r)
  <2> PICK r \in Resources :
        \/ UseResource(r)
        \/ StageInitializerUpload(r)
        \/ SubmitInitializerUpload(r)
        \/ SettleInitializerUpload(r)
        \/ AbortInitializerUpload(r)
        \/ DestroyResource(r)
        \/ FreeResource(r)
        \/ ReleaseMetalObject(r)
    BY <1>4
  <2>1. CASE UseResource(r)
    BY <2>1 DEF IndInv, Safety, TypeOK, ResourceStates, InitializerStates,
                UseResource, NoUseAfterFree, PrematureFreeImpossible,
                InitializerReferenceSafety, MetalReleaseAfterAllOwners
  <2>2. CASE StageInitializerUpload(r)
    BY <2>2 DEF IndInv, Safety, TypeOK, ResourceStates, InitializerStates,
                StageInitializerUpload, NoUseAfterFree, PrematureFreeImpossible,
                InitializerReferenceSafety, MetalReleaseAfterAllOwners
  <2>3. CASE SubmitInitializerUpload(r)
    BY <2>3 DEF IndInv, Safety, TypeOK, ResourceStates, InitializerStates,
                SubmitInitializerUpload, NoUseAfterFree, PrematureFreeImpossible,
                InitializerReferenceSafety, MetalReleaseAfterAllOwners
  <2>4. CASE SettleInitializerUpload(r)
    BY <2>4 DEF IndInv, Safety, TypeOK, ResourceStates, InitializerStates,
                SettleInitializerUpload, NoUseAfterFree, PrematureFreeImpossible,
                InitializerReferenceSafety, MetalReleaseAfterAllOwners
  <2>5. CASE AbortInitializerUpload(r)
    BY <2>5 DEF IndInv, Safety, TypeOK, ResourceStates, InitializerStates,
                AbortInitializerUpload, NoUseAfterFree, PrematureFreeImpossible,
                InitializerReferenceSafety, MetalReleaseAfterAllOwners
  <2>6. CASE DestroyResource(r)
    BY <2>6 DEF IndInv, Safety, TypeOK, ResourceStates, InitializerStates,
                DestroyResource, NoUseAfterFree, PrematureFreeImpossible,
                InitializerReferenceSafety, MetalReleaseAfterAllOwners
  <2>7. CASE FreeResource(r)
    BY <2>7 DEF IndInv, Safety, TypeOK, ResourceStates, InitializerStates,
                FreeResource, NoUseAfterFree, PrematureFreeImpossible,
                InitializerReferenceSafety, MetalReleaseAfterAllOwners
  <2>8. CASE ReleaseMetalObject(r)
    BY <2>8 DEF IndInv, Safety, TypeOK, ResourceStates, InitializerStates,
                ReleaseMetalObject, NoUseAfterFree, PrematureFreeImpossible,
                InitializerReferenceSafety, MetalReleaseAfterAllOwners
  <2>9. QED
    BY <2>1, <2>2, <2>3, <2>4, <2>5, <2>6, <2>7, <2>8
<1>5. CASE UNCHANGED vars
  BY <1>5 DEF vars, IndInv, Safety, TypeOK,
              NoUseAfterFree, PrematureFreeImpossible,
              InitializerReferenceSafety, MetalReleaseAfterAllOwners
<1>6. QED
  BY <1>1, <1>2, <1>3, <1>4, <1>5 DEF Next

THEOREM RetainedSafety ==
  ASSUME Implementation = "Retained"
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
