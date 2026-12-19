---- MODULE TextureMigrationAndHeapReclaim ----
EXTENDS Naturals

\* Bounded temporal safety model for F-BACK-3.2 (in-flight texture storage/usage
\* promotion transaction) and F-BACK-3.4 (MTLHeap deferred reclamation waterline).
\*
\* Verifies:
\*   1. PublishedBackingHasLiveTexels: any published promoted texture backing
\*      contains the copied live texel generation (never dropped copy).
\*   2. NoPrematureOldBackingFree: replaced texture backings are never freed
\*      while their lastUsedSeq exceeds completedSeq.
\*   3. NoPrematureHeapReclaim: an MTLHeap is never reclaimed while any member
\*      is still live OR its lastUsedSeq exceeds completedSeq.

CONSTANTS
  MaxSeq,
  AllowPrematureOldFree,
  AllowDroppedCopy,
  AllowPrematureHeapReclaim

VARIABLES
  nextSeq,
  completedSeq,
  \* Texture migration state:
  \*   texGen          : live texel generation written to active backing
  \*   activeBackingGen: texel generation actually present in published backing
  \*   activeLastSeq   : highest GPU seq referencing active backing
  \*   migState        : "Idle" | "Allocated" | "Copied"
  \*   stagedGen       : texel generation in newly allocated promotion backing
  \*   oldRetired      : BOOLEAN (whether a replaced backing awaits GPU completion)
  \*   oldLastSeq      : highest GPU seq referencing replaced backing
  \*   prematureOldFreed: BOOLEAN (fault latch)
  texGen,
  activeBackingGen,
  activeLastSeq,
  migState,
  stagedGen,
  oldRetired,
  oldLastSeq,
  prematureOldFreed,
  \* MTLHeap state:
  \*   heapState       : "Live" | "Reclaimed"
  \*   heapLiveMembers : 0..2
  \*   heapLastSeq     : highest GPU seq referencing any member of the heap
  \*   prematureHeapReclaimed: BOOLEAN (fault latch)
  heapState,
  heapLiveMembers,
  heapLastSeq,
  prematureHeapReclaimed

vars == <<nextSeq, completedSeq,
          texGen, activeBackingGen, activeLastSeq, migState, stagedGen,
          oldRetired, oldLastSeq, prematureOldFreed,
          heapState, heapLiveMembers, heapLastSeq, prematureHeapReclaimed>>

TypeOK ==
  /\ nextSeq \in 1..(MaxSeq + 1)
  /\ completedSeq \in 0..MaxSeq
  /\ texGen \in 1..2
  /\ activeBackingGen \in 0..2
  /\ activeLastSeq \in 0..MaxSeq
  /\ migState \in {"Idle", "Allocated", "Copied"}
  /\ stagedGen \in 0..2
  /\ oldRetired \in BOOLEAN
  /\ oldLastSeq \in 0..MaxSeq
  /\ prematureOldFreed \in BOOLEAN
  /\ heapState \in {"Live", "Reclaimed"}
  /\ heapLiveMembers \in 0..2
  /\ heapLastSeq \in 0..MaxSeq
  /\ prematureHeapReclaimed \in BOOLEAN

Init ==
  /\ nextSeq = 1
  /\ completedSeq = 0
  /\ texGen = 1
  /\ activeBackingGen = 1
  /\ activeLastSeq = 0
  /\ migState = "Idle"
  /\ stagedGen = 0
  /\ oldRetired = FALSE
  /\ oldLastSeq = 0
  /\ prematureOldFreed = FALSE
  /\ heapState = "Live"
  /\ heapLiveMembers = 1
  /\ heapLastSeq = 0
  /\ prematureHeapReclaimed = FALSE

\* Draw uses active texture backing at nextSeq
UseTextureInDraw ==
  /\ nextSeq <= MaxSeq
  /\ activeLastSeq' = nextSeq
  /\ nextSeq' = nextSeq + 1
  /\ UNCHANGED <<completedSeq, texGen, activeBackingGen, migState, stagedGen,
                 oldRetired, oldLastSeq, prematureOldFreed,
                 heapState, heapLiveMembers, heapLastSeq, prematureHeapReclaimed>>

\* Begin storage/usage promotion transaction (allocate promoted backing)
BeginMigration ==
  /\ migState = "Idle"
  /\ ~oldRetired
  /\ migState' = "Allocated"
  /\ stagedGen' = 0
  /\ UNCHANGED <<nextSeq, completedSeq, texGen, activeBackingGen, activeLastSeq,
                 oldRetired, oldLastSeq, prematureOldFreed,
                 heapState, heapLiveMembers, heapLastSeq, prematureHeapReclaimed>>

\* Copy live texels into promoted backing before publishing
CopyTexelsToStaged ==
  /\ migState = "Allocated"
  /\ stagedGen' = texGen
  /\ migState' = "Copied"
  /\ UNCHANGED <<nextSeq, completedSeq, texGen, activeBackingGen, activeLastSeq,
                 oldRetired, oldLastSeq, prematureOldFreed,
                 heapState, heapLiveMembers, heapLastSeq, prematureHeapReclaimed>>

\* Publish promoted backing (only legal after copy; negative control bypasses copy)
PublishMigratedBacking ==
  /\ (migState = "Copied" \/ (AllowDroppedCopy /\ migState = "Allocated"))
  /\ activeBackingGen' = stagedGen
  /\ oldRetired' = TRUE
  /\ oldLastSeq' = activeLastSeq
  /\ activeLastSeq' = 0
  /\ migState' = "Idle"
  /\ stagedGen' = 0
  /\ UNCHANGED <<nextSeq, completedSeq, texGen, prematureOldFreed,
                 heapState, heapLiveMembers, heapLastSeq, prematureHeapReclaimed>>

\* Reclaim replaced old backing (only legal once completedSeq >= oldLastSeq)
ReclaimOldBacking ==
  /\ oldRetired
  /\ (oldLastSeq <= completedSeq \/ AllowPrematureOldFree)
  /\ prematureOldFreed' = (prematureOldFreed \/ (oldLastSeq > completedSeq))
  /\ oldRetired' = FALSE
  /\ oldLastSeq' = 0
  /\ UNCHANGED <<nextSeq, completedSeq, texGen, activeBackingGen, activeLastSeq,
                 migState, stagedGen,
                 heapState, heapLiveMembers, heapLastSeq, prematureHeapReclaimed>>

\* Heap member used in GPU draw & then released
UseHeapMemberInDraw ==
  /\ heapState = "Live"
  /\ heapLiveMembers > 0
  /\ nextSeq <= MaxSeq
  /\ heapLastSeq' = nextSeq
  /\ nextSeq' = nextSeq + 1
  /\ UNCHANGED <<completedSeq, texGen, activeBackingGen, activeLastSeq, migState, stagedGen,
                 oldRetired, oldLastSeq, prematureOldFreed,
                 heapState, heapLiveMembers, prematureHeapReclaimed>>

ReleaseHeapMember ==
  /\ heapState = "Live"
  /\ heapLiveMembers > 0
  /\ heapLiveMembers' = heapLiveMembers - 1
  /\ UNCHANGED <<nextSeq, completedSeq, texGen, activeBackingGen, activeLastSeq, migState, stagedGen,
                 oldRetired, oldLastSeq, prematureOldFreed,
                 heapState, heapLastSeq, prematureHeapReclaimed>>

\* Reclaim empty MTLHeap (only legal when heapLiveMembers = 0 /\ heapLastSeq <= completedSeq)
ReclaimEmptyHeap ==
  /\ heapState = "Live"
  /\ heapLiveMembers = 0
  /\ (heapLastSeq <= completedSeq \/ AllowPrematureHeapReclaim)
  /\ prematureHeapReclaimed' = (prematureHeapReclaimed \/ (heapLastSeq > completedSeq))
  /\ heapState' = "Reclaimed"
  /\ UNCHANGED <<nextSeq, completedSeq, texGen, activeBackingGen, activeLastSeq, migState, stagedGen,
                 oldRetired, oldLastSeq, prematureOldFreed,
                 heapLiveMembers, heapLastSeq>>

\* Advance GPU completion waterline monotonically up to nextSeq - 1
AdvanceGpu ==
  /\ completedSeq + 1 < nextSeq
  /\ completedSeq' = completedSeq + 1
  /\ UNCHANGED <<nextSeq, texGen, activeBackingGen, activeLastSeq, migState, stagedGen,
                 oldRetired, oldLastSeq, prematureOldFreed,
                 heapState, heapLiveMembers, heapLastSeq, prematureHeapReclaimed>>

Next ==
  \/ UseTextureInDraw
  \/ BeginMigration
  \/ CopyTexelsToStaged
  \/ PublishMigratedBacking
  \/ ReclaimOldBacking
  \/ UseHeapMemberInDraw
  \/ ReleaseHeapMember
  \/ ReclaimEmptyHeap
  \/ AdvanceGpu

Spec == Init /\ [][Next]_vars

\* Safety Invariants
PublishedBackingHasLiveTexels == activeBackingGen = texGen
NoPrematureOldBackingFree == ~prematureOldFreed
NoPrematureHeapReclaim == ~prematureHeapReclaimed

====
