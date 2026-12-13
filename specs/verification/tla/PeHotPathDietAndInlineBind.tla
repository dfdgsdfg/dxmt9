---- MODULE PeHotPathDietAndInlineBind ----
EXTENDS Naturals, FiniteSets, TLC

\* Models the three structural contracts introduced in the 32-bit x86 PE
\* `d3d9.dll` hot-path diet (Stages 1-3):
\*   1. `PeHotStateShadow::pendingCategoryMask_` 1-word summary synchronization
\*      across Transition, Maintenance (~Maintenance recompute), Consumer, and
\*      `tryAppendDirectSparseDrawRecord` fast/slow split (`anyCold`).
\*   2. Single-scan `PeConstDirtySummary` + UMA batch clear (`clearDirtyBitsNoRecompute`
\*      + `recomputeDirtyBounds`) preserving dirty bits `>= boundMaxConstF`.
\*   3. `PeHotChildHeader` vtable-guarded inline validation + non-virtual
\*      refcount swap (`refs > 1 ? --refs : Release()`).

CONSTANTS
  EnforceCategoryMaskSync,
  EnforceHighDirtyPreservation,
  EnforceVtableAndFinalRelease,
  MaxSteps

VARIABLES
  \* --- Contract 1: pendingCategoryMask_ vs concrete pending state ---
  rsPending,         \* BOOLEAN: render-state table non-empty
  coldTssPending,    \* BOOLEAN: cold TSS table non-empty
  coldRtMask,        \* SUBSET {0, 1}: cold RT slots dirty
  catMask,           \* SUBSET {"RS", "TSS", "RT"}
  catFault,          \* BOOLEAN: fast-path skipped a dirty cold category

  \* --- Contract 2: single-scan PeConstDirtySummary & UMA batch clear ---
  constDirtyLow,     \* BOOLEAN: dirty register < boundMaxConstF
  constDirtyHigh,    \* BOOLEAN: dirty register >= boundMaxConstF
  highDirtyLost,     \* BOOLEAN: UMA batch clear accidentally dropped high dirty bit

  \* --- Contract 3: PeHotChildHeader inline bind & non-virtual refcount ---
  boundObj,          \* 0 (none) | 1 (owned native) | 2 (owned native) | 3 (foreign)
  refs,              \* [1..2 -> 0..3]: refcounts of native objects 1 and 2
  destroyed,         \* [1..2 -> BOOLEAN]: whether virtual Release() ran at 1->0
  bindFault,         \* BOOLEAN: foreign bound inline or ref hit 0 without destroy

  stepCount

vars == <<rsPending, coldTssPending, coldRtMask, catMask, catFault,
          constDirtyLow, constDirtyHigh, highDirtyLost,
          boundObj, refs, destroyed, bindFault, stepCount>>

ColdCats == {"TSS", "RT"}

ExactCatMask ==
  (IF rsPending THEN {"RS"} ELSE {}) \union
  (IF coldTssPending THEN {"TSS"} ELSE {}) \union
  (IF coldRtMask # {} THEN {"RT"} ELSE {})

Init ==
  /\ rsPending = FALSE
  /\ coldTssPending = FALSE
  /\ coldRtMask = {}
  /\ catMask = {}
  /\ catFault = FALSE
  /\ constDirtyLow = FALSE
  /\ constDirtyHigh = FALSE
  /\ highDirtyLost = FALSE
  /\ boundObj = 0
  /\ refs = [o \in {1, 2} |-> 1]
  /\ destroyed = [o \in {1, 2} |-> FALSE]
  /\ bindFault = FALSE
  /\ stepCount = 0

\* --- Actions for Contract 1 ---
SetRenderState ==
  /\ stepCount < MaxSteps
  /\ rsPending' = TRUE
  /\ catMask' = catMask \union {"RS"}
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<coldTssPending, coldRtMask, catFault,
                 constDirtyLow, constDirtyHigh, highDirtyLost,
                 boundObj, refs, destroyed, bindFault>>

SetColdTss ==
  /\ stepCount < MaxSteps
  /\ coldTssPending' = TRUE
  /\ catMask' = IF EnforceCategoryMaskSync THEN catMask \union {"TSS"} ELSE catMask
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<rsPending, coldRtMask, catFault,
                 constDirtyLow, constDirtyHigh, highDirtyLost,
                 boundObj, refs, destroyed, bindFault>>

SetColdRt(slot) ==
  /\ stepCount < MaxSteps
  /\ coldRtMask' = coldRtMask \union {slot}
  /\ catMask' = IF EnforceCategoryMaskSync THEN catMask \union {"RT"} ELSE catMask
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<rsPending, coldTssPending, catFault,
                 constDirtyLow, constDirtyHigh, highDirtyLost,
                 boundObj, refs, destroyed, bindFault>>

\* Partial consume of one RT slot (e.g. Consumer::acceptRenderTarget(slot)):
\* must NOT clear "RT" from catMask while another RT slot remains pending.
AcceptSingleRt(slot) ==
  /\ stepCount < MaxSteps
  /\ slot \in coldRtMask
  /\ LET rem == coldRtMask \ {slot}
     IN /\ coldRtMask' = rem
        /\ catMask' = IF EnforceCategoryMaskSync
                      THEN (IF rem = {} THEN catMask \ {"RT"} ELSE catMask)
                      ELSE catMask \ {"RT"}
        /\ stepCount' = stepCount + 1
        /\ UNCHANGED <<rsPending, coldTssPending, catFault,
                       constDirtyLow, constDirtyHigh, highDirtyLost,
                       boundObj, refs, destroyed, bindFault>>

\* Draw using `anyCold == (catMask \intersect ColdCats) # {}`:
\* If `!anyCold`, fast path skips cold sections. If any cold state was actually
\* pending, that is a `catFault`!
EmitDraw ==
  /\ stepCount < MaxSteps
  /\ LET anyCold == (catMask \intersect ColdCats) # {}
         actualCold == coldTssPending \/ (coldRtMask # {})
         missedCold == (~anyCold) /\ actualCold
     IN /\ rsPending' = FALSE
        /\ coldTssPending' = IF anyCold THEN FALSE ELSE coldTssPending
        /\ coldRtMask' = IF anyCold THEN {} ELSE coldRtMask
        /\ catMask' = IF anyCold THEN {} ELSE (catMask \ {"RS"})
        /\ catFault' = (catFault \/ missedCold)
        /\ IF constDirtyLow
           THEN /\ constDirtyLow' = FALSE
                /\ constDirtyHigh' = IF EnforceHighDirtyPreservation
                                     THEN constDirtyHigh
                                     ELSE FALSE
                /\ highDirtyLost' = (highDirtyLost \/
                                     ((~EnforceHighDirtyPreservation) /\ constDirtyHigh))
           ELSE /\ UNCHANGED <<constDirtyLow, constDirtyHigh, highDirtyLost>>
        /\ stepCount' = stepCount + 1
        /\ UNCHANGED <<boundObj, refs, destroyed, bindFault>>

\* --- Actions for Contract 2 ---
WriteConstLow ==
  /\ stepCount < MaxSteps
  /\ constDirtyLow' = TRUE
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<rsPending, coldTssPending, coldRtMask, catMask, catFault,
                 constDirtyHigh, highDirtyLost, boundObj, refs, destroyed, bindFault>>

WriteConstHigh ==
  /\ stepCount < MaxSteps
  /\ constDirtyHigh' = TRUE
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<rsPending, coldTssPending, coldRtMask, catMask, catFault,
                 constDirtyLow, highDirtyLost, boundObj, refs, destroyed, bindFault>>

\* --- Actions for Contract 3 ---
\* Application releases its external reference on a currently bound native object,
\* dropping its refcount from 2 -> 1 (device holds the sole remaining ref).
AppReleaseBound ==
  /\ stepCount < MaxSteps
  /\ boundObj \in {1, 2}
  /\ refs[boundObj] > 1
  /\ refs' = [refs EXCEPT ![boundObj] = @ - 1]
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<rsPending, coldTssPending, coldRtMask, catMask, catFault,
                 constDirtyLow, constDirtyHigh, highDirtyLost,
                 boundObj, destroyed, bindFault>>

\* Fast inline bind of candidate object `obj` (1/2 = valid native, 3 = foreign).
FastBindObject(obj) ==
  /\ stepCount < MaxSteps
  /\ obj # boundObj
  /\ IF obj = 3
     THEN \* Foreign COM object: MUST miss vtable guard and be rejected!
          IF EnforceVtableAndFinalRelease
          THEN /\ stepCount' = stepCount + 1
               /\ UNCHANGED <<rsPending, coldTssPending, coldRtMask, catMask, catFault,
                              constDirtyLow, constDirtyHigh, highDirtyLost,
                              boundObj, refs, destroyed, bindFault>>
          ELSE /\ bindFault' = TRUE
               /\ boundObj' = 3
               /\ stepCount' = stepCount + 1
               /\ UNCHANGED <<rsPending, coldTssPending, coldRtMask, catMask, catFault,
                              constDirtyLow, constDirtyHigh, highDirtyLost, refs, destroyed>>
     ELSE /\ ~destroyed[obj]
          /\ refs[obj] > 0
          /\ LET prev == boundObj
                 afterInc == [refs EXCEPT ![obj] = @ + 1]
                 afterDec == IF prev \in {1, 2}
                             THEN [afterInc EXCEPT ![prev] = @ - 1]
                             ELSE afterInc
                 prevHitZero == (prev \in {1, 2}) /\ (afterDec[prev] = 0)
             IN /\ refs' = afterDec
                /\ boundObj' = obj
                /\ destroyed' = IF prevHitZero /\ EnforceVtableAndFinalRelease
                                THEN [destroyed EXCEPT ![prev] = TRUE]
                                ELSE destroyed
                /\ bindFault' = (bindFault \/ (prevHitZero /\ ~EnforceVtableAndFinalRelease))
                /\ stepCount' = stepCount + 1
                /\ UNCHANGED <<rsPending, coldTssPending, coldRtMask, catMask, catFault,
                               constDirtyLow, constDirtyHigh, highDirtyLost>>

Done ==
  /\ stepCount = MaxSteps
  /\ UNCHANGED vars

Next ==
  \/ SetRenderState
  \/ SetColdTss
  \/ \E s \in {0, 1} : SetColdRt(s)
  \/ \E s \in {0, 1} : AcceptSingleRt(s)
  \/ EmitDraw
  \/ WriteConstLow
  \/ WriteConstHigh
  \/ AppReleaseBound
  \/ \E o \in {1, 2, 3} : FastBindObject(o)
  \/ Done

Spec == Init /\ [][Next]_vars

CategoryMaskSound == (~catFault) /\ (catMask = ExactCatMask)
HighDirtyPreserved == ~highDirtyLost
InlineBindAndRefcountSafe ==
  /\ ~bindFault
  /\ boundObj # 3
  /\ \A o \in {1, 2} : (refs[o] = 0) <=> destroyed[o]

====
