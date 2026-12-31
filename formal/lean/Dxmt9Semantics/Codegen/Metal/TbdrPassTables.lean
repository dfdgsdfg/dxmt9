import Dxmt9Semantics
import Dxmt9Pass.PassAndBarrier
import Dxmt9State.BindingShadow
import Dxmt9Semantics.Codegen.CppExtract

namespace Dxmt9Semantics.Codegen

-- ============================================================================
-- Target 2b: `src/dxmt9/metal/generated/dxmt9_tbdr_pass_tables.generated.hpp`
-- ============================================================================

def emitTbdrPassTablesHeader : String :=
  dxmt9_cpp_header%
    namespace "dxmt9::direct_wire::generated"
    source "Dxmt9Semantics.{DrawIndexedBounds,CrossPathRefinement,TbdrPassKernel}Semantics"
    {
      heading "F-BACK-2.1..2.4: Indexed Draw Bounds, BaseVertex, StageIn & Stream Frequency"
      export_fn Dxmt9Semantics.DrawIndexedBounds.indexedTrianglesFit
        as "indexedTrianglesFit"
        (primitives : "std::uint32_t", first : "std::uint32_t",
         ibBytes : "std::uint64_t", wide : "bool") -> "bool"
      export_fn Dxmt9Semantics.DrawIndexedBounds.resolveDrawInstanceCount
        as "resolveDrawInstanceCount"
        (indexed : "bool", stream0Freq : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.DrawIndexedBounds.stageInAllowedForDraw
        as "stageInAllowedForDraw"
        (indexed : "bool", baseVertex : "std::int32_t", stream0Freq : "std::uint32_t") -> "bool"

      heading "F-BACK-5.2: Mid-Chunk Multi-CB Split Policy & Repeat-Indexed Gating"
      verbatim "// Policy ordinals match MidChunkCommitPolicy: 0=Off, 1=PerRenderPass, 2=PerNRecords."
      export_fn Dxmt9Semantics.CrossPathRefinement.shouldSplitSubCbOrd
        as "shouldSplitMidChunkSubCb"
        (policyOrd : "std::uint8_t", moreRecords : "bool", passBoundary : "bool",
         committedSubCbs : "std::uint32_t", recordsInWindow : "std::uint32_t",
         cap : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.CrossPathRefinement.repeatIndexedAllowedForPolicyOrd
        as "repeatIndexedAllowedForMidChunkPolicy"
        (policyOrd : "std::uint8_t") -> "bool"

      heading "R-VERIF-12 / R-BACK-46: TBDR Pass-Coalescing, Store-Elision & Barrier Sync"
      export_struct Dxmt9Semantics.TbdrPassKernel.TbdrBarrierDecision
        as "TbdrBarrierSyncDecision"
      export_fn Dxmt9Semantics.TbdrPassKernel.canCoalescePendingClear
        as "canCoalescePendingClear"
        (rectCount : "std::uint32_t", scissorEnabled : "bool",
         scissorCoversAttachment : "bool", viewportCoversAttachment : "bool",
         requestedAspects : "std::uint8_t", backingPresentAspects : "std::uint8_t",
         activePassOpen : "bool", preservesUnclearedAspects : "bool") -> "bool"
      export_fn Dxmt9Semantics.TbdrPassKernel.computePassCloseDiscardAspects
        as "computePassCloseDiscardAspects"
        (sameNonNullDs : "bool", viewportCoversAttachment : "bool", scissorEnabled : "bool",
         scissorCoversAttachment : "bool", preservesUnclearedAspects : "bool",
         requestedAspects : "std::uint8_t", backingPresentAspects : "std::uint8_t",
         clearRectCount : "std::uint32_t") -> "std::uint8_t"
      export_enum Dxmt9Semantics.TbdrPassKernel.ClearLoweringAction
        as "ClearLoweringAction"
      export_struct Dxmt9Semantics.TbdrPassKernel.InPassClearGuardInput
        as "InPassClearGuardInput"
      export_struct Dxmt9Semantics.TbdrPassKernel.ClearLoweringInput
        as "ClearLoweringInput"
        (requestedAspects : "std::uint8_t" = "0u",
         backingPresentAspects : "std::uint8_t" = "0u",
         openLiveAspects : "std::uint8_t" = "0u")
      export_fn Dxmt9Semantics.TbdrPassKernel.clearCoversFullAttachment
        as "clearCoversFullAttachment"
        (rectCount : "std::uint32_t", anyRectCoversFull : "bool",
         viewportCovers : "bool", scissorEnabled : "bool", scissorCovers : "bool") -> "bool"
      export_fn Dxmt9Semantics.TbdrPassKernel.canEmitInPassClearGuardTyped
        as "canEmitInPassClearGuard"
        (input : "const InPassClearGuardInput&") -> "bool"
      export_fn Dxmt9Semantics.TbdrPassKernel.decideClearLoweringActionTyped
        as "decideClearLoweringAction"
        (input : "const ClearLoweringInput&") -> "ClearLoweringAction"
        default "ClearLoweringAction::CloseAndImmediateClear"
      export_fn Dxmt9Semantics.TbdrPassKernel.lookaheadTailShouldFlushPendingClear
        as "lookaheadTailShouldFlushPendingClear"
        (pendingAspects : "std::uint8_t", lookaheadScanSucceeded : "bool") -> "bool"
      export_fn Dxmt9Semantics.TbdrPassKernel.mustFlushPendingClearBeforeOrd
        as "mustFlushPendingClearBefore"
        (reasonCode : "std::uint8_t", hasPendingClear : "bool",
         preservedAttachment : "bool") -> "bool"
      export_fn Dxmt9Semantics.TbdrPassKernel.decideTbdrBarrierSync
        as "decideTbdrBarrierSync"
        (hazardEpoch : "std::uint64_t", waitedEpoch : "std::uint64_t",
         isWriteHazard : "bool") -> "TbdrBarrierSyncDecision"

      heading "TBDR Stage 1: Deferred Hazard 5-Bitmask FSM, depthAliasGroupId, CbHazardTracker & Cross-Frame Elision"
      export_const Dxmt9Semantics.TbdrPassKernel.kTbdrAllTexSlotsMask
        as "kTbdrAllTexSlotsMask" : "std::uint32_t"
      export_const Dxmt9Semantics.TbdrPassKernel.kTbdrFragSlotsMask
        as "kTbdrFragSlotsMask" : "std::uint32_t"
      export_const Dxmt9Semantics.TbdrPassKernel.kTbdrVertSlotsMask
        as "kTbdrVertSlotsMask" : "std::uint32_t"
      export_const Dxmt9Semantics.TbdrPassKernel.kTbdrAllSubresourcesMask
        as "kTbdrAllSubresourcesMask" : "std::uint64_t"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrShouldBindFragmentStage
        as "tbdrShouldBindFragmentStage"
        (fragmentlessDepthOnly : "bool") -> "bool"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrEffectiveSampledMask
        as "tbdrEffectiveSampledMask"
        (rawSampledMask : "std::uint32_t", activeFusedMask : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrActiveDrawSampledMask
        as "tbdrActiveDrawSampledMask"
        (rawSampledMask : "std::uint32_t", activeFusedMask : "std::uint32_t",
         fragmentlessDepthOnly : "bool") -> "std::uint32_t"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrActiveSampBindMask
        as "tbdrActiveSampBindMask"
        (pendingSampMask : "std::uint32_t", activeDrawSampledMask : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrDeferredSampBindMask
        as "tbdrDeferredSampBindMask"
        (pendingSampMask : "std::uint32_t", activeDrawSampledMask : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrActiveTexBindMask
        as "tbdrActiveTexBindMask"
        (effectiveTexDirtyMask : "std::uint32_t", deferredTexBindMask : "std::uint32_t",
         activeDrawSampledMask : "std::uint32_t", boundWritableMask : "std::uint32_t",
         activeWriteCount : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrDeferredTexBindMask
        as "tbdrDeferredTexBindMask"
        (effectiveTexDirtyMask : "std::uint32_t", deferredTexBindMask : "std::uint32_t",
         activeDrawSampledMask : "std::uint32_t", boundWritableMask : "std::uint32_t",
         activeWriteCount : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrEffectiveTexDirtyMask
        as "tbdrEffectiveTexDirtyMask"
        (texDirtyMask : "std::uint32_t", activeFusedMask : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrNeedSampledMask
        as "tbdrNeedSampledMask"
        (pendingTexMask : "std::uint32_t", pendingSampMask : "std::uint32_t",
         deferredHazardMask : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrSuppressUnusedAlias
        as "tbdrSuppressUnusedAlias"
        (isFusedSlot : "bool", isSampled : "bool", hasActiveWrites : "bool",
         hasRawHazard : "bool") -> "bool"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrShouldDeferTexHazard
        as "tbdrShouldDeferTexHazard"
        (isSampled : "bool", isWritable : "bool", hasUnwaitedWrite : "bool") -> "bool"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrRevalidateMaskOnPassTransition
        as "tbdrRevalidateMaskOnPassTransition"
        (curRevalidateMask : "std::uint32_t", suppressedAliasMask : "std::uint32_t",
         boundWritableMask : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrConsumeDeferredHazardSlots
        as "tbdrConsumeDeferredHazardSlots"
        (deferredHazardMask : "std::uint32_t", sampledMask : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrRemainingDeferredHazardMask
        as "tbdrRemainingDeferredHazardMask"
        (deferredHazardMask : "std::uint32_t", sampledMask : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.TbdrPassKernel.resolveSurfaceOwningTexId
        as "resolveSurfaceOwningTexId"
        (handle : "std::uint64_t", isNullRtNoTex : "bool",
         surfDepthAliasGroupId : "std::uint64_t", aliasTextureId : "std::uint64_t",
         aliasTexDepthGroupId : "std::uint64_t",
         selfTexDepthGroupId : "std::uint64_t") -> "std::uint64_t"
      export_fn Dxmt9Semantics.TbdrPassKernel.resolveSampledTexOwningId
        as "resolveSampledTexOwningId"
        (texHandle : "std::uint64_t", selfTexDepthGroupId : "std::uint64_t") -> "std::uint64_t"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrSubresourceMask
        as "tbdrSubresourceMask"
        (mipLevel : "std::uint32_t", slice : "std::uint32_t") -> "std::uint64_t"
        wide64
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrNextWaitedExecEpoch
        as "tbdrNextWaitedExecEpoch"
        (curWaitedExec : "std::uint64_t", currentEpoch : "std::uint64_t",
         waitNeeded : "bool", consumerMatches : "bool",
         producerMatches : "bool") -> "std::uint64_t"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrNextWaitedDeviceVisEpoch
        as "tbdrNextWaitedDeviceVisEpoch"
        (curWaitedDevVis : "std::uint64_t", currentEpoch : "std::uint64_t",
         waitNeeded : "bool", consumerMatches : "bool", producerMatches : "bool",
         needsDeviceVis : "bool", deviceVisProdMatches : "bool") -> "std::uint64_t"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrFenceSlotForEpoch
        as "tbdrFenceSlotForEpoch" (epoch : "std::uint64_t") -> "std::uint8_t"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrCanUseSingleFenceForWrite
        as "tbdrCanUseSingleFenceForWrite"
        (fencePoolEnabled : "bool", writeMultiDisjoint : "bool",
         slotEpoch : "std::uint64_t", eventEpoch : "std::uint64_t",
         slotStages : "std::uint8_t", prodMask : "std::uint8_t") -> "bool"
      export_fn Dxmt9Semantics.TbdrPassKernel.d3d9CrossFrameDiscardMask
        as "d3d9CrossFrameDiscardMask"
        (isTbdr : "bool", isDepthStencil : "bool", isDiscardable : "bool") -> "std::uint8_t"

      verbatim "// Tracks 1-5: Compute coalescing, DirectEncodeState, island/carried, geom/opaque, waterline."
      export_fn Dxmt9Semantics.TbdrPassKernel.computeEffectiveSubresourceMask
        as "computeEffectiveSubresourceMask"
        (subMask : "std::uint64_t") -> "std::uint64_t"
        wide64
      export_fn Dxmt9Semantics.TbdrPassKernel.computeSubresourceOverlaps
        as "computeSubresourceOverlaps"
        (entryId : "std::uint64_t", queryId : "std::uint64_t",
         entryMask : "std::uint64_t", queryMask : "std::uint64_t") -> "bool"
        wide64
      export_fn Dxmt9Semantics.TbdrPassKernel.computeIntraBarrierKind
        as "computeIntraBarrierKind"
        (rawOrWaw : "bool", warOverlap : "bool") -> "std::uint8_t"
      export_fn Dxmt9Semantics.TbdrPassKernel.computeClearWrittenAfterBarrier
        as "computeClearWrittenAfterBarrier"
        (barrierKind : "std::uint8_t") -> "bool"
      export_fn Dxmt9Semantics.TbdrPassKernel.computeClearReadAfterBarrier
        as "computeClearReadAfterBarrier"
        (barrierKind : "std::uint8_t") -> "bool"
      export_fn Dxmt9Semantics.TbdrPassKernel.renderStateDirtyBits
        as "renderStateDirtyBits"
        (state : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.TbdrPassKernel.coldBlockNeedsCopy
        as "coldBlockNeedsCopy"
        (dstVer : "std::uint64_t", srcVer : "std::uint64_t") -> "bool"
        wide64
      export_fn Dxmt9Semantics.TbdrPassKernel.coldBlockNeedsUmaConstCopy
        as "coldBlockNeedsUmaConstCopy"
        (srcHasUma : "bool", dstVer : "std::uint64_t", srcVer : "std::uint64_t") -> "bool"
        wide64
      export_fn Dxmt9Semantics.TbdrPassKernel.constRangeIncludeMin
        as "constRangeIncludeMin"
        (curMin : "std::uint32_t", curMax : "std::uint32_t",
         start : "std::uint32_t", count : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.TbdrPassKernel.constRangeIncludeMax
        as "constRangeIncludeMax"
        (curMax : "std::uint32_t", start : "std::uint32_t",
         count : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.TbdrPassKernel.umaFlatOverlayBoundsValid
        as "umaFlatOverlayBoundsValid"
        (minReg : "std::uint32_t", maxReg : "std::uint32_t",
         slotBytes : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.TbdrPassKernel.pendingClearCanCoalesceTargets
        as "pendingClearCanCoalesceTargets"
        (curAspects : "std::uint8_t", targetsMatch : "bool", eligible : "bool") -> "bool"
      export_fn Dxmt9Semantics.TbdrPassKernel.subpassReplayBlockerOrd
        as "subpassReplayBlockerOrd"
        (hasPrefixQuery : "bool", hasUmaBank : "bool", hasUmaRing : "bool") -> "std::uint8_t"
      export_fn Dxmt9Semantics.TbdrPassKernel.carriedHintsCloseMask
        as "carriedHintsCloseMask"
        (passOpen : "bool", openedPasses : "std::uint32_t", hintsValid : "bool",
         explicitMask : "std::uint8_t", hintMask : "std::uint8_t",
         pendingMask : "std::uint8_t") -> "std::uint8_t"
      export_enum Dxmt9Semantics.TbdrPassKernel.DeferredCloseReason as "DeferredCloseReason"
      export_struct Dxmt9Semantics.TbdrPassKernel.CarriedDiscardDelta as "CarriedDiscardDelta"
      export_fn Dxmt9Semantics.TbdrPassKernel.shouldPollDeferredCloseLookahead
        as "shouldPollDeferredCloseLookahead"
        (reason : "DeferredCloseReason", tbdr : "bool", passOpen : "bool",
         hasPendingStore : "bool", resetPending : "bool") -> "bool"
      export_fn Dxmt9Semantics.TbdrPassKernel.canApplyDeferredCloseLookahead
        as "canApplyDeferredCloseLookahead"
        (reason : "DeferredCloseReason", tbdr : "bool", dagEnabled : "bool",
         passOpen : "bool", hasPendingStore : "bool", resetPending : "bool",
         hasFreshLookahead : "bool") -> "bool"
      export_fn Dxmt9Semantics.TbdrPassKernel.countCarriedDiscardDelta
        as "countCarriedDiscardDelta"
        (passOpen : "bool", dsDiscardMask : "std::uint8_t", pendingDsMask : "std::uint8_t",
         colorDiscardMask : "std::uint8_t", pendingColorMask : "std::uint8_t") -> "CarriedDiscardDelta"
      export_fn Dxmt9Semantics.TbdrPassKernel.mergedFusionDsDiscardMask
        as "mergedFusionDsDiscardMask"
        (hasInvertedTail : "bool", evDsDiscardMask : "std::uint8_t") -> "std::uint8_t"
      export_fn Dxmt9Semantics.TbdrPassKernel.alphaTestIsAlwaysPass
        as "alphaTestIsAlwaysPass"
        (alphaTestEnable : "std::uint32_t", alphaFunc : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.TbdrPassKernel.blendIsOpaqueOverwrite
        as "blendIsOpaqueOverwrite"
        (blendEnable : "std::uint32_t", srcBlend : "std::uint32_t",
         dstBlend : "std::uint32_t", blendOp : "std::uint32_t",
         sepAlphaEnable : "std::uint32_t", srcBlendAlpha : "std::uint32_t",
         dstBlendAlpha : "std::uint32_t", blendOpAlpha : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.TbdrPassKernel.ffpStageTileInputTexcoordOrd
        as "ffpStageTileInputTexcoordOrd"
        (colorOp : "std::uint32_t", texCoordIndex : "std::uint32_t",
         texTransformFlags : "std::uint32_t", pointSpriteEnable : "bool",
         hasProgrammableVs : "bool", stage : "std::uint32_t") -> "std::uint8_t"
      export_fn Dxmt9Semantics.TbdrPassKernel.cullModeAllowsSignedArea
        as "cullModeAllowsSignedArea"
        (cullMode : "std::uint32_t", areaPos : "bool", areaNeg : "bool") -> "bool"
      export_fn Dxmt9Semantics.TbdrPassKernel.cbWaterlineCanRetireCommitted
        as "cbWaterlineCanRetireCommitted"
        (cbSeq : "std::uint64_t", completedMetal4Seq : "std::uint64_t") -> "bool"
        wide64
      export_fn Dxmt9Semantics.TbdrPassKernel.cbWaterlineAdvanceEpoch
        as "cbWaterlineAdvanceEpoch"
        (curEpoch : "std::uint64_t", cbEpoch : "std::uint64_t") -> "std::uint64_t"
        wide64

      verbatim "// Track 3a: Draw-Access & Fullscreen State Eligibility SSOT Kernels."
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrDrawColorWriteMask
        as "tbdrDrawColorWriteMask"
        (boundRtMask : "std::uint8_t", cwe0 : "std::uint32_t",
         cwe1 : "std::uint32_t", cwe2 : "std::uint32_t",
         cwe3 : "std::uint32_t") -> "std::uint8_t"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrDrawWritesDepth
        as "tbdrDrawWritesDepth"
        (hasDepth : "bool", zEnable : "bool", zWriteEnable : "bool") -> "bool"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrDrawReadsDepth
        as "tbdrDrawReadsDepth"
        (hasDepth : "bool", zEnable : "bool", zFunc : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrDrawReadsStencil
        as "tbdrDrawReadsStencil"
        (hasStencil : "bool", stencilEnable : "bool") -> "bool"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrDrawFullscreenStateEligible
        as "tbdrDrawFullscreenStateEligible"
        (alphaTestEnable : "std::uint32_t", alphaFunc : "std::uint32_t",
         stencilEnable : "std::uint32_t", stencilFunc : "std::uint32_t",
         twoSided : "std::uint32_t", stencilCcwFunc : "std::uint32_t",
         cullMode : "std::uint32_t", clipPlaneEnable : "std::uint32_t",
         fillMode : "std::uint32_t", zEnable : "std::uint32_t",
         zFunc : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrDrawFullscreenColorMask
        as "tbdrDrawFullscreenColorMask"
        (stateEligible : "bool", blendOpaque : "bool",
         boundRtMask : "std::uint8_t", cwe0 : "std::uint32_t",
         cwe1 : "std::uint32_t", cwe2 : "std::uint32_t",
         cwe3 : "std::uint32_t", psWrittenColorMask : "std::uint8_t") -> "std::uint8_t"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrDrawFullscreenDepthEligible
        as "tbdrDrawFullscreenDepthEligible"
        (stateEligible : "bool", hasDepth : "bool", zEnable : "std::uint32_t",
         zWriteEnable : "std::uint32_t", zFunc : "std::uint32_t") -> "bool"

      verbatim "// Wave 3 (W3.2): Unified regular/fused pass engine & state-transition kernels."
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrPassColorStripMask
        as "tbdrPassColorStripMask"
        (tbdr : "bool", hintsValid : "bool",
         presentColorMask : "std::uint8_t", writtenColorMask : "std::uint8_t",
         clearedColorMask : "std::uint8_t", hasDepthOrStencil : "bool") -> "std::uint8_t"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrCanElideUnwrittenStencil
        as "tbdrCanElideUnwrittenStencil"
        (tbdr : "bool", stencilUndefinedBefore : "bool", clearsStencil : "bool",
         hintsValid : "bool", passWritesStencil : "bool",
         openAtChunkEnd : "bool") -> "bool"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrCanElideDeferredUnwrittenStencil
        as "tbdrCanElideDeferredUnwrittenStencil"
        (tbdr : "bool", stencilUndefinedAtOpen : "bool",
         passEverWroteStencil : "bool") -> "bool"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrResolveColorLoadActionOrd
        as "tbdrResolveColorLoadActionOrd"
        (clearing : "bool", tbdr : "bool", undefinedBefore : "bool",
         fullscreenOverwrite : "bool", undefinedLegacy : "bool") -> "std::uint32_t"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrResolveColorStoreActionOrd
        as "tbdrResolveColorStoreActionOrd"
        (deferColor : "bool", hasResolve : "bool", discardColor : "bool") -> "std::uint32_t"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrResolveDsLoadActionOrd
        as "tbdrResolveDsLoadActionOrd"
        (clearing : "bool", tbdr : "bool", allowDontCare : "bool") -> "std::uint32_t"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrResolveDsStoreActionOrd
        as "tbdrResolveDsStoreActionOrd"
        (deferStore : "bool", eagerDiscard : "bool") -> "std::uint32_t"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrAttachmentNeedsPrivateBacking
        as "tbdrAttachmentNeedsPrivateBacking"
        (loadActOrd : "std::uint32_t", storeActOrd : "std::uint32_t",
         needPrivateForSrgb : "bool") -> "bool"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrDsWrittenInPass
        as "tbdrDsWrittenInPass"
        (hasDs : "bool", hasDepth : "bool", hasStencil : "bool", tbdr : "bool",
         clearDepth : "bool", clearStencil : "bool", hintsValid : "bool",
         passWritesDepth : "bool", passWritesStencil : "bool",
         depthStoreOrd : "std::uint32_t", stencilStoreOrd : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.TbdrPassKernel.tbdrStateChangeDirtyBits
        as "tbdrStateChangeDirtyBits"
        (declOrFvfChanged : "bool", vsChanged : "bool", hasVs : "bool",
         psChanged : "bool", hasPs : "bool", fogTableActive : "bool") -> "std::uint8_t"

      heading "R-VERIF-11.1 / 12: DirectBindingShadow & PassAndBarrier Extracted Kernels"
      export_enum Dxmt9Pass.HazardKind as "TbdrHazardKind"
      export_fn Dxmt9Pass.needsDeviceVisibility
        as "tbdrHazardNeedsDeviceVisibility"
        (hk : "TbdrHazardKind") -> "bool"
      export_fn Dxmt9Pass.isSatisfiedScalar
        as "tbdrBarrierIsSatisfied"
        (waited : "std::uint64_t", hazardEpoch : "std::uint64_t") -> "bool"
        wide64
      export_fn Dxmt9Pass.islandRequiresUmaRing
        as "tbdrIslandRequiresUmaRing"
        (hasUmaConst : "bool", hasSharedUp : "bool") -> "bool"
      export_fn Dxmt9Pass.allowIslandHoistEx
        as "tbdrAllowIslandHoistEx"
        (hasUmaConst : "bool", hasSharedUp : "bool", hasInOrderUpload : "bool") -> "bool"
      export_struct Dxmt9Pass.GroupStoreHints as "TbdrGroupStoreHints"
        (colorDiscardMask : "std::uint8_t" = "0u",
         dsDiscardMask : "std::uint8_t" = "0u",
         deferColorStoreMask : "std::uint8_t" = "0u")
      export_fn Dxmt9Pass.allowIslandSchedule
        as "tbdrAllowIslandSchedule"
        (hasUmaConst : "bool", hasSharedUp : "bool", hasInOrderUpload : "bool",
         hasUmaRing : "bool", atomicSingleCb : "bool") -> "bool"
      export_fn Dxmt9Pass.canCoalesceScheduledPair
        as "tbdrCanCoalesceScheduledPair"
        (prevValid : "bool", curValid : "bool", sameTargets : "bool",
         sameSrgb : "bool", origOrderIncreasing : "bool", curHasClear : "bool",
         hasSelfRawHazard : "bool", curFeedsNextFusion : "bool") -> "bool"
      export_fn Dxmt9Pass.finalizeGroupStoreHints
        as "tbdrFinalizeGroupStoreHints"
        (groupValid : "bool", hasInvertedTail : "bool",
         tailColorDiscard : "std::uint8_t", tailDsDiscard : "std::uint8_t",
         tailDeferColor : "std::uint8_t", tailDeferDs : "bool",
         tailOpenAtEnd : "bool") -> "TbdrGroupStoreHints"
      export_fn Dxmt9Pass.evalSubpassPairGateOrd
        as "tbdrSubpassPairGateOrd"
        (scanChunk : "bool", splitByPerN : "bool", hitQueryOrInPassClear : "bool",
         hasSharedUp : "bool", hasUmaRing : "bool", boundedContiguous : "bool",
         hasBlockingUpload : "bool") -> "std::uint8_t"
      export_fn Dxmt9Pass.shouldClosePassBeforeIsland
        as "tbdrShouldClosePassBeforeIsland"
        (useHoist : "bool") -> "bool"
      export_fn Dxmt9Pass.shouldCopyStateBeforeUnfusedPass
        as "tbdrShouldCopyStateBeforeUnfusedPass"
        (useHoist : "bool") -> "bool"
      export_fn Dxmt9Pass.evalFusionPairPreFilterOrd
        as "tbdrFusionPairPreFilterOrd"
        (feedsRt : "bool", prodOpenAtEnd : "bool", anySrgb : "bool", dsConflict : "bool",
         surfacesCompatible : "bool", consumerShaderPreRejectOrd : "std::uint8_t") -> "std::uint8_t"
      export_fn Dxmt9Pass.evalConsumerSlotPreRejectOrd
        as "tbdrConsumerSlotPreRejectOrd"
        (isVertexSlot : "bool", isProgrammablePs : "bool", psKnown : "bool",
         psSlotValid : "bool", psSlotVPos : "bool", vsKnown : "bool",
         vsValid : "bool") -> "std::uint8_t"
      export_fn Dxmt9Pass.combineConsumerPreRejectOrd
        as "tbdrCombineConsumerPreRejectOrd"
        (passWholePreReject : "std::uint8_t", fedRejectPsCoord : "bool",
         fedRejectVs : "bool") -> "std::uint8_t"
      export_fn Dxmt9Pass.isPureBufferUpload
        as "tbdrIsPureBufferUpload"
        (hasTextureUpload : "bool") -> "bool"
      export_fn Dxmt9Pass.canBridgeUploadGapInOrder
        as "tbdrCanBridgeUploadGapInOrder"
        (prevFeedsCur : "bool", gapOnlyStateOrPureBufUpload : "bool") -> "bool"
      export_fn Dxmt9Pass.evalPendingUploadRangeLookup
        as "tbdrEvalPendingUploadRangeLookup"
        (byteOffset : "std::uint64_t", copyDst : "std::uint64_t",
         copySize : "std::uint64_t", isDiscardFull : "bool") -> "std::uint8_t"
        wide64
      export_fn Dxmt9Pass.vsPosTransformIsValid
        as "tbdrVsPosTransformIsValid"
        (kind : "std::uint8_t") -> "bool"
      export_fn Dxmt9Pass.vsPosTransformIsDirectNdc
        as "tbdrVsPosTransformIsDirectNdc"
        (kind : "std::uint8_t") -> "bool"
      export_fn Dxmt9Pass.vsPosTransformIsMatrix
        as "tbdrVsPosTransformIsMatrix"
        (kind : "std::uint8_t") -> "bool"
      export_fn Dxmt9Pass.vsPosTransformForcesWOne
        as "tbdrVsPosTransformForcesWOne"
        (kind : "std::uint8_t") -> "bool"
      export_enum Dxmt9State.BindingShadow.BufferBindAction as "ShadowBufferBindAction"
      export_struct Dxmt9State.BindingShadow.RasterizerBindDelta as "ShadowRasterizerDelta"
      export_fn Dxmt9State.BindingShadow.decidePsoBindScalar
        as "shadowDecidePsoBind"
        (lastPso : "std::uint64_t", psoHandle : "std::uint64_t") -> "bool"
        wide64
      export_fn Dxmt9State.BindingShadow.decideConstSlotBindAction
        as "shadowDecideConstBind"
        (curHandle : "std::uint64_t", curOffset : "std::uint64_t",
         handle : "std::uint64_t", offset : "std::uint64_t") -> "ShadowBufferBindAction"
        wide64
      export_fn Dxmt9State.BindingShadow.decideStreamSlotBindAction
        as "shadowDecideStreamBind"
        (valid : "bool", curHandle : "std::uint64_t", curOffset : "std::uint64_t",
         curStride : "std::uint32_t", handle : "std::uint64_t",
         offset : "std::uint64_t", stride : "std::uint32_t") -> "ShadowBufferBindAction"
        wide64
      export_fn Dxmt9State.BindingShadow.decideSimpleHandleSlotBind
        as "shadowDecideSimpleHandleBind"
        (valid : "bool", curHandle : "std::uint64_t", handle : "std::uint64_t") -> "bool"
        wide64
      export_fn Dxmt9State.BindingShadow.decideRasterizerDeltaScalar
        as "shadowDecideRasterizerDelta"
        (hasBound : "bool", lastFill : "std::uint32_t", lastCull : "std::uint32_t",
         lastDepth : "std::uint32_t", lastSlope : "std::uint32_t",
         lastDepthClip : "std::uint32_t",
         fill : "std::uint32_t", cull : "std::uint32_t",
         depth : "std::uint32_t", slope : "std::uint32_t",
         depthClip : "std::uint32_t") -> "ShadowRasterizerDelta"

      heading "Stage 1-B2: ProgressLedger Monotonic Watermark & Fail-Stop Rebase Kernels"
      export_struct Dxmt9Semantics.ProgressLedger.QueueFailStopRebaseResult
        as "QueueFailStopRebaseDecision" wide64
      export_struct Dxmt9Semantics.ProgressLedger.SharedRingRebaseResult
        as "SharedRingRebaseDecision" wide64
      export_fn Dxmt9Semantics.ProgressLedger.advanceWatermarkMonotonic
        as "advanceWatermarkMonotonic"
        (cur : "std::uint64_t", target : "std::uint64_t") -> "std::uint64_t"
        wide64
      export_fn Dxmt9Semantics.ProgressLedger.computeQueueFailStopRebase
        as "computeQueueFailStopRebase"
        (curCompletedSeq : "std::uint64_t", curPresentCompletedSeq : "std::uint64_t",
         curDirectEncodedSeq : "std::uint64_t", curCompletedPresentOrd : "std::uint64_t",
         lastAdmittedSeq : "std::uint64_t", lastAdmittedOrd : "std::uint64_t",
         lastPresentOrd : "std::uint64_t") -> "QueueFailStopRebaseDecision"
        wide64
      export_fn Dxmt9Semantics.ProgressLedger.computeSharedRingRebase
        as "computeSharedRingRebase"
        (cmdProducerSeq : "std::uint64_t", cmdProducerPresentOrd : "std::uint64_t",
         uploadProducerCursor : "std::uint64_t",
         constProducerCursor : "std::uint64_t") -> "SharedRingRebaseDecision"
        wide64
    }

end Dxmt9Semantics.Codegen
