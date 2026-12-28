---- MODULE PeDualVtableDispatch ----
EXTENDS Naturals, FiniteSets

\* Bounded temporal safety & liveness model for F-REC-1.6:
\* Construction-time immutable ST/MT dual-vtable dispatch paired with
\* monotonic single-line PeVtableRegistry publication.
\*
\* At device creation, the object's vtable pointer is fixed once to match
\* mode ("ST" -> "stVtable", "MT" -> "mtVtable"). Child vtable slots in
\* PeVtableRegistry transition monotonically from 0 (unpublished) to a single
\* immutable address (> 0).
\*
\* Negative controls inject:
\*   1. AllowStVtableOnMt: constructs an MT device with stVtable, violating
\*      MutualExclusionInCore when two threads enter concurrently.
\*   2. AllowRuntimeVtableSwap: allows swapping a live device's vptr after
\*      construction, violating VtableImmutableAndMatchesMode.

CONSTANTS
  AllowStVtableOnMt,
  AllowRuntimeVtableSwap

Threads == {"render", "loader"}

VARIABLES
  mode,
  createdVtable,
  vtable,
  registrySlot,
  pc,
  recLock,
  coreActive

vars == <<mode, createdVtable, vtable, registrySlot, pc, recLock, coreActive>>

ActiveThreads ==
  IF mode = "ST" THEN {"render"} ELSE Threads

ExpectedVtable(m) ==
  IF m = "ST" THEN "stVtable" ELSE "mtVtable"

TypeOK ==
  /\ mode \in {"ST", "MT"}
  /\ createdVtable \in {"stVtable", "mtVtable"}
  /\ vtable \in {"stVtable", "mtVtable"}
  /\ registrySlot \in {0, 1}
  /\ pc \in [Threads -> {"idle", "core"}]
  /\ recLock \in (Threads \cup {"none"})
  /\ coreActive \in [Threads -> BOOLEAN]

Init ==
  /\ mode \in {"ST", "MT"}
  /\ IF AllowStVtableOnMt
     THEN vtable \in {"stVtable", "mtVtable"}
     ELSE vtable = ExpectedVtable(mode)
  /\ createdVtable = vtable
  /\ registrySlot = 0
  /\ pc = [t \in Threads |-> "idle"]
  /\ recLock = "none"
  /\ coreActive = [t \in Threads |-> FALSE]

\* Monotonic single-slot publication in PeVtableRegistry.
PublishSlot ==
  /\ registrySlot = 0
  /\ registrySlot' = 1
  /\ UNCHANGED <<mode, createdVtable, vtable, pc, recLock, coreActive>>

\* Device call dispatched through stVtable (zero lock acquisition).
StartSt(t) ==
  /\ t \in ActiveThreads
  /\ vtable = "stVtable"
  /\ pc[t] = "idle"
  /\ pc' = [pc EXCEPT ![t] = "core"]
  /\ coreActive' = [coreActive EXCEPT ![t] = TRUE]
  /\ UNCHANGED <<mode, createdVtable, vtable, registrySlot, recLock>>

FinishSt(t) ==
  /\ vtable = "stVtable"
  /\ pc[t] = "core"
  /\ pc' = [pc EXCEPT ![t] = "idle"]
  /\ coreActive' = [coreActive EXCEPT ![t] = FALSE]
  /\ UNCHANGED <<mode, createdVtable, vtable, registrySlot, recLock>>

\* Device call dispatched through mtVtable (acquires recorder mutex once).
StartMt(t) ==
  /\ t \in ActiveThreads
  /\ vtable = "mtVtable"
  /\ pc[t] = "idle"
  /\ recLock = "none"
  /\ recLock' = t
  /\ pc' = [pc EXCEPT ![t] = "core"]
  /\ coreActive' = [coreActive EXCEPT ![t] = TRUE]
  /\ UNCHANGED <<mode, createdVtable, vtable, registrySlot>>

FinishMt(t) ==
  /\ vtable = "mtVtable"
  /\ pc[t] = "core"
  /\ recLock = t
  /\ recLock' = "none"
  /\ pc' = [pc EXCEPT ![t] = "idle"]
  /\ coreActive' = [coreActive EXCEPT ![t] = FALSE]
  /\ UNCHANGED <<mode, createdVtable, vtable, registrySlot>>

\* Fault Injection 2: Runtime vptr swap after construction.
SwapVtableRuntime ==
  /\ AllowRuntimeVtableSwap
  /\ vtable' = IF vtable = "stVtable" THEN "mtVtable" ELSE "stVtable"
  /\ UNCHANGED <<mode, createdVtable, registrySlot, pc, recLock, coreActive>>

Next ==
  \/ PublishSlot
  \/ SwapVtableRuntime
  \/ \E t \in Threads :
       \/ StartSt(t)
       \/ FinishSt(t)
       \/ StartMt(t)
       \/ FinishMt(t)

Spec == Init /\ [][Next]_vars

FairSpec ==
  Spec /\
  WF_vars(PublishSlot) /\
  \A t \in Threads :
    /\ WF_vars(FinishSt(t))
    /\ WF_vars(FinishMt(t))

\* --- Safety Invariants ---

VtableImmutableAndMatchesMode ==
  /\ vtable = createdVtable
  /\ vtable = ExpectedVtable(mode)

MutualExclusionInCore ==
  Cardinality({t \in Threads : coreActive[t]}) <= 1

StZeroLockHeld ==
  mode = "ST" => recLock = "none"

RegistrySlotMonotonic ==
  [][registrySlot <= registrySlot']_registrySlot

\* --- Liveness Properties ---

AllOpsEventuallyComplete ==
  \A t \in Threads : (pc[t] # "idle") ~> (pc[t] = "idle")

RegistryEventuallyPublished ==
  <>(registrySlot = 1)

====
