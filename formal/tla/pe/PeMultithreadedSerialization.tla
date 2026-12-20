---- MODULE PeMultithreadedSerialization ----
EXTENDS Naturals, FiniteSets

\* Bounded temporal safety & liveness model for F-REC-1.3:
\* Multi-threaded D3D9 caller serialization under D3DCREATE_MULTITHREADED
\* across PE device operations (Draw/State), PE resource creation (Create*),
\* PE child object operations (Lock*/Unlock*/GetSurfaceLevel), and Unix
\* CoreDevice resource registry mutations (resourceRegistryMutex_ / nextHandle_).
\*
\* Models two concurrent application threads ("render" and "loader") and
\* verifies:
\*   1. NoConcurrentRecorderAccess: at most one thread accesses the PE recorder
\*      and SPSC ring producer at any state (preserving R-BACK-45.16 SPSC).
\*   2. NoConcurrentRegistryMutation: at most one thread mutates or traverses
\*      CoreDevice's resource maps at any state.
\*   3. LockHierarchyPreserved: no thread acquires recorderLock while holding
\*      registryLock (preventing ABBA deadlock).
\*   4. AllOpsEventuallyComplete (progress): under weak fairness, every active
\*      operation completes and returns to "idle" without deadlock or starvation.

CONSTANTS
  OmitCreateGuard,
  OmitChildGuard,
  OmitRegistryLock

Threads == {"render", "loader"}

Pcs == {
  "idle",
  "draw_rec",
  "create_rec",
  "create_reg",
  "create_done_reg",
  "child_rec",
  "child_reg",
  "child_done_reg"
}

RecorderPcs == {"draw_rec", "create_rec", "child_rec"}
RegistryPcs == {"create_reg", "child_reg"}

VARIABLES
  pc,
  recLock,
  regLock

vars == <<pc, recLock, regLock>>

TypeOK ==
  /\ pc \in [Threads -> Pcs]
  /\ recLock \in (Threads \cup {"none"})
  /\ regLock \in (Threads \cup {"none"})

Init ==
  /\ pc = [t \in Threads |-> "idle"]
  /\ recLock = "none"
  /\ regLock = "none"

\* --- Device Draw / State (always acquires PeRecorderGuard) ---
StartDraw(t) ==
  /\ pc[t] = "idle"
  /\ recLock = "none"
  /\ recLock' = t
  /\ pc' = [pc EXCEPT ![t] = "draw_rec"]
  /\ UNCHANGED regLock

FinishDraw(t) ==
  /\ pc[t] = "draw_rec"
  /\ recLock = t
  /\ recLock' = "none"
  /\ pc' = [pc EXCEPT ![t] = "idle"]
  /\ UNCHANGED regLock

\* --- Device Create* (acquires PeRecorderGuard unless OmitCreateGuard, then registryLock) ---
StartCreate(t) ==
  /\ pc[t] = "idle"
  /\ IF OmitCreateGuard THEN
       /\ pc' = [pc EXCEPT ![t] = "create_rec"]
       /\ UNCHANGED recLock
     ELSE
       /\ recLock = "none"
       /\ recLock' = t
       /\ pc' = [pc EXCEPT ![t] = "create_rec"]
  /\ UNCHANGED regLock

CreateEnterRegistry(t) ==
  /\ pc[t] = "create_rec"
  /\ IF OmitRegistryLock THEN
       /\ pc' = [pc EXCEPT ![t] = "create_reg"]
       /\ UNCHANGED regLock
     ELSE
       /\ regLock = "none"
       /\ regLock' = t
       /\ pc' = [pc EXCEPT ![t] = "create_reg"]
  /\ UNCHANGED recLock

CreateLeaveRegistry(t) ==
  /\ pc[t] = "create_reg"
  /\ IF OmitRegistryLock THEN
       /\ pc' = [pc EXCEPT ![t] = "create_done_reg"]
       /\ UNCHANGED regLock
     ELSE
       /\ regLock = t
       /\ regLock' = "none"
       /\ pc' = [pc EXCEPT ![t] = "create_done_reg"]
  /\ UNCHANGED recLock

FinishCreate(t) ==
  /\ pc[t] = "create_done_reg"
  /\ IF OmitCreateGuard THEN
       /\ pc' = [pc EXCEPT ![t] = "idle"]
       /\ UNCHANGED recLock
     ELSE
       /\ recLock = t
       /\ recLock' = "none"
       /\ pc' = [pc EXCEPT ![t] = "idle"]
  /\ UNCHANGED regLock

\* --- Child Lock*/Unlock*/GetSurfaceLevel (acquires D3D9PeChildOperationGuard unless OmitChildGuard) ---
StartChildOp(t) ==
  /\ pc[t] = "idle"
  /\ IF OmitChildGuard THEN
       /\ pc' = [pc EXCEPT ![t] = "child_rec"]
       /\ UNCHANGED recLock
     ELSE
       /\ recLock = "none"
       /\ recLock' = t
       /\ pc' = [pc EXCEPT ![t] = "child_rec"]
  /\ UNCHANGED regLock

ChildEnterRegistry(t) ==
  /\ pc[t] = "child_rec"
  /\ IF OmitRegistryLock THEN
       /\ pc' = [pc EXCEPT ![t] = "child_reg"]
       /\ UNCHANGED regLock
     ELSE
       /\ regLock = "none"
       /\ regLock' = t
       /\ pc' = [pc EXCEPT ![t] = "child_reg"]
  /\ UNCHANGED recLock

ChildLeaveRegistry(t) ==
  /\ pc[t] = "child_reg"
  /\ IF OmitRegistryLock THEN
       /\ pc' = [pc EXCEPT ![t] = "child_done_reg"]
       /\ UNCHANGED regLock
     ELSE
       /\ regLock = t
       /\ regLock' = "none"
       /\ pc' = [pc EXCEPT ![t] = "child_done_reg"]
  /\ UNCHANGED recLock

FinishChildOp(t) ==
  /\ pc[t] = "child_done_reg"
  /\ IF OmitChildGuard THEN
       /\ pc' = [pc EXCEPT ![t] = "idle"]
       /\ UNCHANGED recLock
     ELSE
       /\ recLock = t
       /\ recLock' = "none"
       /\ pc' = [pc EXCEPT ![t] = "idle"]
  /\ UNCHANGED regLock

Next ==
  \E t \in Threads :
    \/ StartDraw(t)
    \/ FinishDraw(t)
    \/ StartCreate(t)
    \/ CreateEnterRegistry(t)
    \/ CreateLeaveRegistry(t)
    \/ FinishCreate(t)
    \/ StartChildOp(t)
    \/ ChildEnterRegistry(t)
    \/ ChildLeaveRegistry(t)
    \/ FinishChildOp(t)

Spec == Init /\ [][Next]_vars

FairSpec ==
  Spec /\ \A t \in Threads :
    /\ WF_vars(FinishDraw(t))
    /\ WF_vars(CreateEnterRegistry(t))
    /\ WF_vars(CreateLeaveRegistry(t))
    /\ WF_vars(FinishCreate(t))
    /\ WF_vars(ChildEnterRegistry(t))
    /\ WF_vars(ChildLeaveRegistry(t))
    /\ WF_vars(FinishChildOp(t))

\* --- Safety Invariants ---

NoConcurrentRecorderAccess ==
  Cardinality({t \in Threads : pc[t] \in RecorderPcs}) <= 1

NoConcurrentRegistryMutation ==
  Cardinality({t \in Threads : pc[t] \in RegistryPcs}) <= 1

LockHierarchyPreserved ==
  \A t \in Threads :
    (regLock = t /\ ~OmitCreateGuard /\ ~OmitChildGuard) => (recLock = t)

\* --- Liveness Property ---

AllOpsEventuallyComplete ==
  \A t \in Threads : (pc[t] # "idle") ~> (pc[t] = "idle")

====
