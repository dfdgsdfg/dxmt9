---- MODULE ZeroCopyManagedUmaAndLockSplit ----
EXTENDS Naturals, Sequences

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
  gpuObservedPrefix,
  gpuObservedMid,
  logicalPrefix,
  logicalMid,
  structureEpoch,
  cacheObservedEpoch,
  cacheBacking,
  lockStack,
  heapLiveMembers,
  heapRetired,
  stepCount

vars == <<activeBacking, backingBusy, backingPrefix, backingMid,
          gpuObservedPrefix, gpuObservedMid, logicalPrefix, logicalMid,
          structureEpoch, cacheObservedEpoch, cacheBacking, lockStack,
          heapLiveMembers, heapRetired, stepCount>>

TypeInvariant ==
  /\ activeBacking \in Backings
  /\ backingBusy \in [Backings -> BOOLEAN]
  /\ backingPrefix \in [Backings -> 0..2]
  /\ backingMid \in [Backings -> 0..2]
  /\ gpuObservedPrefix \in [Backings -> 0..2]
  /\ gpuObservedMid \in [Backings -> 0..2]
  /\ logicalPrefix \in 0..2
  /\ logicalMid \in 0..2
  /\ structureEpoch \in 0..MaxSteps
  /\ cacheObservedEpoch \in 0..MaxSteps
  /\ cacheBacking \in Backings
  /\ lockStack \in Seq({1, 2, 3})
  /\ Len(lockStack) <= 3
  /\ heapLiveMembers \in 0..2
  /\ heapRetired \in BOOLEAN
  /\ stepCount \in 0..MaxSteps

Init ==
  /\ activeBacking = 1
  /\ backingBusy = [b \in Backings |-> FALSE]
  /\ backingPrefix = [b \in Backings |-> 0]
  /\ backingMid = [b \in Backings |-> 0]
  /\ gpuObservedPrefix = [b \in Backings |-> 0]
  /\ gpuObservedMid = [b \in Backings |-> 0]
  /\ logicalPrefix = 0
  /\ logicalMid = 0
  /\ structureEpoch = 0
  /\ cacheObservedEpoch = 0
  /\ cacheBacking = 1
  /\ lockStack = <<>>
  /\ heapLiveMembers = 0
  /\ heapRetired = FALSE
  /\ stepCount = 0

\* 1) GPU draw submission marks active backing busy and snapshots its bytes; GPU completion frees it.
DrawSubmit ==
  /\ stepCount < MaxSteps
  /\ ~backingBusy[activeBacking]
  /\ backingBusy' = [backingBusy EXCEPT ![activeBacking] = TRUE]
  /\ gpuObservedPrefix' = [gpuObservedPrefix EXCEPT ![activeBacking] = backingPrefix[activeBacking]]
  /\ gpuObservedMid' = [gpuObservedMid EXCEPT ![activeBacking] = backingMid[activeBacking]]
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<activeBacking, backingPrefix, backingMid, logicalPrefix,
                 logicalMid, structureEpoch, cacheObservedEpoch, cacheBacking,
                 lockStack, heapLiveMembers, heapRetired>>

GpuComplete(b) ==
  /\ stepCount < MaxSteps
  /\ backingBusy[b]
  /\ backingBusy' = [backingBusy EXCEPT ![b] = FALSE]
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<activeBacking, backingPrefix, backingMid, gpuObservedPrefix,
                 gpuObservedMid, logicalPrefix, logicalMid, structureEpoch,
                 cacheObservedEpoch, cacheBacking, lockStack, heapLiveMembers,
                 heapRetired>>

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
       /\ UNCHANGED <<activeBacking, backingBusy, gpuObservedPrefix,
                      gpuObservedMid, structureEpoch, cacheObservedEpoch,
                      cacheBacking, lockStack, heapLiveMembers, heapRetired>>
     ELSE IF FaultWriteManagedInFlight THEN
       \* Fault: overwrites the in-flight active backing in-place without rotating.
       /\ backingPrefix' = IF isPartial THEN backingPrefix
                           ELSE [backingPrefix EXCEPT ![activeBacking] = newVal]
       /\ backingMid' = [backingMid EXCEPT ![activeBacking] = newVal]
       /\ logicalPrefix' = IF isPartial THEN logicalPrefix ELSE newVal
       /\ logicalMid' = newVal
       /\ stepCount' = stepCount + 1
       /\ UNCHANGED <<activeBacking, backingBusy, gpuObservedPrefix,
                      gpuObservedMid, structureEpoch, cacheObservedEpoch,
                      cacheBacking, lockStack, heapLiveMembers, heapRetired>>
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
       /\ UNCHANGED <<backingBusy, gpuObservedPrefix, gpuObservedMid,
                      cacheObservedEpoch, cacheBacking, lockStack,
                      heapLiveMembers, heapRetired>>

\* 3) In-place NOOVERWRITE update: no backing rotation, no structureEpoch bump.
NoOverwriteWrite(newVal) ==
  /\ stepCount < MaxSteps
  /\ newVal \in {1, 2}
  /\ ~backingBusy[activeBacking]
  /\ backingMid' = [backingMid EXCEPT ![activeBacking] = newVal]
  /\ logicalMid' = newVal
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<activeBacking, backingBusy, backingPrefix, gpuObservedPrefix,
                 gpuObservedMid, logicalPrefix, structureEpoch,
                 cacheObservedEpoch, cacheBacking, lockStack, heapLiveMembers,
                 heapRetired>>

\* 4) Encode-thread HandleEncodeCache lookup (observes cacheBacking vs activeBacking).
EncodeCacheLookup ==
  /\ stepCount < MaxSteps
  /\ IF cacheObservedEpoch = structureEpoch THEN
       UNCHANGED <<cacheObservedEpoch, cacheBacking>>
     ELSE
       /\ cacheObservedEpoch' = structureEpoch
       /\ cacheBacking' = activeBacking
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<activeBacking, backingBusy, backingPrefix, backingMid,
                 gpuObservedPrefix, gpuObservedMid, logicalPrefix, logicalMid,
                 structureEpoch, lockStack, heapLiveMembers, heapRetired>>

\* 5) Lock hierarchy: HandleArena (1) < HeapManager (2) < ResidencyStatic (3).
AcquireLock(lvl) ==
  /\ stepCount < MaxSteps
  /\ lvl \in {1, 2, 3}
  /\ Len(lockStack) < 3
  /\ \/ (IF Len(lockStack) = 0 THEN TRUE ELSE lvl > lockStack[Len(lockStack)])
     \/ (FaultHeapLockInversion /\ lockStack = <<2>> /\ lvl = 1)
  /\ lockStack' = Append(lockStack, lvl)
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<activeBacking, backingBusy, backingPrefix, backingMid,
                 gpuObservedPrefix, gpuObservedMid, logicalPrefix, logicalMid,
                 structureEpoch, cacheObservedEpoch, cacheBacking,
                 heapLiveMembers, heapRetired>>

ReleaseAllLocks ==
  /\ stepCount < MaxSteps
  /\ Len(lockStack) > 0
  /\ lockStack' = <<>>
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<activeBacking, backingBusy, backingPrefix, backingMid,
                 gpuObservedPrefix, gpuObservedMid, logicalPrefix, logicalMid,
                 structureEpoch, cacheObservedEpoch, cacheBacking,
                 heapLiveMembers, heapRetired>>

\* 6) HeapManager atomic liveMembers retention + retireFreedHeaps.
HeapAllocMember ==
  /\ stepCount < MaxSteps
  /\ ~heapRetired
  /\ heapLiveMembers < 2
  /\ heapLiveMembers' = heapLiveMembers + 1
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<activeBacking, backingBusy, backingPrefix, backingMid,
                 gpuObservedPrefix, gpuObservedMid, logicalPrefix, logicalMid,
                 structureEpoch, cacheObservedEpoch, cacheBacking, lockStack,
                 heapRetired>>

HeapReleaseMember ==
  /\ stepCount < MaxSteps
  /\ heapLiveMembers > 0
  /\ heapLiveMembers' = heapLiveMembers - 1
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<activeBacking, backingBusy, backingPrefix, backingMid,
                 gpuObservedPrefix, gpuObservedMid, logicalPrefix, logicalMid,
                 structureEpoch, cacheObservedEpoch, cacheBacking, lockStack,
                 heapRetired>>

HeapRetire ==
  /\ stepCount < MaxSteps
  /\ ~heapRetired
  /\ heapLiveMembers = 0
  /\ heapRetired' = TRUE
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<activeBacking, backingBusy, backingPrefix, backingMid,
                 gpuObservedPrefix, gpuObservedMid, logicalPrefix, logicalMid,
                 structureEpoch, cacheObservedEpoch, cacheBacking, lockStack,
                 heapLiveMembers>>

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

NoInFlightManagedOverwrite ==
  \A b \in Backings :
    backingBusy[b] =>
      (backingPrefix[b] = gpuObservedPrefix[b] /\ backingMid[b] = gpuObservedMid[b])
PartialLockPreservesUntouched ==
  /\ backingPrefix[activeBacking] = logicalPrefix
  /\ backingMid[activeBacking] = logicalMid
NoLockOrderInversion ==
  \A i, j \in 1..Len(lockStack) : i < j => lockStack[i] < lockStack[j]
ObservedBackingMatchesActive ==
  (cacheObservedEpoch = structureEpoch) => (cacheBacking = activeBacking)
NoPrematureHeapRetire == heapRetired => (heapLiveMembers = 0)

====
