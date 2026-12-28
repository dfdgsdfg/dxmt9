---- MODULE D3d8WrapperCacheLifetime ----
EXTENDS Integers

\* Bounded temporal safety & progress model for F-D3D8-1.4 (R-D3D8-11.1):
\* Concurrent / interleaved WrapGet (lookup/insert in inner D3D9 private-data
\* cache), Release, cache eviction, and Reset invalidation across 2 app threads
\* sharing one canonical D3D8 wrapper per inner D3D9 object.
\*
\* Release uses the 2-stage lock-free CAS protocol from src/d3d8/d3d8_resources.cpp:
\*   1. ReleaseAtomicKeep: tryReleaseNonFinal CAS decrements cur > 1 lock-free.
\*   2. ReleaseCheckOne: tryReleaseNonFinal observes cur == 1 without decrementing,
\*      leaving pendingLockRelease[t] = TRUE while racing to acquire wrapperCacheMutex_.
\*      A concurrent WrapGetHit may bump extRefs 1 -> 2 before the mutex is acquired.
\*   3. ReleaseLockFinal: under wrapperCacheMutex_, re-decrements extRefs; only when
\*      extRefs reaches 0 does it mark wrapperAlive = FALSE and evicting = TRUE.
\*
\* Fault toggles drive named *.counterexample.cfg negative controls:
\*   - AllowEvictAfterDestroy: leaves cacheSlot stale after wrapperAlive becomes FALSE.
\*   - AllowDuplicateWrapper: allocates a second wrapper while cacheSlot is occupied.
\*   - AllowDoubleInnerRelease: decrements inner D3D9 refcount twice on eviction.
\*   - AllowSkipLockOnOne: drops extRefs 1 -> 0 without acquiring wrapperCacheMutex_,
\*     exposing a UAF window to concurrent WrapGetHit.

CONSTANTS
  Threads,
  InnerBaseRefs,
  MaxAllocs,
  AllowEvictAfterDestroy,
  AllowDuplicateWrapper,
  AllowDoubleInnerRelease,
  AllowSkipLockOnOne,
  AllowAdoptExtraAddRef

VARIABLES
  wrapperAlive,
  wrapperId,
  nextId,
  extRefs,
  cacheSlot,
  evicting,
  innerRefs,
  threadHolding,
  opsLeft,
  uafHit,
  dupWrapper,
  pendingLockRelease,
  unlockedZeroDrop

vars == <<wrapperAlive, wrapperId, nextId, extRefs, cacheSlot, evicting,
          innerRefs, threadHolding, opsLeft, uafHit, dupWrapper,
          pendingLockRelease, unlockedZeroDrop>>

TypeOK ==
  /\ wrapperAlive \in BOOLEAN
  /\ wrapperId \in 0..MaxAllocs
  /\ nextId \in 1..(MaxAllocs + 1)
  /\ extRefs \in 0..2
  /\ cacheSlot \in 0..MaxAllocs
  /\ evicting \in BOOLEAN
  /\ innerRefs \in 0..(InnerBaseRefs + 2)
  /\ threadHolding \in [Threads -> 0..MaxAllocs]
  /\ opsLeft \in 0..MaxAllocs
  /\ uafHit \in BOOLEAN
  /\ dupWrapper \in BOOLEAN
  /\ pendingLockRelease \in [Threads -> BOOLEAN]
  /\ unlockedZeroDrop \in BOOLEAN

Init ==
  /\ wrapperAlive = FALSE
  /\ wrapperId = 0
  /\ nextId = 1
  /\ extRefs = 0
  /\ cacheSlot = 0
  /\ evicting = FALSE
  /\ innerRefs = InnerBaseRefs
  /\ threadHolding = [t \in Threads |-> 0]
  /\ opsLeft = MaxAllocs
  /\ uafHit = FALSE
  /\ dupWrapper = FALSE
  /\ pendingLockRelease = [t \in Threads |-> FALSE]
  /\ unlockedZeroDrop = FALSE

WrapGetNew(t) ==
  /\ opsLeft > 0
  /\ threadHolding[t] = 0
  /\ cacheSlot = 0
  /\ ~wrapperAlive
  /\ ~evicting
  /\ nextId <= MaxAllocs
  /\ wrapperAlive' = TRUE
  /\ wrapperId' = nextId
  /\ nextId' = nextId + 1
  /\ extRefs' = 1
  /\ cacheSlot' = nextId
  /\ innerRefs' = innerRefs + 1
  /\ threadHolding' = [threadHolding EXCEPT ![t] = nextId]
  /\ opsLeft' = opsLeft - 1
  /\ UNCHANGED <<evicting, uafHit, dupWrapper, pendingLockRelease, unlockedZeroDrop>>

AdoptNewWrapper(t) ==
  /\ opsLeft > 0
  /\ threadHolding[t] = 0
  /\ cacheSlot = 0
  /\ ~wrapperAlive
  /\ ~evicting
  /\ nextId <= MaxAllocs
  /\ wrapperAlive' = TRUE
  /\ wrapperId' = nextId
  /\ nextId' = nextId + 1
  /\ extRefs' = 1
  /\ cacheSlot' = nextId
  /\ innerRefs' = IF AllowAdoptExtraAddRef THEN
                    IF innerRefs + 2 <= InnerBaseRefs + 2 THEN innerRefs + 2 ELSE innerRefs
                  ELSE
                    innerRefs + 1
  /\ threadHolding' = [threadHolding EXCEPT ![t] = nextId]
  /\ opsLeft' = opsLeft - 1
  /\ UNCHANGED <<evicting, uafHit, dupWrapper, pendingLockRelease, unlockedZeroDrop>>

WrapGetHit(t) ==
  /\ opsLeft > 0
  /\ threadHolding[t] = 0
  /\ cacheSlot /= 0
  /\ (~evicting \/ AllowEvictAfterDestroy \/ unlockedZeroDrop)
  /\ IF wrapperAlive THEN
       /\ extRefs < 2
       /\ extRefs' = extRefs + 1
       /\ threadHolding' = [threadHolding EXCEPT ![t] = cacheSlot]
       /\ opsLeft' = opsLeft - 1
       /\ UNCHANGED <<wrapperAlive, wrapperId, nextId, cacheSlot, evicting, innerRefs,
                      uafHit, dupWrapper, pendingLockRelease, unlockedZeroDrop>>
     ELSE
       /\ uafHit' = TRUE
       /\ opsLeft' = opsLeft - 1
       /\ UNCHANGED <<wrapperAlive, wrapperId, nextId, extRefs, cacheSlot, evicting, innerRefs,
                      threadHolding, dupWrapper, pendingLockRelease, unlockedZeroDrop>>

BuggyDuplicateWrapper(t) ==
  /\ AllowDuplicateWrapper
  /\ opsLeft > 0
  /\ threadHolding[t] = 0
  /\ cacheSlot /= 0
  /\ wrapperAlive
  /\ innerRefs < InnerBaseRefs + 2
  /\ dupWrapper' = TRUE
  /\ innerRefs' = innerRefs + 1
  /\ opsLeft' = opsLeft - 1
  /\ UNCHANGED <<wrapperAlive, wrapperId, nextId, extRefs, cacheSlot, evicting,
                 threadHolding, uafHit, pendingLockRelease, unlockedZeroDrop>>

ReleaseAtomicKeep(t) ==
  /\ threadHolding[t] /= 0
  /\ ~pendingLockRelease[t]
  /\ extRefs > 1
  /\ extRefs' = extRefs - 1
  /\ threadHolding' = [threadHolding EXCEPT ![t] = 0]
  /\ UNCHANGED <<wrapperAlive, wrapperId, nextId, cacheSlot, evicting, innerRefs,
                 opsLeft, uafHit, dupWrapper, pendingLockRelease, unlockedZeroDrop>>

ReleaseCheckOne(t) ==
  /\ threadHolding[t] /= 0
  /\ ~pendingLockRelease[t]
  /\ extRefs = 1
  /\ pendingLockRelease' = [pendingLockRelease EXCEPT ![t] = TRUE]
  /\ UNCHANGED <<wrapperAlive, wrapperId, nextId, extRefs, cacheSlot, evicting, innerRefs,
                 threadHolding, opsLeft, uafHit, dupWrapper, unlockedZeroDrop>>

ReleaseLockFinal(t) ==
  /\ threadHolding[t] /= 0
  /\ pendingLockRelease[t]
  /\ pendingLockRelease' = [pendingLockRelease EXCEPT ![t] = FALSE]
  /\ threadHolding' = [threadHolding EXCEPT ![t] = 0]
  /\ IF extRefs > 1 THEN
       /\ extRefs' = extRefs - 1
       /\ UNCHANGED <<wrapperAlive, wrapperId, nextId, cacheSlot, evicting, innerRefs,
                      opsLeft, uafHit, dupWrapper, unlockedZeroDrop>>
     ELSE
       /\ extRefs' = 0
       /\ wrapperAlive' = FALSE
       /\ evicting' = TRUE
       /\ UNCHANGED <<wrapperId, nextId, cacheSlot, innerRefs,
                      opsLeft, uafHit, dupWrapper, unlockedZeroDrop>>

BuggyReleaseSkipLockOnOne(t) ==
  /\ AllowSkipLockOnOne
  /\ threadHolding[t] /= 0
  /\ ~pendingLockRelease[t]
  /\ extRefs = 1
  /\ extRefs' = 0
  /\ wrapperAlive' = FALSE
  /\ evicting' = TRUE
  /\ unlockedZeroDrop' = TRUE
  /\ threadHolding' = [threadHolding EXCEPT ![t] = 0]
  /\ UNCHANGED <<wrapperId, nextId, cacheSlot, innerRefs, opsLeft, uafHit,
                 dupWrapper, pendingLockRelease>>

EvictAndReleaseInner ==
  /\ evicting
  /\ evicting' = FALSE
  /\ cacheSlot' = 0
  /\ wrapperId' = 0
  /\ unlockedZeroDrop' = FALSE
  /\ innerRefs' = IF AllowDoubleInnerRelease /\ innerRefs >= 2 THEN innerRefs - 2 ELSE innerRefs - 1
  /\ UNCHANGED <<wrapperAlive, nextId, extRefs, threadHolding, opsLeft, uafHit,
                 dupWrapper, pendingLockRelease>>

TerminalIdle ==
  /\ opsLeft = 0
  /\ extRefs = 0
  /\ ~evicting
  /\ ~wrapperAlive
  /\ \A t \in Threads : ~pendingLockRelease[t]
  /\ UNCHANGED vars

Next ==
  \/ \E t \in Threads :
       \/ WrapGetNew(t)
       \/ AdoptNewWrapper(t)
       \/ WrapGetHit(t)
       \/ BuggyDuplicateWrapper(t)
       \/ ReleaseAtomicKeep(t)
       \/ ReleaseCheckOne(t)
       \/ ReleaseLockFinal(t)
       \/ BuggyReleaseSkipLockOnOne(t)
  \/ EvictAndReleaseInner
  \/ TerminalIdle

Spec == Init /\ [][Next]_vars

SpecProgress ==
  /\ Init
  /\ [][Next]_vars
  /\ WF_vars(EvictAndReleaseInner)
  /\ \A t \in Threads :
       /\ WF_vars(ReleaseAtomicKeep(t))
       /\ WF_vars(ReleaseCheckOne(t))
       /\ WF_vars(ReleaseLockFinal(t))

WrapperIdentityUnique ==
  /\ ~dupWrapper
  /\ \A t1, t2 \in Threads :
       (threadHolding[t1] /= 0 /\ threadHolding[t2] /= 0) => (threadHolding[t1] = threadHolding[t2])

NoUseAfterFreeOnCacheHit == ~uafHit

ExactInnerD3d9RefConservation ==
  innerRefs = InnerBaseRefs + (IF wrapperAlive \/ evicting THEN 1 ELSE 0)

PendingReleaseHoldsLiveRef ==
  \A t \in Threads :
    pendingLockRelease[t] => (threadHolding[t] /= 0 /\ wrapperAlive /\ extRefs >= 1)

EventuallyReclaimed ==
  (extRefs > 0 \/ evicting) ~>
    (extRefs = 0 /\ ~evicting /\ ~wrapperAlive /\ cacheSlot = 0 /\ innerRefs = InnerBaseRefs)

====
