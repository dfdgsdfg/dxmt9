---- MODULE LiveSubpassTileRewriteAndHoistExecution ----
EXTENDS Naturals, TLC

\* Formal safety model for Phase 3A & 3B TBDR pass execution invariants:
\*  1) Live shadow-pass hoist execution (`src/dxmt9/metal/dxmt9_direct_metal_encoder_core.cpp`,
\*     `DirectMetalEncoder::encodeWireChunk`):
\*     hoisted replay may fire only on contiguous self-contained, upload-free pass
\*     islands `[islandStartRec, islandEndRec)` where `verifyPassReorderSafety` proves
\*     zero RAW/WAR/WAW hazards and post-island logical D3D9 state is restored
\*     identically from `scratch`.
\*  2) Live PS `SampleTex -> [[color(k)]]` tile-input lowering
\*     (`src/dxmt9/shader/dxmt9_shader_runtime_abi.cpp`, `dxmt9_shader_runtime_msl.cpp`,
\*      `dxmt9_metal_async_compile.mm`):
\*     fragment samplers may be rewritten to on-chip `[[color(k)]]` (up to 4 tile
\*     inputs across logical slots `0..7` with `write_mask = 0` and
\*     `colorAttachmentMappingState = Inherited`) only when consumer is proven
\*     1:1 pixel-aligned (and live intermediates keep `MTLStoreActionStore`).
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
\*  7) PS affine 1:1 coordinate lattice & Store-Keeping fusion (`dxmt9_tbdr_ps_coord_proof.hpp`,
\*     `dxmt9_tbdr_subpass_fusion.hpp`):
\*     PS coordinate proofs (`mov`/`add`/`mul`/`mad`/`texldl`/`texldd`/`texldp`/`vPos`/`.zw`)
\*     must fail closed on control-flow merge, multi-tap offset, non-unit `texldp` W,
\*     or non-1:1 `(scale, bias)`, and store-keeping subpass fusion must keep
\*     `MTLStoreActionStore` and `write_mask = 0` on every live tile-read RT.
\*  8) Per-island upload boundary (`dxmt9_chunk_pass_dag.hpp`,
\*     `dxmt9_direct_metal_encoder_core.cpp`):
\*     texture uploads and hoisted islands may never contain an in-stream upload.
\*     Pure buffer `UploadCommit` records may cross an in-order (non-hoisted)
\*     subpass fusion island while replaying buffer copies/overrides at exact
\*     subpass boundaries.
\*  9) Shared `UMA_UP` in-order monotonic retirement (`dxmt9_direct_metal_encoder.hpp`,
\*     `dxmt9_direct_metal_encoder_core.cpp`):
\*     passes containing `D9C_COMMAND_CHUNK_SECTION_UMA_UP` may enter a subpass
\*     island only when a live UMA ring is bound and shadow-pass hoisting is disabled
\*     (`allowIslandHoistEx(hasUma, hasSharedUp, _) = false`), preserving monotonic
\*     producer-order ring cursor retirement across mid-chunk CB splits.
\* 10) Pending upload geometry-proof overlay safety (`dxmt9_direct_metal_prefetch.mm`,
\*     `dxmt9_direct_metal_encoder_core.cpp`):
\*     dry-run inspection of a later subpass across a pending pure-buffer upload
\*     must resolve vertex/index bytes through the non-mutating reverse-order
\*     upload overlay (clamping prefix ranges and failing closed on full DISCARD
\*     or untracked copies), never reading stale pre-upload backing bytes.

CONSTANTS
  EnforceHoistStateAndHazardSafety,
  EnforceTileInputRewritePreconditions,
  EnforceTargetedTextureUploadLiveness,
  EnforceMsaaStretchRectResolveLiveness,
  EnforceHoistBeforeFuseLivenessGuard,
  EnforceIslandGlobalIndexAndPreexistingClose,
  EnforcePsAffineCoordAndStoreKeepingSafety,
  EnforceUploadFreeIslandBoundary,
  EnforceSharedUpInOrderMonotonicRetirement,
  EnforcePendingUploadGeometryReadSafety

ASSUME EnforceHoistStateAndHazardSafety \in BOOLEAN
ASSUME EnforceTileInputRewritePreconditions \in BOOLEAN
ASSUME EnforceTargetedTextureUploadLiveness \in BOOLEAN
ASSUME EnforceMsaaStretchRectResolveLiveness \in BOOLEAN
ASSUME EnforceHoistBeforeFuseLivenessGuard \in BOOLEAN
ASSUME EnforceIslandGlobalIndexAndPreexistingClose \in BOOLEAN
ASSUME EnforcePsAffineCoordAndStoreKeepingSafety \in BOOLEAN
ASSUME EnforceUploadFreeIslandBoundary \in BOOLEAN
ASSUME EnforceSharedUpInOrderMonotonicRetirement \in BOOLEAN
ASSUME EnforcePendingUploadGeometryReadSafety \in BOOLEAN

MaxStep == 8

VARIABLES
  hoistPreconditionsMet,
  tileRewriteSafe,
  uploadedTextureWasWrittenEarlier,
  stretchSrcIsMsaaColorResolve,
  fusedChainHasInvertedTail,
  islandHasNonZeroOffsetOrOpenPass,
  psAffineCoordAndStoreKeepSafe,
  islandContainsInStreamUpload,
  islandUploadIsPureBufferInOrder,
  islandHasSharedUp,
  islandHoistedOrMissingUmaRing,
  dryRunReadsPendingUploadedBuffer,
  dryRunUsesVirtualizedUploadOverlay,
  stepCount,
  hoistHazardOrStateDriftFault,
  unsafeTileInputRewriteFault,
  uploadedTextureLivenessLossFault,
  msaaStretchLivenessLossFault,
  hoistThenFuseLivenessFault,
  islandBoundaryOrIndexFault,
  psAffineOrStoreKeepFault,
  uploadCrossingIslandFault,
  sharedUpCursorRetirementFault,
  staleDryRunGeometryReadFault,
  umaPassOrder,
  umaCursorRetired,
  islandHasHoistableShadow,
  islandHasPureBufferUpload,
  islandHasTextureUpload,
  backingBufVal,
  pendingCopyVal,
  pendingHasNonZcDiscard,
  dryRunReadVal

vars == <<
  hoistPreconditionsMet, tileRewriteSafe, uploadedTextureWasWrittenEarlier,
  stretchSrcIsMsaaColorResolve, fusedChainHasInvertedTail, islandHasNonZeroOffsetOrOpenPass,
  psAffineCoordAndStoreKeepSafe, islandContainsInStreamUpload, islandUploadIsPureBufferInOrder,
  islandHasSharedUp, islandHoistedOrMissingUmaRing, dryRunReadsPendingUploadedBuffer,
  dryRunUsesVirtualizedUploadOverlay, stepCount,
  hoistHazardOrStateDriftFault, unsafeTileInputRewriteFault, uploadedTextureLivenessLossFault,
  msaaStretchLivenessLossFault, hoistThenFuseLivenessFault, islandBoundaryOrIndexFault,
  psAffineOrStoreKeepFault, uploadCrossingIslandFault, sharedUpCursorRetirementFault,
  staleDryRunGeometryReadFault,
  umaPassOrder, umaCursorRetired, islandHasHoistableShadow,
  islandHasPureBufferUpload, islandHasTextureUpload,
  backingBufVal, pendingCopyVal, pendingHasNonZcDiscard, dryRunReadVal
>>

Init ==
  /\ hoistPreconditionsMet \in BOOLEAN
  /\ tileRewriteSafe \in BOOLEAN
  /\ uploadedTextureWasWrittenEarlier \in BOOLEAN
  /\ stretchSrcIsMsaaColorResolve \in BOOLEAN
  /\ fusedChainHasInvertedTail \in BOOLEAN
  /\ islandHasNonZeroOffsetOrOpenPass \in BOOLEAN
  /\ psAffineCoordAndStoreKeepSafe \in BOOLEAN
  /\ islandContainsInStreamUpload \in BOOLEAN
  /\ islandUploadIsPureBufferInOrder \in BOOLEAN
  /\ islandHasSharedUp \in BOOLEAN
  /\ islandHoistedOrMissingUmaRing \in BOOLEAN
  /\ dryRunReadsPendingUploadedBuffer \in BOOLEAN
  /\ dryRunUsesVirtualizedUploadOverlay \in BOOLEAN
  /\ stepCount = 0
  /\ hoistHazardOrStateDriftFault = FALSE
  /\ unsafeTileInputRewriteFault = FALSE
  /\ uploadedTextureLivenessLossFault = FALSE
  /\ msaaStretchLivenessLossFault = FALSE
  /\ hoistThenFuseLivenessFault = FALSE
  /\ islandBoundaryOrIndexFault = FALSE
  /\ psAffineOrStoreKeepFault = FALSE
  /\ uploadCrossingIslandFault = FALSE
  /\ sharedUpCursorRetirementFault = FALSE
  /\ staleDryRunGeometryReadFault = FALSE
  /\ umaPassOrder = 0
  /\ umaCursorRetired = 0
  /\ islandHasHoistableShadow = FALSE
  /\ islandHasPureBufferUpload = FALSE
  /\ islandHasTextureUpload = FALSE
  /\ backingBufVal = 1
  /\ pendingCopyVal = 1
  /\ pendingHasNonZcDiscard = FALSE
  /\ dryRunReadVal = 1

TypeOK ==
  /\ hoistPreconditionsMet \in BOOLEAN
  /\ tileRewriteSafe \in BOOLEAN
  /\ uploadedTextureWasWrittenEarlier \in BOOLEAN
  /\ stretchSrcIsMsaaColorResolve \in BOOLEAN
  /\ fusedChainHasInvertedTail \in BOOLEAN
  /\ islandHasNonZeroOffsetOrOpenPass \in BOOLEAN
  /\ psAffineCoordAndStoreKeepSafe \in BOOLEAN
  /\ islandContainsInStreamUpload \in BOOLEAN
  /\ islandUploadIsPureBufferInOrder \in BOOLEAN
  /\ islandHasSharedUp \in BOOLEAN
  /\ islandHoistedOrMissingUmaRing \in BOOLEAN
  /\ dryRunReadsPendingUploadedBuffer \in BOOLEAN
  /\ dryRunUsesVirtualizedUploadOverlay \in BOOLEAN
  /\ stepCount \in 0..MaxStep
  /\ hoistHazardOrStateDriftFault \in BOOLEAN
  /\ unsafeTileInputRewriteFault \in BOOLEAN
  /\ uploadedTextureLivenessLossFault \in BOOLEAN
  /\ msaaStretchLivenessLossFault \in BOOLEAN
  /\ hoistThenFuseLivenessFault \in BOOLEAN
  /\ islandBoundaryOrIndexFault \in BOOLEAN
  /\ psAffineOrStoreKeepFault \in BOOLEAN
  /\ uploadCrossingIslandFault \in BOOLEAN
  /\ sharedUpCursorRetirementFault \in BOOLEAN
  /\ staleDryRunGeometryReadFault \in BOOLEAN
  /\ umaPassOrder \in 0..MaxStep
  /\ umaCursorRetired \in 0..MaxStep
  /\ islandHasHoistableShadow \in BOOLEAN
  /\ islandHasPureBufferUpload \in BOOLEAN
  /\ islandHasTextureUpload \in BOOLEAN
  /\ backingBufVal \in 1..2
  /\ pendingCopyVal \in 1..2
  /\ pendingHasNonZcDiscard \in BOOLEAN
  /\ dryRunReadVal \in 1..2

ExtraUnchanged ==
  UNCHANGED <<umaPassOrder, umaCursorRetired, islandHasHoistableShadow,
              islandHasPureBufferUpload, islandHasTextureUpload,
              backingBufVal, pendingCopyVal, pendingHasNonZcDiscard, dryRunReadVal>>

AttemptLiveHoistedReplay ==
  /\ stepCount < MaxStep
  /\ LET allow == IF EnforceHoistStateAndHazardSafety THEN hoistPreconditionsMet ELSE TRUE
         bad == allow /\ ~hoistPreconditionsMet
     IN
     /\ hoistHazardOrStateDriftFault' = (hoistHazardOrStateDriftFault \/ bad)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<hoistPreconditionsMet, tileRewriteSafe, uploadedTextureWasWrittenEarlier,
                    stretchSrcIsMsaaColorResolve, fusedChainHasInvertedTail,
                    islandHasNonZeroOffsetOrOpenPass, psAffineCoordAndStoreKeepSafe,
                    islandContainsInStreamUpload, islandUploadIsPureBufferInOrder,
                    islandHasSharedUp, islandHoistedOrMissingUmaRing,
                    dryRunReadsPendingUploadedBuffer, dryRunUsesVirtualizedUploadOverlay,
                    unsafeTileInputRewriteFault, uploadedTextureLivenessLossFault,
                    msaaStretchLivenessLossFault, hoistThenFuseLivenessFault,
                    islandBoundaryOrIndexFault, psAffineOrStoreKeepFault,
                    uploadCrossingIslandFault, sharedUpCursorRetirementFault,
                    staleDryRunGeometryReadFault>>
     /\ ExtraUnchanged

AttemptTileInputSamplerRewrite ==
  /\ stepCount < MaxStep
  /\ LET allow == IF EnforceTileInputRewritePreconditions THEN tileRewriteSafe ELSE TRUE
         bad == allow /\ ~tileRewriteSafe
     IN
     /\ unsafeTileInputRewriteFault' = (unsafeTileInputRewriteFault \/ bad)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<hoistPreconditionsMet, tileRewriteSafe, uploadedTextureWasWrittenEarlier,
                    stretchSrcIsMsaaColorResolve, fusedChainHasInvertedTail,
                    islandHasNonZeroOffsetOrOpenPass, psAffineCoordAndStoreKeepSafe,
                    islandContainsInStreamUpload, islandUploadIsPureBufferInOrder,
                    islandHasSharedUp, islandHoistedOrMissingUmaRing,
                    dryRunReadsPendingUploadedBuffer, dryRunUsesVirtualizedUploadOverlay,
                    hoistHazardOrStateDriftFault, uploadedTextureLivenessLossFault,
                    msaaStretchLivenessLossFault, hoistThenFuseLivenessFault,
                    islandBoundaryOrIndexFault, psAffineOrStoreKeepFault,
                    uploadCrossingIslandFault, sharedUpCursorRetirementFault,
                    staleDryRunGeometryReadFault>>
     /\ ExtraUnchanged

ProcessTextureSubresourceUpload ==
  /\ stepCount < MaxStep
  /\ LET marksTargetLive == IF EnforceTargetedTextureUploadLiveness THEN TRUE ELSE FALSE
         bad == uploadedTextureWasWrittenEarlier /\ ~marksTargetLive
     IN
     /\ uploadedTextureLivenessLossFault' = (uploadedTextureLivenessLossFault \/ bad)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<hoistPreconditionsMet, tileRewriteSafe, uploadedTextureWasWrittenEarlier,
                    stretchSrcIsMsaaColorResolve, fusedChainHasInvertedTail,
                    islandHasNonZeroOffsetOrOpenPass, psAffineCoordAndStoreKeepSafe,
                    islandContainsInStreamUpload, islandUploadIsPureBufferInOrder,
                    islandHasSharedUp, islandHoistedOrMissingUmaRing,
                    dryRunReadsPendingUploadedBuffer, dryRunUsesVirtualizedUploadOverlay,
                    hoistHazardOrStateDriftFault, unsafeTileInputRewriteFault,
                    msaaStretchLivenessLossFault, hoistThenFuseLivenessFault,
                    islandBoundaryOrIndexFault, psAffineOrStoreKeepFault,
                    uploadCrossingIslandFault, sharedUpCursorRetirementFault,
                    staleDryRunGeometryReadFault>>
     /\ ExtraUnchanged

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
                    islandHasNonZeroOffsetOrOpenPass, psAffineCoordAndStoreKeepSafe,
                    islandContainsInStreamUpload, islandUploadIsPureBufferInOrder,
                    islandHasSharedUp, islandHoistedOrMissingUmaRing,
                    dryRunReadsPendingUploadedBuffer, dryRunUsesVirtualizedUploadOverlay,
                    hoistHazardOrStateDriftFault, unsafeTileInputRewriteFault,
                    uploadedTextureLivenessLossFault, hoistThenFuseLivenessFault,
                    islandBoundaryOrIndexFault, psAffineOrStoreKeepFault,
                    uploadCrossingIslandFault, sharedUpCursorRetirementFault,
                    staleDryRunGeometryReadFault>>
     /\ ExtraUnchanged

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
                    islandHasNonZeroOffsetOrOpenPass, psAffineCoordAndStoreKeepSafe,
                    islandContainsInStreamUpload, islandUploadIsPureBufferInOrder,
                    islandHasSharedUp, islandHoistedOrMissingUmaRing,
                    dryRunReadsPendingUploadedBuffer, dryRunUsesVirtualizedUploadOverlay,
                    hoistHazardOrStateDriftFault, unsafeTileInputRewriteFault,
                    uploadedTextureLivenessLossFault, msaaStretchLivenessLossFault,
                    islandBoundaryOrIndexFault, psAffineOrStoreKeepFault,
                    uploadCrossingIslandFault, sharedUpCursorRetirementFault,
                    staleDryRunGeometryReadFault>>
     /\ ExtraUnchanged

AttemptMidChunkIslandFusion ==
  /\ stepCount < MaxStep
  /\ LET safeIsland == IF EnforceIslandGlobalIndexAndPreexistingClose THEN TRUE ELSE FALSE
         bad == islandHasNonZeroOffsetOrOpenPass /\ ~safeIsland
     IN
     /\ islandBoundaryOrIndexFault' = (islandBoundaryOrIndexFault \/ bad)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<hoistPreconditionsMet, tileRewriteSafe, uploadedTextureWasWrittenEarlier,
                    stretchSrcIsMsaaColorResolve, fusedChainHasInvertedTail,
                    islandHasNonZeroOffsetOrOpenPass, psAffineCoordAndStoreKeepSafe,
                    islandContainsInStreamUpload, islandUploadIsPureBufferInOrder,
                    islandHasSharedUp, islandHoistedOrMissingUmaRing,
                    dryRunReadsPendingUploadedBuffer, dryRunUsesVirtualizedUploadOverlay,
                    hoistHazardOrStateDriftFault, unsafeTileInputRewriteFault,
                    uploadedTextureLivenessLossFault, msaaStretchLivenessLossFault,
                    hoistThenFuseLivenessFault, psAffineOrStoreKeepFault,
                    uploadCrossingIslandFault, sharedUpCursorRetirementFault,
                    staleDryRunGeometryReadFault>>
     /\ ExtraUnchanged

AttemptPsAffineOrStoreKeepingFusion ==
  /\ stepCount < MaxStep
  /\ LET allow ==
           IF EnforcePsAffineCoordAndStoreKeepingSafety THEN psAffineCoordAndStoreKeepSafe ELSE TRUE
         bad == allow /\ ~psAffineCoordAndStoreKeepSafe
     IN
     /\ psAffineOrStoreKeepFault' = (psAffineOrStoreKeepFault \/ bad)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<hoistPreconditionsMet, tileRewriteSafe, uploadedTextureWasWrittenEarlier,
                    stretchSrcIsMsaaColorResolve, fusedChainHasInvertedTail,
                    islandHasNonZeroOffsetOrOpenPass, psAffineCoordAndStoreKeepSafe,
                    islandContainsInStreamUpload, islandUploadIsPureBufferInOrder,
                    islandHasSharedUp, islandHoistedOrMissingUmaRing,
                    dryRunReadsPendingUploadedBuffer, dryRunUsesVirtualizedUploadOverlay,
                    hoistHazardOrStateDriftFault, unsafeTileInputRewriteFault,
                    uploadedTextureLivenessLossFault, msaaStretchLivenessLossFault,
                    hoistThenFuseLivenessFault, islandBoundaryOrIndexFault,
                    uploadCrossingIslandFault, sharedUpCursorRetirementFault,
                    staleDryRunGeometryReadFault>>
     /\ ExtraUnchanged

AttemptUploadFreeIslandPartition ==
  /\ stepCount < MaxStep
  /\ LET nextPure == islandHasPureBufferUpload \/ (islandContainsInStreamUpload /\ islandUploadIsPureBufferInOrder)
         nextTex == islandHasTextureUpload \/ (islandContainsInStreamUpload /\ ~islandUploadIsPureBufferInOrder)
         nextHoist == islandHasHoistableShadow \/ hoistPreconditionsMet
         hoistCancelled == EnforceUploadFreeIslandBoundary /\ islandHasHoistableShadow /\ nextPure
         allowIsland ==
           IF EnforceUploadFreeIslandBoundary
           THEN (~nextTex /\ ~hoistCancelled)
           ELSE TRUE
         bad == allowIsland /\ nextTex
     IN
     /\ islandHasPureBufferUpload' = IF EnforceUploadFreeIslandBoundary /\ nextPure /\ islandHasHoistableShadow
                                     THEN islandHasPureBufferUpload ELSE nextPure
     /\ islandHasTextureUpload' = nextTex
     /\ islandHasHoistableShadow' = nextHoist
     /\ uploadCrossingIslandFault' = (uploadCrossingIslandFault \/ bad)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<hoistPreconditionsMet, tileRewriteSafe, uploadedTextureWasWrittenEarlier,
                    stretchSrcIsMsaaColorResolve, fusedChainHasInvertedTail,
                    islandHasNonZeroOffsetOrOpenPass, psAffineCoordAndStoreKeepSafe,
                    islandContainsInStreamUpload, islandUploadIsPureBufferInOrder,
                    islandHasSharedUp, islandHoistedOrMissingUmaRing,
                    dryRunReadsPendingUploadedBuffer, dryRunUsesVirtualizedUploadOverlay,
                    hoistHazardOrStateDriftFault, unsafeTileInputRewriteFault,
                    uploadedTextureLivenessLossFault, msaaStretchLivenessLossFault,
                    hoistThenFuseLivenessFault, islandBoundaryOrIndexFault,
                    psAffineOrStoreKeepFault, sharedUpCursorRetirementFault,
                    staleDryRunGeometryReadFault,
                    umaPassOrder, umaCursorRetired,
                    backingBufVal, pendingCopyVal, pendingHasNonZcDiscard, dryRunReadVal>>

AttemptSharedUpIslandReplay ==
  /\ stepCount < MaxStep
  /\ LET nextOrder == IF umaPassOrder < MaxStep THEN umaPassOrder + 1 ELSE umaPassOrder
         allow ==
           IF EnforceSharedUpInOrderMonotonicRetirement
           THEN (~islandHasSharedUp \/ ~islandHoistedOrMissingUmaRing)
           ELSE TRUE
         retireVal == IF allow /\ islandHasSharedUp /\ islandHoistedOrMissingUmaRing
                      THEN umaCursorRetired
                      ELSE nextOrder
         bad == allow /\ islandHasSharedUp /\ islandHoistedOrMissingUmaRing /\ (retireVal < nextOrder)
     IN
     /\ umaPassOrder' = IF allow THEN nextOrder ELSE umaPassOrder
     /\ umaCursorRetired' = IF allow THEN retireVal ELSE umaCursorRetired
     /\ sharedUpCursorRetirementFault' = (sharedUpCursorRetirementFault \/ bad)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<hoistPreconditionsMet, tileRewriteSafe, uploadedTextureWasWrittenEarlier,
                    stretchSrcIsMsaaColorResolve, fusedChainHasInvertedTail,
                    islandHasNonZeroOffsetOrOpenPass, psAffineCoordAndStoreKeepSafe,
                    islandContainsInStreamUpload, islandUploadIsPureBufferInOrder,
                    islandHasSharedUp, islandHoistedOrMissingUmaRing,
                    dryRunReadsPendingUploadedBuffer, dryRunUsesVirtualizedUploadOverlay,
                    hoistHazardOrStateDriftFault, unsafeTileInputRewriteFault,
                    uploadedTextureLivenessLossFault, msaaStretchLivenessLossFault,
                    hoistThenFuseLivenessFault, islandBoundaryOrIndexFault,
                    psAffineOrStoreKeepFault, uploadCrossingIslandFault,
                    staleDryRunGeometryReadFault,
                    islandHasHoistableShadow, islandHasPureBufferUpload, islandHasTextureUpload,
                    backingBufVal, pendingCopyVal, pendingHasNonZcDiscard, dryRunReadVal>>

AttemptPendingUploadGeometryRead ==
  /\ stepCount < MaxStep
  /\ LET newPendingVal == IF dryRunReadsPendingUploadedBuffer THEN 2 ELSE pendingCopyVal
         newNonZc == pendingHasNonZcDiscard \/ (dryRunReadsPendingUploadedBuffer /\ ~dryRunUsesVirtualizedUploadOverlay)
         allow ==
           IF EnforcePendingUploadGeometryReadSafety
           THEN (~dryRunReadsPendingUploadedBuffer \/ (dryRunUsesVirtualizedUploadOverlay /\ ~newNonZc))
           ELSE TRUE
         readVal == IF dryRunUsesVirtualizedUploadOverlay THEN newPendingVal ELSE backingBufVal
         bad == allow /\ dryRunReadsPendingUploadedBuffer /\ (readVal # newPendingVal \/ newNonZc)
     IN
     /\ pendingCopyVal' = newPendingVal
     /\ pendingHasNonZcDiscard' = newNonZc
     /\ dryRunReadVal' = IF allow THEN readVal ELSE dryRunReadVal
     /\ staleDryRunGeometryReadFault' = (staleDryRunGeometryReadFault \/ bad)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<hoistPreconditionsMet, tileRewriteSafe, uploadedTextureWasWrittenEarlier,
                    stretchSrcIsMsaaColorResolve, fusedChainHasInvertedTail,
                    islandHasNonZeroOffsetOrOpenPass, psAffineCoordAndStoreKeepSafe,
                    islandContainsInStreamUpload, islandUploadIsPureBufferInOrder,
                    islandHasSharedUp, islandHoistedOrMissingUmaRing,
                    dryRunReadsPendingUploadedBuffer, dryRunUsesVirtualizedUploadOverlay,
                    hoistHazardOrStateDriftFault, unsafeTileInputRewriteFault,
                    uploadedTextureLivenessLossFault, msaaStretchLivenessLossFault,
                    hoistThenFuseLivenessFault, islandBoundaryOrIndexFault,
                    psAffineOrStoreKeepFault, uploadCrossingIslandFault,
                    sharedUpCursorRetirementFault,
                    umaPassOrder, umaCursorRetired, islandHasHoistableShadow,
                    islandHasPureBufferUpload, islandHasTextureUpload, backingBufVal>>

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
  \/ AttemptPsAffineOrStoreKeepingFusion
  \/ AttemptUploadFreeIslandPartition
  \/ AttemptSharedUpIslandReplay
  \/ AttemptPendingUploadGeometryRead
  \/ Done

Spec == Init /\ [][Next]_vars

NoHoistHazardOrStateDrift == ~hoistHazardOrStateDriftFault
NoUnsafeTileInputRewrite == ~unsafeTileInputRewriteFault
NoUploadedTextureLivenessLoss == ~uploadedTextureLivenessLossFault
NoMsaaStretchLivenessLoss == ~msaaStretchLivenessLossFault
NoHoistThenFuseLivenessFault == ~hoistThenFuseLivenessFault
NoIslandBoundaryOrIndexFault == ~islandBoundaryOrIndexFault
NoPsAffineOrStoreKeepFault == ~psAffineOrStoreKeepFault
NoUploadCrossingIslandFault == ~uploadCrossingIslandFault
NoSharedUpCursorRetirementFault == ~sharedUpCursorRetirementFault
NoStaleDryRunGeometryReadFault == ~staleDryRunGeometryReadFault

====
