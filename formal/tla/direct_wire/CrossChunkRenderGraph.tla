---- MODULE CrossChunkRenderGraph ----
(*
 * Safety model for DXMT9 Cross-Chunk Frame Render Graph (TBDR).
 *
 * Models two consecutive command chunks (Chunk0 + lookahead Chunk1) over
 * two attachments ("Color0", "Depth"), verifying that:
 *  - Backward liveness propagates through Chunk1 lookahead (Sampling, Load,
 *    Barrier, FullClear), Present (reads Color0; kills Depth iff dsDiscardable),
 *    and Query (no read).
 *  - Chunk0 pass store elision (`optMem = 0` for discarded vs `1` for stored)
 *    never drops a value later observed by Present or Chunk1 (`refMem = 1`).
 *
 * Counterexamples:
 *  - IgnoreLookaheadSample = TRUE: discards attachment in Chunk0 before a
 *    cross-chunk sample in Chunk1 -> ObservedMemoryMatchesReference violated.
 *  - IgnorePresentRead = TRUE: discards Color0 before Present ->
 *    ObservedMemoryMatchesReference violated.
 *  - DiscardOnPartialSurfaceOp = TRUE: discards Color0 before a partial
 *    ColorFill or self-copy StretchRect -> ObservedMemoryMatchesReference violated.
 *  - DiscardNonDiscardableDsAtPresent = TRUE: discards non-discardable Depth
 *    at Present before a Chunk1 depth read -> ObservedMemoryMatchesReference violated.
 *)
EXTENDS Naturals

CONSTANTS
  IgnoreLookaheadSample,
  IgnorePresentRead,
  DiscardOnPartialSurfaceOp,
  DiscardNonDiscardableDsAtPresent,
  DiscardOnPartialLookaheadClear

ASSUME IgnoreLookaheadSample \in BOOLEAN
ASSUME IgnorePresentRead \in BOOLEAN
ASSUME DiscardOnPartialSurfaceOp \in BOOLEAN
ASSUME DiscardNonDiscardableDsAtPresent \in BOOLEAN
ASSUME DiscardOnPartialLookaheadClear \in BOOLEAN

Attachments == {"Color0", "Depth"}
Chunk1Ops == {
  "FullClearAll",
  "FullSurfaceOpOverwriteColor",
  "PartialSurfaceOpColor",
  "SampleColorThenClearAll",
  "SampleDepthThenClearAll",
  "PassLoadBoth",
  "PendingClearOnlyFullDepth",
  "PendingClearOnlyPartialDepth",
  "Barrier"
}

VARIABLES
  pc,
  chunk0HasQuery,
  chunk0HasPresent,
  dsDiscardable,
  chunk1Op,
  liveAfterPass0,
  refMem,
  optMem,
  mismatch

vars == <<pc, chunk0HasQuery, chunk0HasPresent, dsDiscardable, chunk1Op,
          liveAfterPass0, refMem, optMem, mismatch>>

TypeInvariant ==
  /\ pc \in {"RunChunk0", "RunPresent", "RunChunk1", "Done"}
  /\ chunk0HasQuery \in BOOLEAN
  /\ chunk0HasPresent \in BOOLEAN
  /\ dsDiscardable \in BOOLEAN
  /\ chunk1Op \in Chunk1Ops
  /\ liveAfterPass0 \subseteq Attachments
  /\ refMem \in [Attachments -> {0, 1}]
  /\ optMem \in [Attachments -> {0, 1}]
  /\ mismatch \in BOOLEAN

LiveBeforeChunk1(op) ==
  CASE op = "FullClearAll" -> {}
    [] op = "FullSurfaceOpOverwriteColor" -> {"Depth"}
    [] op = "PartialSurfaceOpColor" ->
         IF DiscardOnPartialSurfaceOp THEN {"Depth"} ELSE {"Color0", "Depth"}
    [] op = "SampleColorThenClearAll" ->
         IF IgnoreLookaheadSample THEN {} ELSE {"Color0"}
    [] op = "SampleDepthThenClearAll" ->
         IF IgnoreLookaheadSample THEN {} ELSE {"Depth"}
    [] op = "PassLoadBoth" -> {"Color0", "Depth"}
    [] op = "PendingClearOnlyFullDepth" -> {"Color0"}
    [] op = "PendingClearOnlyPartialDepth" ->
         IF DiscardOnPartialLookaheadClear THEN {"Color0"} ELSE {"Color0", "Depth"}
    [] OTHER -> {"Color0", "Depth"} \* "Barrier"

Chunk1Reads(op) ==
  CASE op = "FullClearAll" -> {}
    [] op = "FullSurfaceOpOverwriteColor" -> {}
    [] op = "PartialSurfaceOpColor" -> {"Color0"}
    [] op = "SampleColorThenClearAll" -> {"Color0"}
    [] op = "SampleDepthThenClearAll" -> {"Depth"}
    [] op = "PassLoadBoth" -> {"Color0", "Depth"}
    [] op = "PendingClearOnlyFullDepth" -> {"Color0"}
    [] op = "PendingClearOnlyPartialDepth" -> {"Color0", "Depth"}
    [] OTHER -> {"Color0", "Depth"} \* "Barrier"

Init ==
  /\ pc = "RunChunk0"
  /\ chunk0HasQuery \in BOOLEAN
  /\ chunk0HasPresent \in BOOLEAN
  /\ dsDiscardable \in BOOLEAN
  /\ chunk1Op \in Chunk1Ops
  /\ LET beforeC1 == LiveBeforeChunk1(chunk1Op)
         afterDsKill ==
           IF chunk0HasPresent /\ (dsDiscardable \/ DiscardNonDiscardableDsAtPresent)
           THEN beforeC1 \ {"Depth"}
           ELSE beforeC1
         afterPresent ==
           IF chunk0HasPresent /\ ~IgnorePresentRead
           THEN afterDsKill \cup {"Color0"}
           ELSE afterDsKill
     IN liveAfterPass0 = afterPresent
  /\ refMem = [a \in Attachments |-> 0]
  /\ optMem = [a \in Attachments |-> 0]
  /\ mismatch = FALSE

RunChunk0 ==
  /\ pc = "RunChunk0"
  /\ refMem' = [a \in Attachments |-> 1]
  /\ optMem' = [a \in Attachments |-> IF a \in liveAfterPass0 THEN 1 ELSE 0]
  /\ pc' = IF chunk0HasPresent THEN "RunPresent" ELSE "RunChunk1"
  /\ UNCHANGED <<chunk0HasQuery, chunk0HasPresent, dsDiscardable, chunk1Op,
                 liveAfterPass0, mismatch>>

RunPresent ==
  /\ pc = "RunPresent"
  /\ IF optMem["Color0"] # refMem["Color0"] THEN
       mismatch' = TRUE
     ELSE
       UNCHANGED mismatch
  \* Under D3D9 D3DPRESENTFLAG_DISCARD_DEPTHSTENCIL, Depth contents become
  \* undefined (0) at Present only when dsDiscardable = TRUE.
  /\ refMem' = IF dsDiscardable THEN [refMem EXCEPT !["Depth"] = 0] ELSE refMem
  /\ optMem' = IF dsDiscardable THEN [optMem EXCEPT !["Depth"] = 0] ELSE optMem
  /\ pc' = "RunChunk1"
  /\ UNCHANGED <<chunk0HasQuery, chunk0HasPresent, dsDiscardable, chunk1Op,
                 liveAfterPass0>>

RunChunk1 ==
  /\ pc = "RunChunk1"
  /\ LET reads == Chunk1Reads(chunk1Op) IN
     IF \E a \in reads : optMem[a] # refMem[a] THEN
       mismatch' = TRUE
     ELSE
       UNCHANGED mismatch
  /\ pc' = "Done"
  /\ UNCHANGED <<chunk0HasQuery, chunk0HasPresent, dsDiscardable, chunk1Op,
                 liveAfterPass0, refMem, optMem>>

TerminalStutter ==
  /\ pc = "Done"
  /\ UNCHANGED vars

Next ==
  \/ RunChunk0
  \/ RunPresent
  \/ RunChunk1
  \/ TerminalStutter

Spec == Init /\ [][Next]_vars

ObservedMemoryMatchesReference == mismatch = FALSE

====
