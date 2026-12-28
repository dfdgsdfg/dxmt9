---- MODULE PeTopLevelSyncBoundary ----
EXTENDS Naturals, FiniteSets

\* Bounded temporal safety & liveness model for F-REC-1.4 (spec-proved):
\* Single top-level ST/MT synchronization boundary refining F-REC-1.3.
\*
\* In ST mode, only the "render" thread invokes the API, acquiring zero mutexes
\* (lockDepth = 0). In MT mode, concurrent "render" and "loader" threads pass
\* through a single top-level non-recursive recorder boundary (lockDepth = 1)
\* before entering lock-free core bodies; CoreDevice resourceRegistryMutex_ is
\* acquired strictly as a leaf lock underneath the boundary.
\*
\* Negative controls inject:
\*   1. BypassTopLevelChild: a child COM call enters core without the boundary.
\*   2. NestedInternalRelock: an internal helper re-acquires the non-recursive
\*      recorder mutex while already inside the boundary.
\*   3. InvertedLockOrder: a path acquires regLock before recLock (ABBA order).

CONSTANTS
  BypassTopLevelChild,
  NestedInternalRelock,
  InvertedLockOrder

Threads == {"render", "loader"}

Pcs == {
  "idle",
  "dev_core",
  "create_core",
  "create_reg",
  "create_done_reg",
  "child_core",
  "child_reg",
  "child_done_reg",
  "child_bypass_core",
  "deadlocked",
  "inv_reg_wait_rec"
}

CorePcs == {
  "dev_core",
  "create_core",
  "create_reg",
  "create_done_reg",
  "child_core",
  "child_reg",
  "child_done_reg",
  "child_bypass_core"
}

VARIABLES
  mode,
  pc,
  recLock,
  regLock,
  lockDepth,
  topActive,
  coreActive

vars == <<mode, pc, recLock, regLock, lockDepth, topActive, coreActive>>

ActiveThreads ==
  IF mode = "ST" THEN {"render"} ELSE Threads

TypeOK ==
  /\ mode \in {"ST", "MT"}
  /\ pc \in [Threads -> Pcs]
  /\ recLock \in (Threads \cup {"none"})
  /\ regLock \in (Threads \cup {"none"})
  /\ lockDepth \in [Threads -> 0..2]
  /\ topActive \in [Threads -> BOOLEAN]
  /\ coreActive \in [Threads -> BOOLEAN]

Init ==
  /\ mode \in {"ST", "MT"}
  /\ pc = [t \in Threads |-> "idle"]
  /\ recLock = "none"
  /\ regLock = "none"
  /\ lockDepth = [t \in Threads |-> 0]
  /\ topActive = [t \in Threads |-> FALSE]
  /\ coreActive = [t \in Threads |-> FALSE]

\* --- Top-level boundary acquire / release helpers ---
CanEnterTop(t) ==
  /\ pc[t] = "idle"
  /\ ~topActive[t]
  /\ IF mode = "MT" THEN recLock = "none" ELSE TRUE

EnterTop(t, nextPc) ==
  /\ pc' = [pc EXCEPT ![t] = nextPc]
  /\ topActive' = [topActive EXCEPT ![t] = TRUE]
  /\ coreActive' = [coreActive EXCEPT ![t] = TRUE]
  /\ IF mode = "MT" THEN
       /\ recLock' = t
       /\ lockDepth' = [lockDepth EXCEPT ![t] = @ + 1]
     ELSE
       /\ UNCHANGED <<recLock, lockDepth>>
  /\ UNCHANGED <<mode, regLock>>

LeaveTop(t) ==
  /\ pc' = [pc EXCEPT ![t] = "idle"]
  /\ topActive' = [topActive EXCEPT ![t] = FALSE]
  /\ coreActive' = [coreActive EXCEPT ![t] = FALSE]
  /\ IF mode = "MT" THEN
       /\ recLock = t
       /\ recLock' = "none"
       /\ lockDepth' = [lockDepth EXCEPT ![t] = @ - 1]
     ELSE
       /\ UNCHANGED <<recLock, lockDepth>>
  /\ UNCHANGED <<mode, regLock>>

\* --- Device Draw / State ---
StartDev(t) ==
  /\ t \in ActiveThreads
  /\ CanEnterTop(t)
  /\ EnterTop(t, "dev_core")

FinishDev(t) ==
  /\ pc[t] = "dev_core"
  /\ LeaveTop(t)

\* --- Device Create* (top-level boundary, then leaf registry lock) ---
StartCreate(t) ==
  /\ t \in ActiveThreads
  /\ CanEnterTop(t)
  /\ EnterTop(t, "create_core")

CreateEnterReg(t) ==
  /\ pc[t] = "create_core"
  /\ regLock = "none"
  /\ regLock' = t
  /\ pc' = [pc EXCEPT ![t] = "create_reg"]
  /\ UNCHANGED <<mode, recLock, lockDepth, topActive, coreActive>>

CreateLeaveReg(t) ==
  /\ pc[t] = "create_reg"
  /\ regLock = t
  /\ regLock' = "none"
  /\ pc' = [pc EXCEPT ![t] = "create_done_reg"]
  /\ UNCHANGED <<mode, recLock, lockDepth, topActive, coreActive>>

FinishCreate(t) ==
  /\ pc[t] = "create_done_reg"
  /\ LeaveTop(t)

\* --- Child COM op (top-level boundary unless BypassTopLevelChild fault) ---
StartChild(t) ==
  /\ t \in ActiveThreads
  /\ ~BypassTopLevelChild
  /\ CanEnterTop(t)
  /\ EnterTop(t, "child_core")

ChildEnterReg(t) ==
  /\ pc[t] = "child_core"
  /\ regLock = "none"
  /\ regLock' = t
  /\ pc' = [pc EXCEPT ![t] = "child_reg"]
  /\ UNCHANGED <<mode, recLock, lockDepth, topActive, coreActive>>

ChildLeaveReg(t) ==
  /\ pc[t] = "child_reg"
  /\ regLock = t
  /\ regLock' = "none"
  /\ pc' = [pc EXCEPT ![t] = "child_done_reg"]
  /\ UNCHANGED <<mode, recLock, lockDepth, topActive, coreActive>>

FinishChild(t) ==
  /\ pc[t] = "child_done_reg"
  /\ LeaveTop(t)

\* --- Fault Injection 1: Bypass top-level boundary on child call ---
StartChildBypass(t) ==
  /\ BypassTopLevelChild
  /\ mode = "MT"
  /\ pc[t] = "idle"
  /\ pc' = [pc EXCEPT ![t] = "child_bypass_core"]
  /\ coreActive' = [coreActive EXCEPT ![t] = TRUE]
  /\ UNCHANGED <<mode, recLock, regLock, lockDepth, topActive>>

FinishChildBypass(t) ==
  /\ pc[t] = "child_bypass_core"
  /\ pc' = [pc EXCEPT ![t] = "idle"]
  /\ coreActive' = [coreActive EXCEPT ![t] = FALSE]
  /\ UNCHANGED <<mode, recLock, regLock, lockDepth, topActive>>

\* --- Fault Injection 2: Internal helper re-acquires non-recursive recLock ---
InternalRelock(t) ==
  /\ NestedInternalRelock
  /\ mode = "MT"
  /\ pc[t] \in {"dev_core", "create_core", "child_core"}
  /\ recLock = t
  /\ lockDepth[t] = 1
  /\ lockDepth' = [lockDepth EXCEPT ![t] = @ + 1]
  /\ pc' = [pc EXCEPT ![t] = "deadlocked"]
  /\ UNCHANGED <<mode, recLock, regLock, topActive, coreActive>>

\* --- Fault Injection 3: Acquire regLock before recLock (ABBA inversion) ---
StartInvertedReg(t) ==
  /\ InvertedLockOrder
  /\ mode = "MT"
  /\ pc[t] = "idle"
  /\ regLock = "none"
  /\ regLock' = t
  /\ pc' = [pc EXCEPT ![t] = "inv_reg_wait_rec"]
  /\ UNCHANGED <<mode, recLock, lockDepth, topActive, coreActive>>

Next ==
  \E t \in Threads :
    \/ StartDev(t)
    \/ FinishDev(t)
    \/ StartCreate(t)
    \/ CreateEnterReg(t)
    \/ CreateLeaveReg(t)
    \/ FinishCreate(t)
    \/ StartChild(t)
    \/ ChildEnterReg(t)
    \/ ChildLeaveReg(t)
    \/ FinishChild(t)
    \/ StartChildBypass(t)
    \/ FinishChildBypass(t)
    \/ InternalRelock(t)
    \/ StartInvertedReg(t)

Spec == Init /\ [][Next]_vars

FairSpec ==
  Spec /\ \A t \in Threads :
    /\ WF_vars(FinishDev(t))
    /\ WF_vars(CreateEnterReg(t))
    /\ WF_vars(CreateLeaveReg(t))
    /\ WF_vars(FinishCreate(t))
    /\ WF_vars(ChildEnterReg(t))
    /\ WF_vars(ChildLeaveReg(t))
    /\ WF_vars(FinishChild(t))
    /\ WF_vars(FinishChildBypass(t))

\* --- Safety Invariants ---

NoConcurrentCoreAccess ==
  Cardinality({t \in Threads : coreActive[t]}) <= 1

NoInternalReacquire ==
  \A t \in Threads : lockDepth[t] <= 1

LockHierarchyPreserved ==
  \A t \in Threads :
    (regLock = t) => (mode = "ST" \/ recLock = t)

StZeroLockOverhead ==
  mode = "ST" =>
    (recLock = "none" /\ (\A t \in Threads : lockDepth[t] = 0))

CoreRequiresTopLevel ==
  \A t \in Threads : coreActive[t] => topActive[t]

\* --- Liveness Property ---

AllOpsEventuallyComplete ==
  \A t \in Threads : (pc[t] # "idle") ~> (pc[t] = "idle")

====
