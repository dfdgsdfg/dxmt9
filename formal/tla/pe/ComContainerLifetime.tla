---- MODULE ComContainerLifetime ----
EXTENDS Integers

\* Bounded temporal safety model for F-CORE-3.2:
\* Concurrent GetBackBuffer/GetSurfaceLevel, Release, Reset, and failed-Reset
\* interleavings on an implicit container (SwapChain/Texture) and its cached child
\* surface under D3DCREATE_MULTITHREADED.
\*
\* Verifies:
\*   1. NoDanglingParentPointer: whenever the child has an active external COM ref,
\*      the parent container is alive and holds its child-forwarded parent ref.
\*   2. NoPrematureChildDestroy: child is never destroyed while extRefs > 0 or
\*      the parent cache credit is still held.
\*   3. ExactParentCreditConservation: parent external refs never underflow or
\*      double-decrement on child release.

CONSTANTS
  MaxExtRefs,
  AllowDoubleDecrement,
  AllowOrphanedChildDestroy,
  PublishBeforeParentHold

VARIABLES
  parentAlive,
  parentAppRefs,
  parentChildHold,
  childAlive,
  childExtRefs,
  childCacheCredit,
  acquiringChild,
  doubleDecremented

vars == <<parentAlive, parentAppRefs, parentChildHold,
          childAlive, childExtRefs, childCacheCredit, acquiringChild, doubleDecremented>>

TypeOK ==
  /\ parentAlive \in BOOLEAN
  /\ parentAppRefs \in 0..2
  /\ parentChildHold \in -1..1
  /\ childAlive \in BOOLEAN
  /\ childExtRefs \in 0..MaxExtRefs
  /\ childCacheCredit \in 0..1
  /\ acquiringChild \in BOOLEAN
  /\ doubleDecremented \in BOOLEAN

Init ==
  /\ parentAlive = TRUE
  /\ parentAppRefs = 1
  /\ parentChildHold = 0
  /\ childAlive = TRUE
  /\ childExtRefs = 0
  /\ childCacheCredit = 1
  /\ acquiringChild = FALSE
  /\ doubleDecremented = FALSE

\* App acquires child via GetBackBuffer / GetSurfaceLevel while parent is alive and caches child.
\* On 0->1 external edge, child acquires its forwarded hold on parent.
BeginFirstAcquire ==
  /\ parentAlive
  /\ childAlive
  /\ childCacheCredit = 1
  /\ childExtRefs = 0
  /\ ~acquiringChild
  /\ acquiringChild' = TRUE
  /\ parentChildHold' = IF PublishBeforeParentHold THEN 0 ELSE 1
  /\ childExtRefs' = IF PublishBeforeParentHold THEN 1 ELSE 0
  /\ UNCHANGED <<parentAlive, parentAppRefs, childAlive, childCacheCredit, doubleDecremented>>

FinishFirstAcquire ==
  /\ acquiringChild
  /\ childExtRefs' = 1
  /\ parentChildHold' = 1
  /\ acquiringChild' = FALSE
  /\ UNCHANGED <<parentAlive, parentAppRefs, childAlive, childCacheCredit, doubleDecremented>>

AddRefChild ==
  /\ childAlive
  /\ childExtRefs > 0
  /\ childExtRefs < MaxExtRefs
  /\ childExtRefs' = childExtRefs + 1
  /\ UNCHANGED <<parentChildHold, acquiringChild>>
  /\ UNCHANGED <<parentAlive, parentAppRefs, childAlive, childCacheCredit, doubleDecremented>>

\* App calls Release() on child. On 1->0 external edge, releases parentChildHold.
\* Destroys child ONLY if childExtRefs' = 0 /\ childCacheCredit = 0.
ReleaseChildExternal ==
  /\ childAlive
  /\ ~acquiringChild
  /\ UNCHANGED acquiringChild
  /\ childExtRefs > 0
  /\ childExtRefs' = childExtRefs - 1
  /\ IF childExtRefs = 1 THEN
       /\ parentChildHold' = 0
       /\ parentAlive' = (parentAppRefs > 0)
     ELSE
       /\ parentChildHold' = parentChildHold
       /\ parentAlive' = parentAlive
  /\ childAlive' = ~((childExtRefs - 1 = 0) /\ (childCacheCredit = 0))
  /\ UNCHANGED <<parentAppRefs, childCacheCredit, doubleDecremented>>

\* Negative-control fault: double-decrement of parentChildHold when already 0.
BuggyDoubleDecrementParent ==
  /\ AllowDoubleDecrement
  /\ UNCHANGED acquiringChild
  /\ childAlive
  /\ parentChildHold = 0
  /\ parentChildHold' = parentChildHold - 1
  /\ doubleDecremented' = TRUE
  /\ UNCHANGED <<parentAlive, parentAppRefs, childAlive, childExtRefs, childCacheCredit>>

\* Reset / Parent teardown drops parent's private cache credit on the child.
\* Destroys child ONLY if childExtRefs = 0.
ParentDropCacheCredit ==
  /\ childAlive
  /\ childCacheCredit = 1
  /\ childCacheCredit' = 0
  /\ childAlive' = (childExtRefs > 0 \/ acquiringChild)
  /\ UNCHANGED acquiringChild
  /\ UNCHANGED <<parentAlive, parentAppRefs, parentChildHold, childExtRefs, doubleDecremented>>

\* App releases its direct ref on parent. Parent stays alive while parentChildHold = 1
\* (unless AllowOrphanedChildDestroy fault is enabled).
ReleaseParentAppRef ==
  /\ parentAlive
  /\ parentAppRefs > 0
  /\ parentAppRefs' = parentAppRefs - 1
  /\ UNCHANGED acquiringChild
  /\ IF AllowOrphanedChildDestroy /\ childExtRefs > 0 THEN
       parentAlive' = FALSE
     ELSE
       parentAlive' = ((parentAppRefs - 1 > 0) \/ (parentChildHold > 0))
  /\ UNCHANGED <<parentChildHold, childAlive, childExtRefs, childCacheCredit, doubleDecremented>>

\* Terminal absorbing idle once both parent and child are destroyed
TerminalIdle ==
  /\ ~parentAlive
  /\ ~childAlive
  /\ UNCHANGED vars

Next ==
  \/ BeginFirstAcquire
  \/ FinishFirstAcquire
  \/ AddRefChild
  \/ ReleaseChildExternal
  \/ BuggyDoubleDecrementParent
  \/ ParentDropCacheCredit
  \/ ReleaseParentAppRef
  \/ TerminalIdle

Spec == Init /\ [][Next]_vars

\* Safety Invariants
NoDanglingParentPointer == (childExtRefs > 0) => (parentAlive /\ parentChildHold = 1)
NoPrematureChildDestroy == (~childAlive) => (childExtRefs = 0 /\ childCacheCredit = 0 /\ ~acquiringChild)
ExactParentCreditConservation ==
  /\ parentChildHold >= 0
  /\ (parentChildHold = 1) => parentAlive
  /\ (childExtRefs = 0 /\ ~acquiringChild) => (parentChildHold = 0)

====
