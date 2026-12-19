---- MODULE DepthAspectOmissionAndFixedPointIr ----
EXTENDS Naturals, FiniteSets

(*
 * Bounded formal safety model for Cycle 3 TBDR + Shader IR invariants:
 *   1. Open-at-chunk-end depth/stencil aspect omission (`openDsHasDepth`,
 *      `openDsHasStencil` in `dxmt9_direct_metal_encoder_core.cpp`,
 *      `dxmt9_direct_metal_pass.mm`, `dxmt9_chunk_pass_dag.hpp`): omitting
 *      unused depth on a pass MUST reopen the pass with depth attached if any
 *      subsequent draw in a continuation chunk enables real depth testing/write.
 *   2. Single-use FMA fusion (`useCount == 1`) never aliases or mutates a
 *      multiply still live for another consumer.
 *   3. Post-ABI VS `StoreOutput` dead-lane zeroing preserves all live lanes
 *      demanded by the paired fragment shader's `VSOutLayout.texcoordWidth`.
 *
 * Broken-premise flags (all FALSE in safety cfg):
 *   - AllowSkipDepthReopen: draw with depth enabled while `openDsHasDepth=FALSE`
 *     without reopening the pass.
 *   - AllowMultiUseFmaOverwrite: fuse `Mul` with `useCount > 1` into `Mad` and
 *     drop the shared `Mul`.
 *   - AllowTrimLiveTexcoordLane: zero a texcoord lane still live in `fsLiveLanes`.
 *)

CONSTANTS
  AllowSkipDepthReopen,
  AllowMultiUseFmaOverwrite,
  AllowTrimLiveTexcoordLane

ASSUME
  /\ AllowSkipDepthReopen \in BOOLEAN
  /\ AllowMultiUseFmaOverwrite \in BOOLEAN
  /\ AllowTrimLiveTexcoordLane \in BOOLEAN

VARIABLES
  passOpen,
  openDsHasDepth,
  openDsHasStencil,
  faultMissingDepthAttach,
  mulUseCount,             \* 1..2
  faultBrokenMulConsumer,
  fsLiveWidth,             \* 1..4
  vsEmittedWidth,          \* 1..4
  faultTrimmedLiveLane

vars == <<passOpen, openDsHasDepth, openDsHasStencil, faultMissingDepthAttach,
          mulUseCount, faultBrokenMulConsumer, fsLiveWidth, vsEmittedWidth,
          faultTrimmedLiveLane>>

Init ==
  /\ passOpen = FALSE
  /\ openDsHasDepth = FALSE
  /\ openDsHasStencil = FALSE
  /\ faultMissingDepthAttach = FALSE
  /\ mulUseCount \in 1..2
  /\ faultBrokenMulConsumer = FALSE
  /\ fsLiveWidth \in 1..4
  /\ vsEmittedWidth = 4
  /\ faultTrimmedLiveLane = FALSE

OpenPass(attachDepth, attachStencil) ==
  /\ ~passOpen
  /\ attachDepth \in BOOLEAN
  /\ attachStencil \in BOOLEAN
  /\ passOpen' = TRUE
  /\ openDsHasDepth' = attachDepth
  /\ openDsHasStencil' = attachStencil
  /\ UNCHANGED <<faultMissingDepthAttach, mulUseCount, faultBrokenMulConsumer,
                 fsLiveWidth, vsEmittedWidth, faultTrimmedLiveLane>>

DrawContinuation(usesDepth, usesStencil) ==
  /\ passOpen
  /\ usesDepth \in BOOLEAN
  /\ usesStencil \in BOOLEAN
  /\ LET depthIncompat == usesDepth /\ ~openDsHasDepth
         stencilIncompat == usesStencil /\ ~openDsHasStencil
         reopen == (depthIncompat /\ ~AllowSkipDepthReopen) \/ stencilIncompat
         nextHasDepth == IF reopen THEN (openDsHasDepth \/ usesDepth) ELSE openDsHasDepth
         nextHasStencil == IF reopen THEN (openDsHasStencil \/ usesStencil) ELSE openDsHasStencil
     IN /\ openDsHasDepth' = nextHasDepth
        /\ openDsHasStencil' = nextHasStencil
        /\ faultMissingDepthAttach' = (faultMissingDepthAttach \/ (usesDepth /\ ~nextHasDepth))
        /\ UNCHANGED <<passOpen, mulUseCount, faultBrokenMulConsumer,
                       fsLiveWidth, vsEmittedWidth, faultTrimmedLiveLane>>

ClosePass ==
  /\ passOpen
  /\ passOpen' = FALSE
  /\ openDsHasDepth' = FALSE
  /\ openDsHasStencil' = FALSE
  /\ UNCHANGED <<faultMissingDepthAttach, mulUseCount, faultBrokenMulConsumer,
                 fsLiveWidth, vsEmittedWidth, faultTrimmedLiveLane>>

FuseFmaPass ==
  /\ LET canFuse == (mulUseCount = 1) \/ AllowMultiUseFmaOverwrite
         broken == canFuse /\ (mulUseCount > 1)
     IN /\ faultBrokenMulConsumer' = (faultBrokenMulConsumer \/ broken)
        /\ UNCHANGED <<passOpen, openDsHasDepth, openDsHasStencil, faultMissingDepthAttach,
                       mulUseCount, fsLiveWidth, vsEmittedWidth, faultTrimmedLiveLane>>

TrimVsTexcoordOutput ==
  /\ LET targetWidth == IF AllowTrimLiveTexcoordLane /\ fsLiveWidth > 1
                        THEN fsLiveWidth - 1
                        ELSE fsLiveWidth
     IN /\ vsEmittedWidth' = targetWidth
        /\ faultTrimmedLiveLane' = (faultTrimmedLiveLane \/ (targetWidth < fsLiveWidth))
        /\ UNCHANGED <<passOpen, openDsHasDepth, openDsHasStencil, faultMissingDepthAttach,
                       mulUseCount, faultBrokenMulConsumer, fsLiveWidth>>

Idle == UNCHANGED vars

Next ==
  \/ \E d \in BOOLEAN, s \in BOOLEAN : OpenPass(d, s)
  \/ \E d \in BOOLEAN, s \in BOOLEAN : DrawContinuation(d, s)
  \/ ClosePass
  \/ FuseFmaPass
  \/ TrimVsTexcoordOutput
  \/ Idle

Spec == Init /\ [][Next]_vars

NoDepthOmissionOrIrTrimFault ==
  /\ ~faultMissingDepthAttach
  /\ ~faultBrokenMulConsumer
  /\ ~faultTrimmedLiveLane
  /\ (vsEmittedWidth >= fsLiveWidth)

====
