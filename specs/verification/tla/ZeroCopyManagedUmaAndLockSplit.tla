---- MODULE ZeroCopyManagedUmaAndLockSplit ----
EXTENDS Naturals

\* Formal safety model for DXMT9 Track 1 + Track 2:
\*  1) Zero-Copy UMA D3DPOOL_MANAGED buffer lock/rotation (`dxmt9_resource_pool.mm`):
\*     - Idle active backing writes in-place without rotation or copy.
\*     - Busy (in-flight or replay-resident) backing rotates to an idle slot,
\*       preserving untouched prefix bytes on partial locks without overwriting
\*       the GPU-visible backing.
\*  2) Canonical Lock Hierarchy & Atomic Heap Live-Member Retention:
\*     - HandleArena (1) < HeapManager (2) < ResidencyStatic (3).
\*     - HeapManager::alloc* atomically increments liveMembers under HeapManager::mutex_
\*       before returning so concurrent retireFreedHeaps cannot retire an active heap.
\*  3) HandleArena Non-Epoch NOOVERWRITE vs Epoch-Bumping Backing Rotation:
\*     - In-place NOOVERWRITE updates do not rotate activeBacking and safely omit
\*       bumping structureEpoch (keeping encode-thread HandleEncodeCache warm).
\*     - Any backing rotation MUST bump structureEpoch so cached lookups never
\*       observe a stale backing pointer.

CONSTANTS
  MaxSteps,
  FaultWriteManagedInFlight,
  FaultHeapLockInversion,
  FaultRotateWithoutEpoch

ASSUME MaxSteps \in Nat /\ MaxSteps >= 1
ASSUME FaultWriteManagedInFlight \in BOOLEAN
ASSUME FaultHeapLockInversion \in BOOLEAN
ASSUME FaultRotateWithoutEpoch \in BOOLEAN

Backings == {1, 2}
OtherBacking(b) == IF b = 1 THEN 2 ELSE 1

VARIABLES
  activeBacking,
  backingBusy,
  backingPrefix,
  backingMid,
  logicalPrefix,
  logicalMid,
  structureEpoch,
  cacheObservedEpoch,
  cacheBacking,
  heldLockLevel,
  heapLiveMembers,
  heapRetired,
  stepCount,
  inFlightOverwriteFault,
  lockOrderFault,
  staleBackingObserved

vars == <<activeBacking, backingBusy, backingPrefix, backingMid,
          logicalPrefix, logicalMid, structureEpoch, cacheObservedEpoch,
          cacheBacking, heldLockLevel, heapLiveMembers, heapRetired,
          stepCount, inFlightOverwriteFault, lockOrderFault, staleBackingObserved>>

TypeInvariant ==
  /\ activeBacking \in Backings
  /\ backingBusy \in [Backings -> BOOLEAN]
  /\ backingPrefix \in [Backings -> 0..2]
  /\ backingMid \in [Backings -> 0..2]
  /\ logicalPrefix \in 0..2
  /\ logicalMid \in 0..2
  /\ structureEpoch \in 0..MaxSteps
  /\ cacheObservedEpoch \in 0..MaxSteps
  /\ cacheBacking \in Backings
  /\ heldLockLevel \in 0..3
  /\ heapLiveMembers \in 0..2
  /\ heapRetired \in BOOLEAN
  /\ stepCount \in 0..MaxSteps
  /\ inFlightOverwriteFault \in BOOLEAN
  /\ lockOrderFault \in BOOLEAN
  /\ staleBackingObserved \in BOOLEAN

Init ==
  /\ activeBacking = 1
  /\ backingBusy = [b \in Backings |-> FALSE]
  /\ backingPrefix = [b \in Backings |-> 0]
  /\ backingMid = [b \in Backings |-> 0]
  /\ logicalPrefix = 0
  /\ logicalMid = 0
  /\ structureEpoch = 0
  /\ cacheObservedEpoch = 0
  /\ cacheBacking = 1
  /\ heldLockLevel = 0
  /\ heapLiveMembers = 0
  /\ heapRetired = FALSE
  /\ stepCount = 0
  /\ inFlightOverwriteFault = FALSE
  /\ lockOrderFault = FALSE
  /\ staleBackingObserved = FALSE

\* 1) GPU draw submission marks active backing busy; GPU completion frees it.
DrawSubmit ==
  /\ stepCount < MaxSteps
  /\ ~backingBusy[activeBacking]
  /\ backingBusy' = [backingBusy EXCEPT ![activeBacking] = TRUE]
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<activeBacking, backingPrefix, backingMid, logicalPrefix,
                 logicalMid, structureEpoch, cacheObservedEpoch, cacheBacking,
                 heldLockLevel, heapLiveMembers, heapRetired,
                 inFlightOverwriteFault, lockOrderFault, staleBackingObserved>>

GpuComplete(b) ==
  /\ stepCount < MaxSteps
  /\ backingBusy[b]
  /\ backingBusy' = [backingBusy EXCEPT ![b] = FALSE]
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<activeBacking, backingPrefix, backingMid, logicalPrefix,
                 logicalMid, structureEpoch, cacheObservedEpoch, cacheBacking,
                 heldLockLevel, heapLiveMembers, heapRetired,
                 inFlightOverwriteFault, lockOrderFault, staleBackingObserved>>

\* 2) Zero-Copy UMA D3DPOOL_MANAGED writable lock (full or partial).
ManagedWrite(isPartial, newVal) ==
  /\ stepCount < MaxSteps
  /\ newVal \in {1, 2}
  /\ IF ~backingBusy[activeBacking] THEN
       \* Idle active backing: zero-copy in-place write.
       /\ backingPrefix' = IF isPartial THEN backingPrefix
                           ELSE [backingPrefix EXCEPT ![activeBacking] = newVal]
       /\ backingMid' = [backingMid EXCEPT ![activeBacking] = newVal]
       /\ logicalPrefix' = IF isPartial THEN logicalPrefix ELSE newVal
       /\ logicalMid' = newVal
       /\ stepCount' = stepCount + 1
       /\ UNCHANGED <<activeBacking, backingBusy, structureEpoch,
                      cacheObservedEpoch, cacheBacking, heldLockLevel,
                      heapLiveMembers, heapRetired, inFlightOverwriteFault,
                      lockOrderFault, staleBackingObserved>>
     ELSE IF FaultWriteManagedInFlight THEN
       \* Fault: overwrites an in-flight backing without rotating.
       /\ inFlightOverwriteFault' = TRUE
       /\ stepCount' = stepCount + 1
       /\ UNCHANGED <<activeBacking, backingBusy, backingPrefix, backingMid,
                      logicalPrefix, logicalMid, structureEpoch,
                      cacheObservedEpoch, cacheBacking, heldLockLevel,
                      heapLiveMembers, heapRetired, lockOrderFault,
                      staleBackingObserved>>
     ELSE
       \* Busy active backing: rotate to an idle backing and preserve untouched prefix.
       LET nextB == OtherBacking(activeBacking) IN
       /\ ~backingBusy[nextB]
       /\ structureEpoch < MaxSteps
       /\ activeBacking' = nextB
       /\ backingPrefix' = [backingPrefix EXCEPT ![nextB] =
                            IF isPartial THEN backingPrefix[activeBacking] ELSE newVal]
       /\ backingMid' = [backingMid EXCEPT ![nextB] = newVal]
       /\ logicalPrefix' = IF isPartial THEN logicalPrefix ELSE newVal
       /\ logicalMid' = newVal
       /\ structureEpoch' = IF FaultRotateWithoutEpoch THEN structureEpoch
                            ELSE structureEpoch + 1
       /\ stepCount' = stepCount + 1
       /\ UNCHANGED <<backingBusy, cacheObservedEpoch, cacheBacking,
                      heldLockLevel, heapLiveMembers, heapRetired,
                      inFlightOverwriteFault, lockOrderFault, staleBackingObserved>>

\* 3) In-place NOOVERWRITE update: no backing rotation, no structureEpoch bump.
NoOverwriteWrite(newVal) ==
  /\ stepCount < MaxSteps
  /\ newVal \in {1, 2}
  /\ ~backingBusy[activeBacking]
  /\ backingMid' = [backingMid EXCEPT ![activeBacking] = newVal]
  /\ logicalMid' = newVal
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<activeBacking, backingBusy, backingPrefix, logicalPrefix,
                 structureEpoch, cacheObservedEpoch, cacheBacking,
                 heldLockLevel, heapLiveMembers, heapRetired,
                 inFlightOverwriteFault, lockOrderFault, staleBackingObserved>>

\* 4) Encode-thread HandleEncodeCache lookup.
EncodeCacheLookup ==
  /\ stepCount < MaxSteps
  /\ IF cacheObservedEpoch = structureEpoch THEN
       /\ staleBackingObserved' = (staleBackingObserved \/ (cacheBacking # activeBacking))
       /\ UNCHANGED <<cacheObservedEpoch, cacheBacking>>
     ELSE
       /\ cacheObservedEpoch' = structureEpoch
       /\ cacheBacking' = activeBacking
       /\ UNCHANGED staleBackingObserved
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<activeBacking, backingBusy, backingPrefix, backingMid,
                 logicalPrefix, logicalMid, structureEpoch, heldLockLevel,
                 heapLiveMembers, heapRetired, inFlightOverwriteFault,
                 lockOrderFault>>

\* 5) Lock hierarchy: HandleArena (1) < HeapManager (2) < ResidencyStatic (3).
AcquireLock(lvl) ==
  /\ stepCount < MaxSteps
  /\ lvl \in {1, 2, 3}
  /\ IF lvl > heldLockLevel THEN
       /\ heldLockLevel' = lvl
       /\ UNCHANGED lockOrderFault
     ELSE IF FaultHeapLockInversion /\ heldLockLevel = 2 /\ lvl = 1 THEN
       /\ lockOrderFault' = TRUE
       /\ UNCHANGED heldLockLevel
     ELSE
       FALSE
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<activeBacking, backingBusy, backingPrefix, backingMid,
                 logicalPrefix, logicalMid, structureEpoch, cacheObservedEpoch,
                 cacheBacking, heapLiveMembers, heapRetired,
                 inFlightOverwriteFault, staleBackingObserved>>

ReleaseAllLocks ==
  /\ stepCount < MaxSteps
  /\ heldLockLevel > 0
  /\ heldLockLevel' = 0
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<activeBacking, backingBusy, backingPrefix, backingMid,
                 logicalPrefix, logicalMid, structureEpoch, cacheObservedEpoch,
                 cacheBacking, heapLiveMembers, heapRetired,
                 inFlightOverwriteFault, lockOrderFault, staleBackingObserved>>

\* 6) HeapManager atomic liveMembers retention + retireFreedHeaps.
HeapAllocMember ==
  /\ stepCount < MaxSteps
  /\ ~heapRetired
  /\ heapLiveMembers < 2
  /\ heapLiveMembers' = heapLiveMembers + 1
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<activeBacking, backingBusy, backingPrefix, backingMid,
                 logicalPrefix, logicalMid, structureEpoch, cacheObservedEpoch,
                 cacheBacking, heldLockLevel, heapRetired,
                 inFlightOverwriteFault, lockOrderFault, staleBackingObserved>>

HeapReleaseMember ==
  /\ stepCount < MaxSteps
  /\ heapLiveMembers > 0
  /\ heapLiveMembers' = heapLiveMembers - 1
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<activeBacking, backingBusy, backingPrefix, backingMid,
                 logicalPrefix, logicalMid, structureEpoch, cacheObservedEpoch,
                 cacheBacking, heldLockLevel, heapRetired,
                 inFlightOverwriteFault, lockOrderFault, staleBackingObserved>>

HeapRetire ==
  /\ stepCount < MaxSteps
  /\ ~heapRetired
  /\ heapLiveMembers = 0
  /\ heapRetired' = TRUE
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<activeBacking, backingBusy, backingPrefix, backingMid,
                 logicalPrefix, logicalMid, structureEpoch, cacheObservedEpoch,
                 cacheBacking, heldLockLevel, heapLiveMembers,
                 inFlightOverwriteFault, lockOrderFault, staleBackingObserved>>

DoneStutter ==
  /\ stepCount = MaxSteps
  /\ UNCHANGED vars

Next ==
  \/ DrawSubmit
  \/ \E b \in Backings : GpuComplete(b)
  \/ \E p \in BOOLEAN, v \in {1, 2} : ManagedWrite(p, v)
  \/ \E v \in {1, 2} : NoOverwriteWrite(v)
  \/ EncodeCacheLookup
  \/ \E lvl \in {1, 2, 3} : AcquireLock(lvl)
  \/ ReleaseAllLocks
  \/ HeapAllocMember
  \/ HeapReleaseMember
  \/ HeapRetire
  \/ DoneStutter

Spec == Init /\ [][Next]_vars

NoInFlightManagedOverwrite == ~inFlightOverwriteFault
PartialLockPreservesUntouched ==
  /\ backingPrefix[activeBacking] = logicalPrefix
  /\ backingMid[activeBacking] = logicalMid
NoLockOrderInversion == ~lockOrderFault
ObservedBackingMatchesActive == ~staleBackingObserved
NoPrematureHeapRetire == heapRetired => (heapLiveMembers = 0)

====
