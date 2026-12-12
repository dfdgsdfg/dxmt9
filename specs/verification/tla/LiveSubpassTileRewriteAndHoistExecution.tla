---- MODULE LiveSubpassTileRewriteAndHoistExecution ----
EXTENDS Naturals, TLC

\* Formal safety model for Phase 3A & 3B TBDR pass execution invariants:
\*  1) Live shadow-pass hoist execution (`src/dxmt9/dxmt9_direct_metal_encoder_core.cpp`,
\*     `DirectMetalEncoder::encodeWireChunk`):
\*     hoisted replay may fire only when segments strictly partition `[0, recordCount)`,
\*     inStreamUploads is empty, `verifyPassReorderSafety` proves zero RAW/WAR/WAW hazards,
\*     and post-chunk logical D3D9 state is restored identically from `scratch`.
\*  2) Live PS `SampleTex -> [[color(k)]]` tile-input lowering
\*     (`src/dxmt9/dxmt9_shader_runtime_abi.cpp`, `dxmt9_shader_runtime_msl.cpp`,
\*      `dxmt9_metal_async_compile.mm`):
\*     a fragment sampler may be rewritten to on-chip `[[color(k)]]` with
\*     `colorAttachmentMappingState = Inherited` only when `fusedTileInputSampler < 16`,
\*     `fusedTileLogicalSlot < 4`, consumer is 1:1 pixel-aligned, and producer RT is dead
\*     after the consumer (`~liveAfterConsumer`).
\*  3) Targeted `UPLOAD_TEXTURE_SUBRESOURCE` DAG liveness
\*     (`src/dxmt9/metal/dxmt9_chunk_pass_dag.hpp`):
\*     replaces global `EventKind::Barrier` with targeted `EventKind::SurfaceOp`
\*     that still marks the uploaded destination texture live so prior writes to it
\*     are never falsely discarded while unrelated RTs keep TBDR DontCare liveness.
\*  4) MSAA `STRETCH_RECT` resolve liveness (`dxmt9_chunk_pass_dag.hpp`):
\*     only an MSAA color surface with `resolveTexture` may skip marking its raw
\*     MSAA sample buffer live on `STRETCH_RECT` (non-MSAA surfaces and MSAA
\*     depth-stencil `RESZ` reads must always mark their source live).
\*  5) Hoist-then-fuse post-chain liveness guard (`dxmt9_direct_metal_encoder_core.cpp`):
\*     an intermediate RT in a fused subpass chain may elide its DRAM store only
\*     when no hoisted event placed after the chain had an earlier original DAG
\*     index (`~hasInvertedTail`) and `ChunkPassDag` proves the RT dead after the
\*     last subpass.
\*  6) Mid-chunk Pass-Only Island boundary & global DAG index (`dxmt9_direct_metal_encoder_core.cpp`):
\*     when a pass-only island starts at `islandBegin > 0` (after a preexisting
\*     deferred pass or non-pass event), any preexisting open pass MUST close
\*     before opening the island's fused pass, and `ChunkPassDag` liveness MUST
\*     be queried at global index `islandBegin + candOrig` (never local `candOrig`).

CONSTANTS
  EnforceHoistStateAndHazardSafety,
  EnforceTileInputRewritePreconditions,
  EnforceTargetedTextureUploadLiveness,
  EnforceMsaaStretchRectResolveLiveness,
  EnforceHoistBeforeFuseLivenessGuard,
  EnforceIslandGlobalIndexAndPreexistingClose

ASSUME EnforceHoistStateAndHazardSafety \in BOOLEAN
ASSUME EnforceTileInputRewritePreconditions \in BOOLEAN
ASSUME EnforceTargetedTextureUploadLiveness \in BOOLEAN
ASSUME EnforceMsaaStretchRectResolveLiveness \in BOOLEAN
ASSUME EnforceHoistBeforeFuseLivenessGuard \in BOOLEAN
ASSUME EnforceIslandGlobalIndexAndPreexistingClose \in BOOLEAN

MaxStep == 6

VARIABLES
  hoistPreconditionsMet,
  tileRewriteSafe,
  uploadedTextureWasWrittenEarlier,
  stretchSrcIsMsaaColorResolve,
  fusedChainHasInvertedTail,
  islandHasNonZeroOffsetOrOpenPass,
  stepCount,
  hoistHazardOrStateDriftFault,
  unsafeTileInputRewriteFault,
  uploadedTextureLivenessLossFault,
  msaaStretchLivenessLossFault,
  hoistThenFuseLivenessFault,
  islandBoundaryOrIndexFault

vars == <<
  hoistPreconditionsMet, tileRewriteSafe, uploadedTextureWasWrittenEarlier,
  stretchSrcIsMsaaColorResolve, fusedChainHasInvertedTail, islandHasNonZeroOffsetOrOpenPass,
  stepCount,
  hoistHazardOrStateDriftFault, unsafeTileInputRewriteFault, uploadedTextureLivenessLossFault,
  msaaStretchLivenessLossFault, hoistThenFuseLivenessFault, islandBoundaryOrIndexFault
>>

Init ==
  /\ hoistPreconditionsMet \in BOOLEAN
  /\ tileRewriteSafe \in BOOLEAN
  /\ uploadedTextureWasWrittenEarlier \in BOOLEAN
  /\ stretchSrcIsMsaaColorResolve \in BOOLEAN
  /\ fusedChainHasInvertedTail \in BOOLEAN
  /\ islandHasNonZeroOffsetOrOpenPass \in BOOLEAN
  /\ stepCount = 0
  /\ hoistHazardOrStateDriftFault = FALSE
  /\ unsafeTileInputRewriteFault = FALSE
  /\ uploadedTextureLivenessLossFault = FALSE
  /\ msaaStretchLivenessLossFault = FALSE
  /\ hoistThenFuseLivenessFault = FALSE
  /\ islandBoundaryOrIndexFault = FALSE

TypeOK ==
  /\ hoistPreconditionsMet \in BOOLEAN
  /\ tileRewriteSafe \in BOOLEAN
  /\ uploadedTextureWasWrittenEarlier \in BOOLEAN
  /\ stretchSrcIsMsaaColorResolve \in BOOLEAN
  /\ fusedChainHasInvertedTail \in BOOLEAN
  /\ islandHasNonZeroOffsetOrOpenPass \in BOOLEAN
  /\ stepCount \in 0..MaxStep
  /\ hoistHazardOrStateDriftFault \in BOOLEAN
  /\ unsafeTileInputRewriteFault \in BOOLEAN
  /\ uploadedTextureLivenessLossFault \in BOOLEAN
  /\ msaaStretchLivenessLossFault \in BOOLEAN
  /\ hoistThenFuseLivenessFault \in BOOLEAN
  /\ islandBoundaryOrIndexFault \in BOOLEAN

AttemptLiveHoistedReplay ==
  /\ stepCount < MaxStep
  /\ LET allow == IF EnforceHoistStateAndHazardSafety THEN hoistPreconditionsMet ELSE TRUE
         bad == allow /\ ~hoistPreconditionsMet
     IN
     /\ hoistHazardOrStateDriftFault' = (hoistHazardOrStateDriftFault \/ bad)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<hoistPreconditionsMet, tileRewriteSafe, uploadedTextureWasWrittenEarlier,
                    stretchSrcIsMsaaColorResolve, fusedChainHasInvertedTail,
                    islandHasNonZeroOffsetOrOpenPass,
                    unsafeTileInputRewriteFault, uploadedTextureLivenessLossFault,
                    msaaStretchLivenessLossFault, hoistThenFuseLivenessFault,
                    islandBoundaryOrIndexFault>>

AttemptTileInputSamplerRewrite ==
  /\ stepCount < MaxStep
  /\ LET allow == IF EnforceTileInputRewritePreconditions THEN tileRewriteSafe ELSE TRUE
         bad == allow /\ ~tileRewriteSafe
     IN
     /\ unsafeTileInputRewriteFault' = (unsafeTileInputRewriteFault \/ bad)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<hoistPreconditionsMet, tileRewriteSafe, uploadedTextureWasWrittenEarlier,
                    stretchSrcIsMsaaColorResolve, fusedChainHasInvertedTail,
                    islandHasNonZeroOffsetOrOpenPass,
                    hoistHazardOrStateDriftFault, uploadedTextureLivenessLossFault,
                    msaaStretchLivenessLossFault, hoistThenFuseLivenessFault,
                    islandBoundaryOrIndexFault>>

ProcessTextureSubresourceUpload ==
  /\ stepCount < MaxStep
  /\ LET marksTargetLive == IF EnforceTargetedTextureUploadLiveness THEN TRUE ELSE FALSE
         bad == uploadedTextureWasWrittenEarlier /\ ~marksTargetLive
     IN
     /\ uploadedTextureLivenessLossFault' = (uploadedTextureLivenessLossFault \/ bad)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<hoistPreconditionsMet, tileRewriteSafe, uploadedTextureWasWrittenEarlier,
                    stretchSrcIsMsaaColorResolve, fusedChainHasInvertedTail,
                    islandHasNonZeroOffsetOrOpenPass,
                    hoistHazardOrStateDriftFault, unsafeTileInputRewriteFault,
                    msaaStretchLivenessLossFault, hoistThenFuseLivenessFault,
                    islandBoundaryOrIndexFault>>

ProcessStretchRectSourceLiveness ==
  /\ stepCount < MaxStep
  /\ LET skipSrcSampleLive ==
           IF EnforceMsaaStretchRectResolveLiveness THEN stretchSrcIsMsaaColorResolve ELSE TRUE
         bad == skipSrcSampleLive /\ ~stretchSrcIsMsaaColorResolve
     IN
     /\ msaaStretchLivenessLossFault' = (msaaStretchLivenessLossFault \/ bad)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<hoistPreconditionsMet, tileRewriteSafe, uploadedTextureWasWrittenEarlier,
                    stretchSrcIsMsaaColorResolve, fusedChainHasInvertedTail,
                    islandHasNonZeroOffsetOrOpenPass,
                    hoistHazardOrStateDriftFault, unsafeTileInputRewriteFault,
                    uploadedTextureLivenessLossFault, hoistThenFuseLivenessFault,
                    islandBoundaryOrIndexFault>>

AttemptHoistThenFuseStoreElision ==
  /\ stepCount < MaxStep
  /\ LET allowElide ==
           IF EnforceHoistBeforeFuseLivenessGuard THEN ~fusedChainHasInvertedTail ELSE TRUE
         bad == allowElide /\ fusedChainHasInvertedTail
     IN
     /\ hoistThenFuseLivenessFault' = (hoistThenFuseLivenessFault \/ bad)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<hoistPreconditionsMet, tileRewriteSafe, uploadedTextureWasWrittenEarlier,
                    stretchSrcIsMsaaColorResolve, fusedChainHasInvertedTail,
                    islandHasNonZeroOffsetOrOpenPass,
                    hoistHazardOrStateDriftFault, unsafeTileInputRewriteFault,
                    uploadedTextureLivenessLossFault, msaaStretchLivenessLossFault,
                    islandBoundaryOrIndexFault>>

AttemptMidChunkIslandFusion ==
  /\ stepCount < MaxStep
  /\ LET safeIsland == IF EnforceIslandGlobalIndexAndPreexistingClose THEN TRUE ELSE FALSE
         bad == islandHasNonZeroOffsetOrOpenPass /\ ~safeIsland
     IN
     /\ islandBoundaryOrIndexFault' = (islandBoundaryOrIndexFault \/ bad)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<hoistPreconditionsMet, tileRewriteSafe, uploadedTextureWasWrittenEarlier,
                    stretchSrcIsMsaaColorResolve, fusedChainHasInvertedTail,
                    islandHasNonZeroOffsetOrOpenPass,
                    hoistHazardOrStateDriftFault, unsafeTileInputRewriteFault,
                    uploadedTextureLivenessLossFault, msaaStretchLivenessLossFault,
                    hoistThenFuseLivenessFault>>

Done ==
  /\ stepCount >= MaxStep
  /\ UNCHANGED vars

Next ==
  \/ AttemptLiveHoistedReplay
  \/ AttemptTileInputSamplerRewrite
  \/ ProcessTextureSubresourceUpload
  \/ ProcessStretchRectSourceLiveness
  \/ AttemptHoistThenFuseStoreElision
  \/ AttemptMidChunkIslandFusion
  \/ Done

Spec == Init /\ [][Next]_vars

NoHoistHazardOrStateDrift == ~hoistHazardOrStateDriftFault
NoUnsafeTileInputRewrite == ~unsafeTileInputRewriteFault
NoUploadedTextureLivenessLoss == ~uploadedTextureLivenessLossFault
NoMsaaStretchLivenessLoss == ~msaaStretchLivenessLossFault
NoHoistThenFuseLivenessFault == ~hoistThenFuseLivenessFault
NoIslandBoundaryOrIndexFault == ~islandBoundaryOrIndexFault

====
