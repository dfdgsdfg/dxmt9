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
\*     (`src/dxmt9/dxmt9_chunk_pass_dag.hpp`):
\*     replaces global `EventKind::Barrier` with targeted `EventKind::SurfaceOp`
\*     that still marks the uploaded destination texture live so prior writes to it
\*     are never falsely discarded while unrelated RTs keep TBDR DontCare liveness.

CONSTANTS
  EnforceHoistStateAndHazardSafety,
  EnforceTileInputRewritePreconditions,
  EnforceTargetedTextureUploadLiveness

ASSUME EnforceHoistStateAndHazardSafety \in BOOLEAN
ASSUME EnforceTileInputRewritePreconditions \in BOOLEAN
ASSUME EnforceTargetedTextureUploadLiveness \in BOOLEAN

MaxStep == 6

VARIABLES
  hoistPreconditionsMet,
  tileRewriteSafe,
  uploadedTextureWasWrittenEarlier,
  stepCount,
  hoistHazardOrStateDriftFault,
  unsafeTileInputRewriteFault,
  uploadedTextureLivenessLossFault

vars == <<
  hoistPreconditionsMet, tileRewriteSafe, uploadedTextureWasWrittenEarlier,
  stepCount,
  hoistHazardOrStateDriftFault, unsafeTileInputRewriteFault, uploadedTextureLivenessLossFault
>>

Init ==
  /\ hoistPreconditionsMet \in BOOLEAN
  /\ tileRewriteSafe \in BOOLEAN
  /\ uploadedTextureWasWrittenEarlier \in BOOLEAN
  /\ stepCount = 0
  /\ hoistHazardOrStateDriftFault = FALSE
  /\ unsafeTileInputRewriteFault = FALSE
  /\ uploadedTextureLivenessLossFault = FALSE

TypeOK ==
  /\ hoistPreconditionsMet \in BOOLEAN
  /\ tileRewriteSafe \in BOOLEAN
  /\ uploadedTextureWasWrittenEarlier \in BOOLEAN
  /\ stepCount \in 0..MaxStep
  /\ hoistHazardOrStateDriftFault \in BOOLEAN
  /\ unsafeTileInputRewriteFault \in BOOLEAN
  /\ uploadedTextureLivenessLossFault \in BOOLEAN

AttemptLiveHoistedReplay ==
  /\ stepCount < MaxStep
  /\ LET allow == IF EnforceHoistStateAndHazardSafety THEN hoistPreconditionsMet ELSE TRUE
         bad == allow /\ ~hoistPreconditionsMet
     IN
     /\ hoistHazardOrStateDriftFault' = (hoistHazardOrStateDriftFault \/ bad)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<hoistPreconditionsMet, tileRewriteSafe, uploadedTextureWasWrittenEarlier,
                    unsafeTileInputRewriteFault, uploadedTextureLivenessLossFault>>

AttemptTileInputSamplerRewrite ==
  /\ stepCount < MaxStep
  /\ LET allow == IF EnforceTileInputRewritePreconditions THEN tileRewriteSafe ELSE TRUE
         bad == allow /\ ~tileRewriteSafe
     IN
     /\ unsafeTileInputRewriteFault' = (unsafeTileInputRewriteFault \/ bad)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<hoistPreconditionsMet, tileRewriteSafe, uploadedTextureWasWrittenEarlier,
                    hoistHazardOrStateDriftFault, uploadedTextureLivenessLossFault>>

ProcessTextureSubresourceUpload ==
  /\ stepCount < MaxStep
  /\ LET marksTargetLive == IF EnforceTargetedTextureUploadLiveness THEN TRUE ELSE FALSE
         bad == uploadedTextureWasWrittenEarlier /\ ~marksTargetLive
     IN
     /\ uploadedTextureLivenessLossFault' = (uploadedTextureLivenessLossFault \/ bad)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<hoistPreconditionsMet, tileRewriteSafe, uploadedTextureWasWrittenEarlier,
                    hoistHazardOrStateDriftFault, unsafeTileInputRewriteFault>>

Done ==
  /\ stepCount >= MaxStep
  /\ UNCHANGED vars

Next ==
  \/ AttemptLiveHoistedReplay
  \/ AttemptTileInputSamplerRewrite
  \/ ProcessTextureSubresourceUpload
  \/ Done

Spec == Init /\ [][Next]_vars

NoHoistHazardOrStateDrift == ~hoistHazardOrStateDriftFault
NoUnsafeTileInputRewrite == ~unsafeTileInputRewriteFault
NoUploadedTextureLivenessLoss == ~uploadedTextureLivenessLossFault

====
