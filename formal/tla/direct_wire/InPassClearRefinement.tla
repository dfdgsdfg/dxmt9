---- MODULE InPassClearRefinement ----
(***************************************************************************
 * F-BACK-46.10: In-pass mid-pass clear refinement & DAG-encoder lockstep.
 *
 * Models an open TBDR Metal 4 render pass encountering a mid-pass Clear
 * (ZOnly, ColorOnly, or StencilOnly) followed by a draw and pass close.
 *
 * Counterexamples:
 *   - ClobberWithoutDirty = TRUE: skips encoder/shadow invalidation after
 *     in-pass clear draw -> violates NoClobberedDrawState.
 *   - ClearUnderOcclusion = TRUE: emits in-pass clear while an occlusion
 *     query is active -> violates NoOcclusionCorruption.
 *   - ClearStrippedColor = TRUE: emits in-pass color clear on a Rule-H
 *     stripped color target -> violates NoLostColorOrStencilWrite.
 *   - DagSplitsEncoderOpen = TRUE: ChunkPassDag closes its virtual pass
 *     while DirectMetalEncoder keeps the physical pass open -> violates
 *     DagEncoderPassLockstep.
 ***************************************************************************)
EXTENDS Naturals

CONSTANTS
  ClobberWithoutDirty,
  ClearUnderOcclusion,
  ClearStrippedColor,
  DagSplitsEncoderOpen

ASSUME ClobberWithoutDirty \in BOOLEAN
ASSUME ClearUnderOcclusion \in BOOLEAN
ASSUME ClearStrippedColor \in BOOLEAN
ASSUME DagSplitsEncoderOpen \in BOOLEAN

ClearKinds == {"ZOnly", "ColorOnly", "StencilOnly"}

VARIABLES
  phase,
  passOpen,
  dagPassOpen,
  colorStripped,
  stencilElided,
  activeOcclusion,
  clearKind,
  tileC, tileD, tileS,
  refC, refD, refS,
  dirtyRestored,
  occCorrupted,
  lostWrite,
  clobberedDraw

vars == <<
  phase, passOpen, dagPassOpen,
  colorStripped, stencilElided, activeOcclusion, clearKind,
  tileC, tileD, tileS, refC, refD, refS,
  dirtyRestored, occCorrupted, lostWrite, clobberedDraw
>>

Init ==
  /\ phase = "Ready"
  /\ passOpen = TRUE
  /\ dagPassOpen = TRUE
  /\ colorStripped \in BOOLEAN
  /\ stencilElided \in BOOLEAN
  /\ activeOcclusion \in BOOLEAN
  /\ clearKind \in ClearKinds
  /\ tileC = 1 /\ tileD = 1 /\ tileS = 1
  /\ refC = 1 /\ refD = 1 /\ refS = 1
  /\ dirtyRestored = TRUE
  /\ occCorrupted = FALSE
  /\ lostWrite = FALSE
  /\ clobberedDraw = FALSE

MidPassClear ==
  /\ phase = "Ready"
  /\ LET canColor == (clearKind # "ColorOnly") \/ ~colorStripped \/ ClearStrippedColor
         canStencil == (clearKind # "StencilOnly") \/ ~stencilElided
         canOcc == ~activeOcclusion \/ ClearUnderOcclusion
         inPass == canColor /\ canStencil /\ canOcc
         newRefC == IF clearKind = "ColorOnly" THEN 0 ELSE refC
         newRefD == IF clearKind = "ZOnly" THEN 0 ELSE refD
         newRefS == IF clearKind = "StencilOnly" THEN 0 ELSE refS
     IN /\ refC' = newRefC /\ refD' = newRefD /\ refS' = newRefS
        /\ IF inPass THEN
             /\ passOpen' = TRUE
             /\ dagPassOpen' = IF DagSplitsEncoderOpen THEN FALSE ELSE TRUE
             /\ tileC' = IF clearKind = "ColorOnly" /\ ~colorStripped THEN 0 ELSE tileC
             /\ tileD' = IF clearKind = "ZOnly" THEN 0 ELSE tileD
             /\ tileS' = IF clearKind = "StencilOnly" THEN 0 ELSE tileS
             /\ dirtyRestored' = ~ClobberWithoutDirty
             /\ occCorrupted' = activeOcclusion
             /\ lostWrite' = (clearKind = "ColorOnly" /\ colorStripped)
           ELSE
             /\ passOpen' = FALSE
             /\ dagPassOpen' = FALSE
             /\ tileC' = newRefC /\ tileD' = newRefD /\ tileS' = newRefS
             /\ dirtyRestored' = TRUE
             /\ occCorrupted' = FALSE
             /\ lostWrite' = FALSE
        /\ phase' = "Cleared"
        /\ UNCHANGED <<colorStripped, stencilElided, activeOcclusion, clearKind, clobberedDraw>>

FollowupDraw ==
  /\ phase = "Cleared"
  /\ passOpen' = TRUE
  /\ dagPassOpen' = TRUE
  /\ clobberedDraw' = (passOpen /\ ~dirtyRestored)
  /\ tileC' = 2 /\ refC' = 2
  /\ tileD' = tileD /\ refD' = refD
  /\ tileS' = tileS /\ refS' = refS
  /\ dirtyRestored' = TRUE
  /\ phase' = "Drawn"
  /\ UNCHANGED <<colorStripped, stencilElided, activeOcclusion, clearKind, occCorrupted, lostWrite>>

ClosePass ==
  /\ phase \in {"Cleared", "Drawn"}
  /\ passOpen' = FALSE
  /\ dagPassOpen' = FALSE
  /\ phase' = "Closed"
  /\ UNCHANGED <<colorStripped, stencilElided, activeOcclusion, clearKind,
                 tileC, tileD, tileS, refC, refD, refS,
                 dirtyRestored, occCorrupted, lostWrite, clobberedDraw>>

Done ==
  /\ phase = "Closed"
  /\ UNCHANGED vars

Next == MidPassClear \/ FollowupDraw \/ ClosePass \/ Done

Spec == Init /\ [][Next]_vars
FairSpec == Init /\ [][Next]_vars /\ WF_vars(MidPassClear) /\ WF_vars(ClosePass)

TypeOK ==
  /\ phase \in {"Ready", "Cleared", "Drawn", "Closed"}
  /\ passOpen \in BOOLEAN /\ dagPassOpen \in BOOLEAN
  /\ clearKind \in ClearKinds
  /\ tileC \in 0..2 /\ tileD \in 0..2 /\ tileS \in 0..2
  /\ refC \in 0..2 /\ refD \in 0..2 /\ refS \in 0..2

TileMatchesReference ==
  tileC = refC /\ tileD = refD /\ tileS = refS

NoClobberedDrawState == ~clobberedDraw
NoOcclusionCorruption == ~occCorrupted
NoLostColorOrStencilWrite == ~lostWrite
DagEncoderPassLockstep == (passOpen = dagPassOpen)

Safety ==
  /\ TypeOK
  /\ TileMatchesReference
  /\ NoClobberedDrawState
  /\ NoOcclusionCorruption
  /\ NoLostColorOrStencilWrite
  /\ DagEncoderPassLockstep

EventuallyClosed == <>(phase = "Closed")
====
