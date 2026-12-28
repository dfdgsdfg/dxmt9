---- MODULE ChunkPassDagRefinement ----
(*
 * Refinement model for dxmt9::direct_wire::ChunkPassDag
 * (src/dxmt9/metal/dxmt9_chunk_pass_dag.hpp).
 *
 * Models a TBDR tile renderer across multiple passes (Color RT0, RT1 and
 * Depth/Stencil planes Depth, Stencil) within and across chunk boundaries against
 * an unelided StoreActionStore reference:
 *  - Backward liveness elides Color/Depth/Stencil stores (DontCare -> 9 = Garbage)
 *    across intervening passes when a full-coverage overwrite follows without
 *    any intervening sample, partial clear, or chunk-end boundary.
 *  - Unused-stencil pruning omits stencil attachment when a pass neither enables
 *    stencil nor clears stencil, leaving DRAM Stencil untouched.
 *)
EXTENDS Naturals, Sequences

CONSTANT Mode
ASSUME Mode \in {"Normal", "IgnoreInterveningSample", "ChunkEndColorDiscard",
                 "PartialDrawKillsLive"}

Surfaces == {"RT0", "RT1", "Depth", "Stencil"}
Regions == {"Full", "Edge"}
Vals == {0, 1, 2, 9}  (* 9 = Garbage discarded by TBDR DontCare *)

Ops == {
  "DrawRT0_NoStencil",     (* writes RT0, Depth; omits Stencil; samples none *)
  "DrawRT0_FullOverwrite", (* opaque fullscreen overwrite of RT0; LoadActionDontCare *)
  "DrawRT0_WithStencil",   (* writes RT0, Depth, Stencil; samples none *)
  "DrawRT1_SampleRT0",     (* writes RT1; no DS; samples RT0 *)
  "FullClearRT0_DS",       (* full-region clear of RT0, Depth, Stencil *)
  "PartialClearRT0_DS",    (* Edge-preserving partial clear of RT0, Depth, Stencil *)
  "SurfaceRead"            (* host/present read observing all surfaces *)
}

OpSampled(op) ==
  IF op = "DrawRT1_SampleRT0" /\ Mode # "IgnoreInterveningSample"
    THEN {"RT0"}
    ELSE {}

OpClearedFull(op) ==
  IF op = "FullClearRT0_DS"
    THEN {"RT0", "Depth", "Stencil"}
    ELSE {}

OpReadsMem(op) ==
  IF op = "DrawRT1_SampleRT0" THEN {"RT0"}
  ELSE IF op = "PartialClearRT0_DS" THEN {"RT0", "Depth", "Stencil"}
  ELSE IF op = "SurfaceRead" THEN Surfaces
  ELSE {}

OpIsDraw(op) ==
  op \in {"DrawRT0_NoStencil", "DrawRT0_FullOverwrite", "DrawRT0_WithStencil", "DrawRT1_SampleRT0"}

OpWrites(op) ==
  IF op = "DrawRT0_NoStencil" THEN {"RT0", "Depth"}
  ELSE IF op = "DrawRT0_FullOverwrite" THEN {"RT0"}
  ELSE IF op = "DrawRT0_WithStencil" THEN {"RT0", "Depth", "Stencil"}
  ELSE IF op = "DrawRT1_SampleRT0" THEN {"RT1"}
  ELSE {}

OpFullOverwrites(op) ==
  IF op = "DrawRT0_FullOverwrite" THEN {"RT0"}
  ELSE {}

(* Backward liveness starting at record `idx` within `seq`. Returns subset of Surfaces LIVE. *)
RECURSIVE BackwardLive(_, _)
BackwardLive(seq, idx) ==
  IF idx > Len(seq) THEN
    IF Mode = "ChunkEndColorDiscard"
      THEN {"Depth", "Stencil"}
      ELSE Surfaces
  ELSE
    LET op == seq[idx]
        after == BackwardLive(seq, idx + 1)
    IN IF op = "FullClearRT0_DS" THEN
         after \ OpClearedFull(op)
       ELSE IF op = "PartialClearRT0_DS" THEN
         after \cup {"RT0", "Depth", "Stencil"}
       ELSE IF op = "SurfaceRead" THEN
         Surfaces
       ELSE IF op = "DrawRT0_FullOverwrite" THEN
         (after \ OpFullOverwrites(op)) \cup OpSampled(op)
       ELSE IF op = "DrawRT0_NoStencil" /\ Mode = "PartialDrawKillsLive" THEN
         (after \ {"RT0"}) \cup OpSampled(op) \cup {"Depth"}
       ELSE
         (* Draw op: keeps after-live, kills nothing unless full overwrite/clear, adds reads/writes loaded *)
         after \cup OpSampled(op) \cup OpWrites(op)

DiscardMaskForDraw(seq, cursor) ==
  LET op == seq[cursor]
      liveAfter == BackwardLive(seq, cursor + 1)
  IN { surf \in OpWrites(op) : surf \notin liveAfter }

Plans == { <<a, b, c>> : a \in Ops, b \in Ops, c \in Ops }

VARIABLE s

Init ==
  s = [
    chunk |-> 0,
    plan |-> <<>>,
    cursor |-> 1,
    sutMem |-> [u \in Surfaces |-> [r \in Regions |-> 0]],
    refMem |-> [u \in Surfaces |-> [r \in Regions |-> 0]],
    mismatch |-> FALSE
  ]

TypeOK ==
  /\ s.chunk \in 0..2
  /\ s.cursor \in 1..4
  /\ s.sutMem \in [Surfaces -> [Regions -> Vals]]
  /\ s.refMem \in [Surfaces -> [Regions -> Vals]]
  /\ s.mismatch \in BOOLEAN

StartChunk(p) ==
  /\ s.chunk < 2
  /\ s.cursor > Len(s.plan)
  /\ s' = [s EXCEPT
       !.chunk = s.chunk + 1,
       !.plan = p,
       !.cursor = 1
     ]

StepOp ==
  /\ s.cursor <= Len(s.plan)
  /\ LET op == s.plan[s.cursor]
     IN IF OpIsDraw(op) THEN
          LET reads == OpReadsMem(op)
              badRead == \E u \in reads : s.sutMem[u] # s.refMem[u]
              writes == OpWrites(op)
              (* Unwritten/unattached surfaces remain untouched in memory! *)
              (* Written surfaces load -> write 1 -> store (or discard to 9). *)
              discards == DiscardMaskForDraw(s.plan, s.cursor)
              nextSut == [u \in Surfaces |->
                           IF u \in writes THEN
                             (IF u \in discards
                                THEN [r \in Regions |-> 9]
                                ELSE [r \in Regions |-> 1])
                           ELSE s.sutMem[u]]
              nextRef == [u \in Surfaces |->
                           IF u \in writes THEN [r \in Regions |-> 1]
                           ELSE s.refMem[u]]
              (* If a written surface relies on load preservation on partial write, *)
              (* check sutMem vs refMem on load as well. Full opaque overwrite skips load. *)
              badLoad == \E u \in (writes \ OpFullOverwrites(op)) : s.sutMem[u] # s.refMem[u]
          IN s' = [s EXCEPT
               !.cursor = s.cursor + 1,
               !.sutMem = nextSut,
               !.refMem = nextRef,
               !.mismatch = s.mismatch \/ badRead \/ badLoad
             ]
        ELSE IF op = "FullClearRT0_DS" THEN
          LET cleared == {"RT0", "Depth", "Stencil"}
              nextSut == [u \in Surfaces |->
                           IF u \in cleared THEN [r \in Regions |-> 2] ELSE s.sutMem[u]]
              nextRef == [u \in Surfaces |->
                           IF u \in cleared THEN [r \in Regions |-> 2] ELSE s.refMem[u]]
          IN s' = [s EXCEPT
               !.cursor = s.cursor + 1,
               !.sutMem = nextSut,
               !.refMem = nextRef
             ]
        ELSE IF op = "PartialClearRT0_DS" THEN
          LET cleared == {"RT0", "Depth", "Stencil"}
              (* Partial clear preserves Edge; if Edge was Garbage (9), mismatch triggers! *)
              nextSut == [u \in Surfaces |->
                           IF u \in cleared THEN [s.sutMem[u] EXCEPT !["Full"] = 2] ELSE s.sutMem[u]]
              nextRef == [u \in Surfaces |->
                           IF u \in cleared THEN [s.refMem[u] EXCEPT !["Full"] = 2] ELSE s.refMem[u]]
              badEdge == \E u \in cleared : nextSut[u]["Edge"] # nextRef[u]["Edge"]
          IN s' = [s EXCEPT
               !.cursor = s.cursor + 1,
               !.sutMem = nextSut,
               !.refMem = nextRef,
               !.mismatch = s.mismatch \/ badEdge
             ]
        ELSE (* SurfaceRead *)
          LET badObs == (s.sutMem # s.refMem)
          IN s' = [s EXCEPT
               !.cursor = s.cursor + 1,
               !.mismatch = s.mismatch \/ badObs
             ]

Next ==
  \/ \E p \in Plans : StartChunk(p)
  \/ StepOp

Spec == Init /\ [][Next]_s

ObservedMemoryMatchesReference == ~s.mismatch
Safety == TypeOK /\ ObservedMemoryMatchesReference
====
