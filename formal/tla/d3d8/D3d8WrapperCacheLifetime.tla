---- MODULE D3d8WrapperCacheLifetime ----
EXTENDS Integers

\* Bounded temporal safety & progress model for F-D3D8-1.4 (R-D3D8-11.1):
\* Concurrent / interleaved WrapGet (lookup/insert in inner D3D9 private-data
\* cache), Release, cache eviction, and Reset invalidation across 2 app threads
\* sharing one canonical D3D8 wrapper per inner D3D9 object.
\*
\* Fault toggles drive named *.counterexample.cfg negative controls:
\*   - AllowEvictAfterDestroy: leaves cacheSlot stale after wrapperAlive becomes FALSE.
\*   - AllowDuplicateWrapper: allocates a second wrapper while cacheSlot is occupied.
\*   - AllowDoubleInnerRelease: decrements inner D3D9 refcount twice on eviction.

CONSTANTS
  Threads,
  InnerBaseRefs,
  MaxAllocs,
  AllowEvictAfterDestroy,
  AllowDuplicateWrapper,
  AllowDoubleInnerRelease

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
  dupWrapper

vars == <<wrapperAlive, wrapperId, nextId, extRefs, cacheSlot, evicting,
          innerRefs, threadHolding, opsLeft, uafHit, dupWrapper>>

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
  /\ UNCHANGED <<evicting, uafHit, dupWrapper>>

WrapGetHit(t) ==
  /\ opsLeft > 0
  /\ threadHolding[t] = 0
  /\ cacheSlot /= 0
  /\ (~evicting \/ AllowEvictAfterDestroy)
  /\ IF wrapperAlive THEN
       /\ extRefs < 2
       /\ extRefs' = extRefs + 1
       /\ threadHolding' = [threadHolding EXCEPT ![t] = cacheSlot]
       /\ opsLeft' = opsLeft - 1
       /\ UNCHANGED <<wrapperAlive, wrapperId, nextId, cacheSlot, evicting, innerRefs, uafHit, dupWrapper>>
     ELSE
       /\ uafHit' = TRUE
       /\ opsLeft' = opsLeft - 1
       /\ UNCHANGED <<wrapperAlive, wrapperId, nextId, extRefs, cacheSlot, evicting, innerRefs, threadHolding, dupWrapper>>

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
  /\ UNCHANGED <<wrapperAlive, wrapperId, nextId, extRefs, cacheSlot, evicting, threadHolding, uafHit>>

ReleaseKeep(t) ==
  /\ threadHolding[t] /= 0
  /\ extRefs > 1
  /\ extRefs' = extRefs - 1
  /\ threadHolding' = [threadHolding EXCEPT ![t] = 0]
  /\ UNCHANGED <<wrapperAlive, wrapperId, nextId, cacheSlot, evicting, innerRefs, opsLeft, uafHit, dupWrapper>>

ReleaseFinalRef(t) ==
  /\ threadHolding[t] /= 0
  /\ extRefs = 1
  /\ extRefs' = 0
  /\ wrapperAlive' = FALSE
  /\ evicting' = TRUE
  /\ threadHolding' = [threadHolding EXCEPT ![t] = 0]
  /\ UNCHANGED <<wrapperId, nextId, cacheSlot, innerRefs, opsLeft, uafHit, dupWrapper>>

EvictAndReleaseInner ==
  /\ evicting
  /\ evicting' = FALSE
  /\ cacheSlot' = 0
  /\ wrapperId' = 0
  /\ innerRefs' = IF AllowDoubleInnerRelease /\ innerRefs >= 2 THEN innerRefs - 2 ELSE innerRefs - 1
  /\ UNCHANGED <<wrapperAlive, nextId, extRefs, threadHolding, opsLeft, uafHit, dupWrapper>>

TerminalIdle ==
  /\ opsLeft = 0
  /\ extRefs = 0
  /\ ~evicting
  /\ ~wrapperAlive
  /\ UNCHANGED vars

Next ==
  \/ \E t \in Threads :
       \/ WrapGetNew(t)
       \/ WrapGetHit(t)
       \/ BuggyDuplicateWrapper(t)
       \/ ReleaseKeep(t)
       \/ ReleaseFinalRef(t)
  \/ EvictAndReleaseInner
  \/ TerminalIdle

Spec == Init /\ [][Next]_vars

SpecProgress ==
  /\ Init
  /\ [][Next]_vars
  /\ WF_vars(EvictAndReleaseInner)
  /\ \A t \in Threads : WF_vars(ReleaseKeep(t)) /\ WF_vars(ReleaseFinalRef(t))

WrapperIdentityUnique ==
  /\ ~dupWrapper
  /\ \A t1, t2 \in Threads :
       (threadHolding[t1] /= 0 /\ threadHolding[t2] /= 0) => (threadHolding[t1] = threadHolding[t2])

NoUseAfterFreeOnCacheHit == ~uafHit

ExactInnerD3d9RefConservation ==
  innerRefs = InnerBaseRefs + (IF wrapperAlive \/ evicting THEN 1 ELSE 0)

EventuallyReclaimed ==
  (extRefs > 0 \/ evicting) ~>
    (extRefs = 0 /\ ~evicting /\ ~wrapperAlive /\ cacheSlot = 0 /\ innerRefs = InnerBaseRefs)

====
