---- MODULE PassStoreElisionRefinement ----
(*
 * Refinement model for dxmt9::direct_wire::predictEagerDsDiscardAspects
 * (src/dxmt9/metal/dxmt9_pass_store_elision.hpp).
 *
 * Models a TBDR tile depth buffer across multiple render passes and chunk
 * boundaries against an unelided StoreActionStore reference. Setting
 * MTLStoreActionDontCare discards tile contents into "Garbage"; a subsequent
 * load, partial clear, RAW read, or cross-chunk use must NEVER observe Garbage.
 *)
EXTENDS Naturals, Sequences

CONSTANT Mode
ASSUME Mode \in {"Normal", "ChunkEndDiscard", "PartialClearDiscard", "Hybrid"}

Regions == {"Full", "Edge"}
Vals == {0, 1, 2, 9}  (* 9 = Garbage discarded by TBDR DontCare *)
Ops == {"Draw1", "OtherDS", "Read", "FullClear", "PartialClear"}

LookaheadSafe(seq, idx) ==
  IF idx > Len(seq) THEN
    (Mode = "ChunkEndDiscard")
  ELSE LET op == seq[idx]
       IN IF op = "FullClear" THEN TRUE
          ELSE IF op = "PartialClear" THEN (Mode = "PartialClearDiscard")
          ELSE FALSE  (* OtherDS, Read, or nested Draw1 without full clear ahead *)

RECURSIVE PredictDiscard(_, _)
PredictDiscard(seq, idx) ==
  IF idx > Len(seq) THEN
    (Mode = "ChunkEndDiscard")
  ELSE LET op == seq[idx]
       IN IF op = "Draw1" THEN PredictDiscard(seq, idx + 1)
          ELSE IF op = "FullClear" THEN TRUE
          ELSE IF op = "PartialClear" THEN (Mode = "PartialClearDiscard")
          ELSE FALSE

RECURSIVE PredictDeferUnknown(_, _)
PredictDeferUnknown(seq, idx) ==
  IF idx > Len(seq) THEN
    (Mode = "Hybrid")
  ELSE LET op == seq[idx]
       IN IF op = "Draw1" THEN PredictDeferUnknown(seq, idx + 1)
          ELSE FALSE

TwoOpPlans == { <<a, b>> : a \in Ops, b \in Ops }
ThreeOpPlans == { <<a, b, c>> : a \in Ops, b \in Ops, c \in Ops }

VARIABLE s

Init ==
  s = [
    chunk |-> 0,
    plan |-> <<>>,
    cursor |-> 1,
    passOpen |-> FALSE,
    activeEagerDiscard |-> FALSE,
    activeDeferUnknown |-> FALSE,
    tile |-> [r \in Regions |-> 0],
    refTile |-> [r \in Regions |-> 0],
    sutMem |-> [r \in Regions |-> 0],
    refMem |-> [r \in Regions |-> 0],
    mismatch |-> FALSE
  ]

TypeOK ==
  /\ s.chunk \in 0..2
  /\ s.cursor \in 1..4
  /\ s.passOpen \in BOOLEAN
  /\ s.activeEagerDiscard \in BOOLEAN
  /\ s.activeDeferUnknown \in BOOLEAN
  /\ s.tile \in [Regions -> Vals]
  /\ s.refTile \in [Regions -> Vals]
  /\ s.sutMem \in [Regions -> Vals]
  /\ s.refMem \in [Regions -> Vals]
  /\ s.mismatch \in BOOLEAN

StartChunk(p) ==
  /\ s.chunk < 2
  /\ (~s.passOpen \/ (Mode = "Hybrid" /\ s.activeDeferUnknown))
  /\ s.cursor > Len(s.plan)
  /\ s' = [s EXCEPT
       !.chunk = s.chunk + 1,
       !.plan = p,
       !.cursor = 1
     ]

StepOp ==
  /\ s.cursor <= Len(s.plan)
  /\ LET op == s.plan[s.cursor]
     IN IF op = "Draw1" THEN
          IF s.passOpen THEN
            (* Continue in open pass *)
            LET nextTile == [r \in Regions |-> 1]
                nextRef == [r \in Regions |-> 1]
                bad == (nextTile # nextRef)
            IN s' = [s EXCEPT
                 !.cursor = s.cursor + 1,
                 !.tile = nextTile,
                 !.refTile = nextRef,
                 !.mismatch = s.mismatch \/ bad
               ]
          ELSE
            (* Open new pass on D1 and load current sutMem vs refMem *)
            LET eager == PredictDiscard(s.plan, s.cursor + 1)
                deferUnknown == ~eager /\ PredictDeferUnknown(s.plan, s.cursor + 1)
                badLoad == (s.sutMem # s.refMem)
                nextTile == [r \in Regions |-> 1]
                nextRef == [r \in Regions |-> 1]
            IN s' = [s EXCEPT
                 !.cursor = s.cursor + 1,
                 !.passOpen = TRUE,
                 !.activeEagerDiscard = eager,
                 !.activeDeferUnknown = deferUnknown,
                 !.tile = nextTile,
                 !.refTile = nextRef,
                 !.mismatch = s.mismatch \/ badLoad
               ]
        ELSE
          (* Close active pass first if open; FullClear can also elide deferred Unknown store *)
          LET canElideOnClose ==
                s.activeEagerDiscard \/ (s.activeDeferUnknown /\ op = "FullClear")
              closedSut == IF s.passOpen
                             THEN (IF canElideOnClose
                                     THEN [r \in Regions |-> 9]
                                     ELSE s.tile)
                             ELSE s.sutMem
              closedRef == IF s.passOpen THEN s.refTile ELSE s.refMem
          IN IF op = "OtherDS" THEN
               s' = [s EXCEPT
                 !.cursor = s.cursor + 1,
                 !.passOpen = FALSE,
                 !.activeEagerDiscard = FALSE,
                 !.activeDeferUnknown = FALSE,
                 !.sutMem = closedSut,
                 !.refMem = closedRef
               ]
             ELSE IF op = "Read" THEN
               LET badRead == (closedSut # closedRef)
               IN s' = [s EXCEPT
                    !.cursor = s.cursor + 1,
                    !.passOpen = FALSE,
                    !.activeEagerDiscard = FALSE,
                    !.activeDeferUnknown = FALSE,
                    !.sutMem = closedSut,
                    !.refMem = closedRef,
                    !.mismatch = s.mismatch \/ badRead
                  ]
             ELSE IF op = "FullClear" THEN
               LET cleared == [r \in Regions |-> 2]
               IN s' = [s EXCEPT
                    !.cursor = s.cursor + 1,
                    !.passOpen = FALSE,
                    !.activeEagerDiscard = FALSE,
                    !.activeDeferUnknown = FALSE,
                    !.sutMem = cleared,
                    !.refMem = cleared
                  ]
             ELSE (* PartialClear updates only Full region, preserves Edge *)
               LET newSut == [closedSut EXCEPT !["Full"] = 2]
                   newRef == [closedRef EXCEPT !["Full"] = 2]
               IN s' = [s EXCEPT
                    !.cursor = s.cursor + 1,
                    !.passOpen = FALSE,
                    !.activeEagerDiscard = FALSE,
                    !.activeDeferUnknown = FALSE,
                    !.sutMem = newSut,
                    !.refMem = newRef
                  ]

MidBoundaryClose ==
  /\ Mode = "Hybrid"
  /\ s.chunk > 0
  /\ s.passOpen
  /\ s.activeDeferUnknown
  /\ s.cursor > Len(s.plan)
  /\ s' = [s EXCEPT
       !.passOpen = FALSE,
       !.activeEagerDiscard = FALSE,
       !.activeDeferUnknown = FALSE,
       !.sutMem = s.tile,
       !.refMem = s.refTile
     ]

EndChunk ==
  /\ Mode # "Hybrid"
  /\ s.chunk > 0
  /\ s.cursor > Len(s.plan)
  /\ s.passOpen
  /\ LET closedSut == IF s.activeEagerDiscard
                        THEN [r \in Regions |-> 9]
                        ELSE s.tile
         closedRef == s.refTile
     IN s' = [s EXCEPT
          !.passOpen = FALSE,
          !.activeEagerDiscard = FALSE,
          !.activeDeferUnknown = FALSE,
          !.sutMem = closedSut,
          !.refMem = closedRef
        ]

Next ==
  \/ \E p \in TwoOpPlans : StartChunk(p)
  \/ StepOp
  \/ MidBoundaryClose
  \/ EndChunk

Spec == Init /\ [][Next]_s

ObservedDepthStencilMatchesReference == ~s.mismatch
Safety == TypeOK /\ ObservedDepthStencilMatchesReference
====
