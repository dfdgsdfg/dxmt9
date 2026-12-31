import Dxmt9Semantics
import Dxmt9State.PsoMemo
import Dxmt9Semantics.Codegen.CppExtract

namespace Dxmt9Semantics.Codegen

-- ============================================================================
-- Target 2c: `src/dxmt9/metal_base/generated/dxmt9_pipeline_policy_tables.generated.hpp`
-- ============================================================================

def emitPipelinePolicyTablesHeader : String :=
  dxmt9_cpp_header%
    namespace "dxmt9::pipeline::generated"
    source "Dxmt9Semantics.{TexturePolicyPresent,PsoCacheNonInterference}Semantics"
    {
      heading "F-BACK-3.1, 3.3, 3.4: Texture Usage Lattice, Present Pacing ADT & MTLHeap"
      export_fn Dxmt9Semantics.TexturePolicyPresent.promoteTextureUsageMask
        as "promoteTextureUsageMask"
        (curMask : "std::uint32_t", reqMask : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.TexturePolicyPresent.isTextureFeedbackLoop
        as "isTextureFeedbackLoop"
        (rtTexId : "std::uint64_t", sampledTexId : "std::uint64_t",
         rtBound : "bool", sampledBound : "bool") -> "bool"
      export_enum Dxmt9Semantics.TexturePolicyPresent.PresentPacingModeKind
        as "PresentPacingModeKind"
      export_struct Dxmt9Semantics.TexturePolicyPresent.PresentPacingModeResult
        as "PresentPacingModeResult"
        (kind : "PresentPacingModeKind" = "PresentPacingModeKind::ImmediateUnlocked")
      verbatim "// App interval ordinals match core::PresentInterval: 0=Immediate, 1=Default, 2=Two."
      export_fn Dxmt9Semantics.TexturePolicyPresent.resolveEffectivePresentIntervalOrd
        as "resolveEffectivePresentInterval"
        (appIntervalOrd : "std::uint32_t", overrideInterval : "std::int32_t",
         disableVsync : "bool") -> "std::uint32_t"
      export_fn Dxmt9Semantics.TexturePolicyPresent.resolvePresentPacingModeOrd
        as "resolvePresentPacingMode"
        (appIntervalOrd : "std::uint32_t", overrideInterval : "std::int32_t",
         disableVsync : "bool", layerDisplaySync : "bool",
         headless : "bool") -> "PresentPacingModeResult"
      export_fn Dxmt9Semantics.TexturePolicyPresent.advanceClockTickNs
        as "advanceClockTickNs"
        (prevTickNs : "std::uint64_t", nowNs : "std::uint64_t",
         periodNs : "std::uint64_t", leadMarginNs : "std::uint64_t",
         maxBacklogFrames : "std::uint32_t") -> "std::uint64_t"
      export_fn Dxmt9Semantics.TexturePolicyPresent.asyncPresentEligible
        as "asyncPresentEligible"
        (asyncEnabled : "bool", isImmediate : "bool", hasFrameLimit : "bool",
         hasClockHz : "bool", isHeadless : "bool", hasCapture : "bool",
         hasMirror : "bool") -> "bool"
      export_fn Dxmt9Semantics.TexturePolicyPresent.stepJitPacerDelayNs
        as "stepJitPacerDelayNs"
        (curDelayNs : "std::uint64_t", observedBlockNs : "std::uint64_t",
         targetNs : "std::uint64_t", incThreshNs : "std::uint64_t",
         lowGuardNs : "std::uint64_t", maxStepUpNs : "std::uint64_t",
         maxDelayNs : "std::uint64_t", isFifo : "bool", dropped : "bool",
         resetFlag : "bool") -> "std::uint64_t"
      export_fn Dxmt9Semantics.TexturePolicyPresent.halfRefreshDisplayPeriodNs
        as "halfRefreshDisplayPeriodNs"
        (refreshHz : "std::uint32_t") -> "std::uint64_t"
      export_fn Dxmt9Semantics.TexturePolicyPresent.halfRefreshProducerPeriodNs
        as "halfRefreshProducerPeriodNs"
        (refreshHz : "std::uint32_t") -> "std::uint64_t"
      export_fn Dxmt9Semantics.TexturePolicyPresent.computeHalfRefreshPacerDelayNs
        as "computeHalfRefreshPacerDelayNs"
        (curJitDelayNs : "std::uint64_t", frameElapsedNs : "std::uint64_t",
         producerPeriodNs : "std::uint64_t", maxDelayNs : "std::uint64_t",
         dropped : "bool", resetFlag : "bool") -> "std::uint64_t"
      export_fn Dxmt9Semantics.TexturePolicyPresent.dualTickRealPresentNs
        as "dualTickRealPresentNs"
        (anchorReadyNs : "std::uint64_t", displayPeriodNs : "std::uint64_t",
         gpuFgEstNs : "std::uint64_t") -> "std::uint64_t"

      export_const Dxmt9Semantics.TexturePolicyPresent.kHeapEligibilityFootprintBytes
        as "kHeapEligibilityMaxBytes" : "std::uint64_t"
      export_const Dxmt9Semantics.TexturePolicyPresent.kManagedHeapBufferMaxBytes
        as "kManagedHeapBufferMaxBytes" : "std::uint64_t"
      export_fn Dxmt9Semantics.TexturePolicyPresent.usageBlocksHeap
        as "usageBlocksHeapAllocation" (usage : "std::uint32_t") -> "bool"
      verbatim "// Returns HeapFamily ordinal (0=PrivateTexture, 1=SharedTextureUm), or 0xFFu for direct."
      export_fn Dxmt9Semantics.TexturePolicyPresent.classifyTextureHeapWithSharedOrd
        as "classifyTextureHeapFamily"
        (footprintBytes : "std::uint64_t", poolOrd : "std::uint32_t",
         usage : "std::uint32_t", isShared : "bool" = "false") -> "std::uint8_t"
      verbatim "// Track 3a: MTLHeap family storage-mode guard (aa52c991)."
      export_fn Dxmt9Semantics.TexturePolicyPresent.heapStorageModeCompatible
        as "heapStorageModeCompatible"
        (familyStorageMode : "std::uint32_t", texStorageMode : "std::uint32_t") -> "bool"
      verbatim "// Track 3a: Core buffer versioned-backing / rename predicates (0823c701)."
      export_fn Dxmt9Semantics.ResourceCreate.coreBufferIsDynamicRename
        as "coreBufferIsDynamicRename"
        (corePool : "std::uint32_t", coreUsage : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.ResourceCreate.coreBufferIsManagedVersioned
        as "coreBufferIsManagedVersioned"
        (corePool : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.ResourceCreate.coreBufferHasVersionedBacking
        as "coreBufferHasVersionedBacking"
        (corePool : "std::uint32_t", coreUsage : "std::uint32_t") -> "bool"
      verbatim "// Returns HeapFamily ordinal (2=SharedBuffer), or 0xFFu for direct."
      export_fn Dxmt9Semantics.TexturePolicyPresent.classifyBufferHeapOrd
        as "classifyBufferHeapFamily"
        (footprintBytes : "std::uint64_t", poolOrd : "std::uint32_t",
         usage : "std::uint32_t") -> "std::uint8_t"
      export_fn Dxmt9Semantics.TexturePolicyPresent.heapEligibleForReclaim
        as "heapEligibleForReclaim"
        (liveMembers : "std::uint32_t", lastUsedSeq : "std::uint64_t",
         completedSeq : "std::uint64_t") -> "bool"

      heading "F-BACK-4.1..4.2 & F-REC-1.1: Archive Admission & Snapshot Cache Non-Interference"
      export_fn Dxmt9Semantics.PsoCacheNonInterference.isProductionArchiveEligibleFlat
        as "isProductionArchiveEligible"
        (trimUnusedVaryings : "bool", forceFullscreenVertex : "bool",
         flipTranslatedVertexY : "bool", forceFragmentShaderColor : "bool",
         disableAlphaTest : "bool", disableFog : "bool",
         forceTextureWhite : "bool", forceSampledDepthWhite : "bool",
         hasFragmentMode : "bool", forcePixelVFlip : "bool",
         debugFfpUv : "bool", debugFfpTexture : "bool",
         debugFfpAlpha : "bool") -> "bool"
      export_fn Dxmt9Semantics.PsoCacheNonInterference.archiveBackendNamespace
        as "archiveBackendNamespace" (airBackend : "bool") -> "std::uint32_t"
      export_fn Dxmt9Semantics.PsoCacheNonInterference.snapshotCacheEntryValid
        as "snapshotCacheEntryValid"
        (entryEpoch : "std::uint64_t", curEpoch : "std::uint64_t",
         entryHash : "std::uint64_t", curHash : "std::uint64_t",
         dirty : "bool") -> "bool"
      verbatim "// Wave 2 (W2.3): Archive compaction, milestone save, and remediation policies."
      export_enum Dxmt9Semantics.PsoCacheNonInterference.ArchiveRemediationAction
        as "ArchiveRemediationAction"
      export_fn Dxmt9Semantics.PsoCacheNonInterference.shouldEnableSessionCompaction
        as "shouldEnableSessionCompaction"
        (explicitRequest : "bool", populatedDeltaSlots : "std::uint32_t",
         maxDeltaSlots : "std::uint32_t", totalDeltaBytes : "std::uint64_t",
         baseBytes : "std::uint64_t") -> "bool"
      export_fn Dxmt9Semantics.PsoCacheNonInterference.shouldCommitCompactedBase
        as "shouldCommitCompactedBase"
        (compactionSessionActive : "bool", capturedPipelines : "std::uint64_t",
         minCapturedForCommit : "std::uint64_t") -> "bool"
      export_fn Dxmt9Semantics.PsoCacheNonInterference.compactedBaseMinBytes
        as "compactedBaseMinBytes"
        (existingBaseBytes : "std::uint64_t", maxExistingDeltaBytes : "std::uint64_t",
         minRetentionPercent : "std::uint64_t") -> "std::uint64_t"
      export_fn Dxmt9Semantics.PsoCacheNonInterference.shouldPromoteCompactedBaseBytes
        as "shouldPromoteCompactedBaseBytes"
        (candidateBytes : "std::uint64_t", existingBaseBytes : "std::uint64_t",
         maxExistingDeltaBytes : "std::uint64_t",
         minRetentionPercent : "std::uint64_t") -> "bool"
      export_fn Dxmt9Semantics.PsoCacheNonInterference.compactionMinCapturedForCommit
        as "compactionMinCapturedForCommit"
        (minCapturedBase : "std::uint64_t", existingBasePsoCount : "std::uint64_t",
         maxExistingDeltaPsoCount : "std::uint64_t", existingBaseBytes : "std::uint64_t",
         maxExistingDeltaBytes : "std::uint64_t",
         minRetentionPercent : "std::uint64_t") -> "std::uint64_t"
      export_fn Dxmt9Semantics.PsoCacheNonInterference.shouldMilestoneSave
        as "shouldMilestoneSave"
        (savePoisoned : "bool", presentCount : "std::uint64_t",
         lastNewEntryPresent : "std::uint64_t", entriesAddedThisSession : "std::uint64_t",
         entriesAddedAtLastSave : "std::uint64_t", savesPerformed : "std::uint64_t",
         presentMilestone : "std::uint64_t", quiescencePresents : "std::uint64_t",
         reArmBatchEntries : "std::uint64_t") -> "bool"
      export_fn Dxmt9Semantics.PsoCacheNonInterference.classifyArchiveRemediation
        as "classifyArchiveRemediation"
        (fileExists : "bool", fileTooSmall : "bool", abiStampPresent : "bool",
         abiMatches : "bool", loadSucceeded : "bool",
         failureKind : "std::uint32_t") -> "ArchiveRemediationAction"

      verbatim "// Track 5: Memoryless -> Private promotion & MTLResidencySet constraints."
      export_fn Dxmt9Semantics.TexturePolicyPresent.surfaceEligibleForMemoryless
        as "surfaceEligibleForMemoryless"
        (depthAliased : "bool", tbdrOpts : "bool", supportsApple3 : "bool",
         discardable : "bool", lockable : "bool", shared : "bool",
         isDepthStencil : "bool", sampleCountGt1 : "bool",
         isPrivateStorage : "bool") -> "bool"
      export_fn Dxmt9Semantics.TexturePolicyPresent.surfaceShouldRegisterInResidency
        as "surfaceShouldRegisterInResidency"
        (hasTexture : "bool", isMemoryless : "bool") -> "bool"
      export_fn Dxmt9Semantics.TexturePolicyPresent.surfaceShouldCreatePrivateSrgbView
        as "surfaceShouldCreatePrivateSrgbView"
        (supportsSrgbView : "bool", isMemoryless : "bool") -> "bool"
      export_fn Dxmt9Semantics.TexturePolicyPresent.surfaceUndefinedAspectMaskOnCreate
        as "surfaceUndefinedAspectMaskOnCreate"
        (tbdrOpts : "bool", shared : "bool", depthAliased : "bool") -> "std::uint8_t"
      export_fn Dxmt9Semantics.TexturePolicyPresent.surfacePromoteRetireSeq
        as "surfacePromoteRetireSeq"
        (retireSeqId : "std::uint64_t", lastUsedSeqId : "std::uint64_t") -> "std::uint64_t"
        wide64

      verbatim "// Track C (3.9): Present / Async Ring / HUD Policy SSOT."
      export_fn Dxmt9Semantics.TexturePolicyPresent.resolvePresentHdrActive
        as "resolvePresentHdrActive"
        (hdrCfg : "bool", isOffscreen : "bool", supportsEdr : "bool") -> "bool"
      export_fn Dxmt9Semantics.TexturePolicyPresent.resolvePresentLayerPixelFormat
        as "resolvePresentLayerPixelFormat"
        (hdrActive : "bool") -> "std::uint32_t"
      export_fn Dxmt9Semantics.TexturePolicyPresent.resolvePresentLayerFramebufferOnly
        as "resolvePresentLayerFramebufferOnly"
        (forceNonFbOnly : "bool", envFbOnly : "bool") -> "bool"
      export_fn Dxmt9Semantics.TexturePolicyPresent.clampPresentMaxDrawableCount
        as "clampPresentMaxDrawableCount"
        (requested : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.TexturePolicyPresent.resolvePresentTargetDim
        as "resolvePresentTargetDim"
        (drawableDim : "std::uint64_t", fallbackDim : "std::uint64_t") -> "std::uint64_t"
        wide64
      export_fn Dxmt9Semantics.TexturePolicyPresent.resolvePresentSdrPipelineIdx
        as "resolvePresentSdrPipelineIdx"
        (opaqueAlpha : "bool", applyGamma : "bool") -> "std::uint32_t"
      export_fn Dxmt9Semantics.TexturePolicyPresent.resolvePresentHdrPipelineIdx
        as "resolvePresentHdrPipelineIdx"
        (opaqueAlpha : "bool", sourceIsFloat : "bool", applyGamma : "bool") -> "std::uint32_t"
      export_fn Dxmt9Semantics.TexturePolicyPresent.presentBlitFastPathEligible
        as "presentBlitFastPathEligible"
        (allowBlit : "bool", hasOutput : "bool", useAsyncRing : "bool",
         hdrActive : "bool", fbOnly : "bool", applyGamma : "bool",
         opaqueAlpha : "bool", hasSrc : "bool", hasDst : "bool",
         srcW : "std::uint64_t", srcH : "std::uint64_t",
         dstW : "std::uint64_t", dstH : "std::uint64_t",
         srcFmt : "std::uint64_t", dstFmt : "std::uint64_t") -> "bool"
        wide64
      export_fn Dxmt9Semantics.TexturePolicyPresent.shouldSplitPresentCommandBuffer
        as "shouldSplitPresentCommandBuffer"
        (hasActiveSceneWork : "bool", canCoalescePresent : "bool") -> "bool"
      export_fn Dxmt9Semantics.TexturePolicyPresent.workerGpuInFlightPresentTarget
        as "workerGpuInFlightPresentTarget"
        (presentOrdinal : "std::uint64_t", maxGpuInFlight : "std::uint32_t") -> "std::uint64_t"
        wide64
      export_fn Dxmt9Semantics.TexturePolicyPresent.asyncPresentRingNeedsRealloc
        as "asyncPresentRingNeedsRealloc"
        (curW : "std::uint32_t", curH : "std::uint32_t", curFmt : "std::uint32_t",
         reqW : "std::uint32_t", reqH : "std::uint32_t", reqFmt : "std::uint32_t",
         hasSlot0 : "bool") -> "bool"
      export_fn Dxmt9Semantics.TexturePolicyPresent.asyncPresentSlotBlitCompatible
        as "asyncPresentSlotBlitCompatible"
        (hasSrc : "bool", hasDst : "bool", hasQueue : "bool",
         srcW : "std::uint64_t", srcH : "std::uint64_t", srcFmt : "std::uint64_t",
         dstW : "std::uint64_t", dstH : "std::uint64_t", dstFmt : "std::uint64_t") -> "bool"
        wide64
      export_fn Dxmt9Semantics.TexturePolicyPresent.resolvePresentLayerDisplaySync
        as "resolvePresentLayerDisplaySync"
        (pacingDisplaySync : "bool", asyncEligible : "bool",
         isOffscreen : "bool", asyncDisplaySync : "bool") -> "bool"
      export_fn Dxmt9Semantics.TexturePolicyPresent.hudActualFpsCenti
        as "hudActualFpsCenti"
        (frames : "std::uint64_t", elapsedNs : "std::uint64_t") -> "std::uint64_t"
        wide64
      export_fn Dxmt9Semantics.TexturePolicyPresent.computeAsyncPresentTargetVsyncNs
        as "computeAsyncPresentTargetVsyncNs"
        (nowNs : "std::uint64_t", lastPresentedNs : "std::uint64_t",
         lastScheduledVsyncNs : "std::uint64_t", periodNs : "std::uint64_t") -> "std::uint64_t"
        wide64
      export_fn Dxmt9Semantics.TexturePolicyPresent.computeAsyncPresentSleepNs
        as "computeAsyncPresentSleepNs"
        (nowNs : "std::uint64_t", targetVsyncNs : "std::uint64_t",
         leadNs : "std::uint64_t", periodNs : "std::uint64_t") -> "std::uint64_t"
        wide64
      export_fn Dxmt9Semantics.TexturePolicyPresent.stepAsyncPresentLeadNs
        as "stepAsyncPresentLeadNs"
        (curLeadNs : "std::uint64_t", emaBlitNs : "std::uint64_t",
         periodNs : "std::uint64_t", missedDeadline : "bool") -> "std::uint64_t"
        wide64
      export_fn Dxmt9Semantics.TexturePolicyPresent.detectAsyncPresentDeadlineMiss
        as "detectAsyncPresentDeadlineMiss"
        (hadAnchor : "bool", presentedTimeNs : "std::uint64_t",
         targetVsyncNs : "std::uint64_t", presentedDeltaNs : "std::uint64_t",
         periodNs : "std::uint64_t") -> "bool"
        wide64
      export_fn Dxmt9Semantics.TexturePolicyPresent.refineAsyncPresentPeriodNs
        as "refineAsyncPresentPeriodNs"
        (curPeriodNs : "std::uint64_t", nomPeriodNs : "std::uint64_t",
         observedDeltaNs : "std::uint64_t") -> "std::uint64_t"
        wide64
      export_fn Dxmt9Semantics.TexturePolicyPresent.shouldRefreshHudNs
        as "shouldRefreshHudNs"
        (nowNs : "std::uint64_t", lastRefreshNs : "std::uint64_t",
         minIntervalNs : "std::uint64_t") -> "bool"
        wide64
      export_fn Dxmt9Semantics.TexturePolicyPresent.hudSaturatingDelta
        as "hudSaturatingDelta"
        (curr : "std::uint64_t", prev : "std::uint64_t") -> "std::uint64_t"
        wide64
      export_fn Dxmt9Semantics.TexturePolicyPresent.hudAvgDivisor
        as "hudAvgDivisor"
        (frames : "std::uint64_t") -> "std::uint64_t"
        wide64
      export_fn Dxmt9Semantics.TexturePolicyPresent.hudShouldActivate
        as "hudShouldActivate"
        (hudEnabled : "bool", mtlHudEnv : "bool") -> "bool"

      heading "R-VERIF-11.2: DirectPsoMemo Slot Lookup & Victim Selection Kernels"
      export_fn Dxmt9State.PsoMemo.psoMemoLookupWay
        as "psoMemoLookupWay"
        (way0Handle : "std::uint64_t", way0Match : "bool",
         way1Handle : "std::uint64_t", way1Match : "bool") -> "std::uint8_t"
        wide64
      export_fn Dxmt9State.PsoMemo.psoMemoInsertTargetWay
        as "psoMemoInsertTargetWay"
        (readyHandle : "std::uint64_t", nextBit : "bool") -> "std::uint8_t"
        wide64
    }

end Dxmt9Semantics.Codegen
