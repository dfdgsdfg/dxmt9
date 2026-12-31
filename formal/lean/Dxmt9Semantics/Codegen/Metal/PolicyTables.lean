import Dxmt9Lifetime.Lifetime
import Dxmt9Rings.CommandRing
import Dxmt9Rings.RenameRing
import Dxmt9Query.ReplayReceipt
import Dxmt9Semantics.Codegen.CppExtract

namespace Dxmt9Semantics.Codegen

def emitPolicyTablesHeader : String :=
  dxmt9_cpp_header%
    namespace "dxmt9::convert::generated"
    source "formal/lean/Dxmt9{Lifetime/Lifetime,Rings/{RenameRing,CommandRing},Query/ReplayReceipt}.lean"
    {
      verbatim "// W1.4: Unified resource retirement predicates (Dxmt9Lifetime.Lifetime)."
      export_fn Dxmt9Lifetime.isResourceRetired
        as "isResourceRetired"
        (lastUsedSeqId : "std::uint64_t", completedSeqId : "std::uint64_t",
         replayResident : "bool") -> "bool"
      export_fn Dxmt9Lifetime.canReclaimRetiredRecord
        as "canReclaimRetiredRecord"
        (destroyPending : "bool", lastUsedSeqId : "std::uint64_t",
         completedSeqId : "std::uint64_t", replayResident : "bool") -> "bool"

      verbatim "// Readback staging buffer pool & source residency policy (Dxmt9Lifetime.Lifetime)."
      export_const Dxmt9Lifetime.kReadbackStagingMinSlotBytes as "kReadbackStagingMinSlotBytes" : "std::uint64_t"
      export_const Dxmt9Lifetime.kReadbackStagingMaxPooledBytes as "kReadbackStagingMaxPooledBytes" : "std::uint64_t"
      export_const Dxmt9Lifetime.kReadbackStagingMaxTotalBytes as "kReadbackStagingMaxTotalBytes" : "std::uint64_t"
      export_const Dxmt9Lifetime.kReadbackStagingMaxSlots as "kReadbackStagingMaxSlots" : "std::uint32_t"
      export_fn Dxmt9Lifetime.readbackStagingBucketBytes
        as "readbackStagingBucketBytes"
        (requestedBytes : "std::uint64_t") -> "std::uint64_t" wide64
      export_fn Dxmt9Lifetime.readbackStagingSlotCanReuse
        as "readbackStagingSlotCanReuse"
        (stateCode : "std::uint32_t", slotCapacityBytes : "std::uint64_t",
         bucketBytes : "std::uint64_t", lastUsedSeq : "std::uint64_t",
         completedSeq : "std::uint64_t") -> "bool" wide64
      export_fn Dxmt9Lifetime.readbackStagingReleaseNextState
        as "readbackStagingReleaseNextState"
        (submittedSeq : "std::uint64_t", gpuCompleted : "bool") -> "std::uint8_t" wide64
      export_fn Dxmt9Lifetime.readbackStagingCanReclaimRetired
        as "readbackStagingCanReclaimRetired"
        (stateCode : "std::uint32_t", retireAfterSeq : "std::uint64_t",
         completedSeq : "std::uint64_t") -> "bool" wide64
      export_fn Dxmt9Lifetime.readbackStagingCanEvictSlot
        as "readbackStagingCanEvictSlot"
        (stateCode : "std::uint32_t", lastUsedSeq : "std::uint64_t",
         completedSeq : "std::uint64_t") -> "bool" wide64
      export_fn Dxmt9Lifetime.readbackStagingFitsBudget
        as "readbackStagingFitsBudget"
        (liveSlots : "std::uint32_t", totalPooledBytes : "std::uint64_t",
         bucketBytes : "std::uint64_t") -> "bool" wide64
      export_fn Dxmt9Lifetime.readbackSourceResidencyMode
        as "readbackSourceResidencyMode"
        (isAlias : "bool", hasResolve : "bool", aliasUsesParentTexture : "bool",
         parentIsHeapBacked : "bool", hasParentHeap : "bool") -> "std::uint8_t"

      export_fn Dxmt9Rings.RenameRing.canCoalesceStagedRangeFlat
        as "canCoalesceStagedRange"
        (prevObj : "std::uint64_t", prevGen : "std::uint32_t",
         prevDstOff : "std::uint32_t", prevSrcOff : "std::uint32_t",
         prevSize : "std::uint32_t",
         nextObj : "std::uint64_t", nextGen : "std::uint32_t",
         nextDstOff : "std::uint32_t", nextSrcOff : "std::uint32_t",
         nextFlags : "std::uint32_t") -> "bool" wide64
      export_fn Dxmt9Rings.RenameRing.requiresChunkSealBeforeStagedLock
        as "requiresChunkSealBeforeStagedLock"
        (isDiscard : "bool", referencedInPendingChunk : "bool") -> "bool"

      verbatim "// Pilot 1: Kernel-derived RenameRing types & bounded scans (R-VERIF-22.5, 22.6, 22.10)."
      export_enum Dxmt9Rings.RenameRing.BufferBackingSelection as "BufferBackingSelection"
      export_struct Dxmt9Rings.RenameRing.RenameSlotMeta as "RenameSlotMeta" wide64
      export_struct Dxmt9Rings.RenameRing.RenameSlotChoice as "RenameSlotChoice"
        (selection : "BufferBackingSelection" = "BufferBackingSelection::Fresh",
         slotIndex : "std::uint32_t" = "0u")
      export_fn Dxmt9Rings.RenameRing.selectDiscardRenameSlotBounded
        as "selectDiscardRenameSlot"
        (slots : "std::span<const RenameSlotMeta>", activeIndex : "std::uint32_t",
         completedSeqId : "std::uint64_t") -> "RenameSlotChoice" wide64

      export_const Dxmt9Rings.RenameRing.kPackedDirectRingSubAlign as "kPackedDirectRingSubAlign" : "std::uint32_t"
      export_const Dxmt9Rings.RenameRing.kPackedDirectRingPageBytes as "kPackedDirectRingPageBytes" : "std::uint64_t"
      export_const Dxmt9Rings.RenameRing.kDirectRingMaxSlabs as "kDirectRingMaxSlabs" : "std::uint32_t"
      export_const Dxmt9Rings.RenameRing.kDirectRingGlobalVaBudgetBytes as "kDirectRingGlobalVaBudgetBytes" : "std::uint64_t"
      export_const Dxmt9Rings.RenameRing.kDirectRingMaxSize as "kDirectRingMaxSize" : "std::uint64_t"

      export_struct Dxmt9Rings.RenameRing.PackedDirectRingLayout as "PackedDirectRingLayout"
        (subStride : "std::uint32_t" = "0u") wide64
      export_fn Dxmt9Rings.RenameRing.computePackedDirectRingLayout
        as "computePackedDirectRingLayout"
        (descSize : "std::uint64_t", requestedSlabs : "std::uint32_t") -> "PackedDirectRingLayout" wide64
      export_fn Dxmt9Rings.RenameRing.preferredDirectRingSlabs
        as "preferredDirectRingSlabs"
        (size : "std::uint64_t") -> "std::uint32_t" wide64
      export_fn Dxmt9Rings.RenameRing.directRingPlanBytes
        as "directRingPlanBytes"
        (size : "std::uint64_t", count : "std::uint32_t") -> "std::uint64_t" wide64
      export_fn Dxmt9Rings.RenameRing.directRingBudgetSlabCapForBytes
        as "directRingBudgetSlabCapForBytes"
        (bytes32 : "std::uint64_t", bytes16 : "std::uint64_t", bytes8 : "std::uint64_t",
         usedBytes : "std::uint64_t", budgetBytes : "std::uint64_t") -> "std::uint32_t" wide64
      export_fn Dxmt9Rings.RenameRing.directRingBudgetSlabCapForSize
        as "directRingBudgetSlabCapForSize"
        (size : "std::uint64_t", usedBytes : "std::uint64_t",
         budgetBytes : "std::uint64_t") -> "std::uint32_t" wide64
      export_struct Dxmt9Rings.RenameRing.DirectRingPlan as "DirectRingPlan"
        (slabs : "std::uint32_t" = "0u") wide64
      export_fn Dxmt9Rings.RenameRing.planDirectRingWithBudgetExtracted
        as "planDirectRingWithBudget"
        (size : "std::uint64_t", usedBytes : "std::uint64_t",
         budgetBytes : "std::uint64_t" = "kDirectRingGlobalVaBudgetBytes") -> "DirectRingPlan" wide64

      export_const Dxmt9Rings.RenameRing.kManagedPartialPatchOverlayMaxBytes as "kManagedPartialPatchOverlayMaxBytes" : "std::uint64_t"
      export_const Dxmt9Rings.RenameRing.kManagedPartialPatchOverlayMaxEntries as "kManagedPartialPatchOverlayMaxEntries" : "std::uint32_t"
      export_const Dxmt9Rings.RenameRing.kRenameRingKeepMinSlots as "kRenameRingKeepMinSlots" : "std::uint32_t"
      export_const Dxmt9Rings.RenameRing.kRenameRingTrimTtlSeqs as "kRenameRingTrimTtlSeqs" : "std::uint64_t"
      export_fn Dxmt9Rings.RenameRing.computeRenameRingTrimCountBounded
        as "computeRenameRingTrimCount"
        (slots : "std::span<const RenameSlotMeta>", activeIndex : "std::uint32_t",
         directRingSlabCount : "std::uint32_t", completedSeqId : "std::uint64_t",
         minKeep : "std::uint32_t" = "kRenameRingKeepMinSlots",
         ttlSeqs : "std::uint64_t" = "kRenameRingTrimTtlSeqs") -> "std::uint32_t" wide64
      export_const Dxmt9Rings.RenameRing.kManagedPartialPatchMinBufferBytes as "kManagedPartialPatchMinBufferBytes" : "std::uint64_t"
      export_const Dxmt9Rings.RenameRing.kManagedPartialPatchMaxFractionDenom as "kManagedPartialPatchMaxFractionDenom" : "std::uint32_t"
      export_fn Dxmt9Rings.RenameRing.shouldUseManagedPartialGpuPatch
        as "shouldUseManagedPartialGpuPatch"
        (bufferSize : "std::uint64_t", lockSize : "std::uint64_t",
         activeBusy : "bool") -> "bool" wide64
      export_fn Dxmt9Rings.RenameRing.planManagedUmaLockActionCode
        as "planManagedUmaLockActionCode"
        (bufferSize : "std::uint64_t", lockSize : "std::uint64_t",
         readOnly : "bool", activeBusy : "bool",
         pendingPatchCount : "std::uint32_t", pendingPatchBytes : "std::uint64_t",
         lockOverlapsPending : "bool") -> "std::uint8_t" wide64
      export_fn Dxmt9Rings.RenameRing.canDeferManagedLockRingIngest
        as "canDeferManagedLockRingIngest"
        (allowDirectMapping : "bool", isManaged : "bool",
         notShared : "bool", noCpuStorage : "bool",
         isReadOnly : "bool", notDrawTimeUpload : "bool",
         bufferSize : "std::uint64_t", lockSize : "std::uint64_t") -> "bool" wide64
      export_fn Dxmt9Rings.RenameRing.shouldFlushOrderedManagedPatchBeforeSlot
        as "shouldFlushOrderedManagedPatchBeforeSlot"
        (patchAfterProducerSeq : "std::uint64_t", nextSlotSeq : "std::uint64_t") -> "bool" wide64

      export_fn Dxmt9Rings.CommandRing.deferredCbWaitTimeoutMs
        as "deferredCbWaitTimeoutMs"
        (hasDeferredChunk : "bool", hasOpenRenderPass : "bool") -> "std::uint32_t"
      export_fn Dxmt9Rings.CommandRing.classifyDeferredCbPostChunkActionCode
        as "classifyDeferredCbPostChunkActionCode"
        (passOpen : "bool", passesInOpenCb : "std::uint32_t",
         inPassQueriesInOpenCb : "std::uint32_t", hasNextWireChunkReady : "bool",
         hasInFlightGpuPresents : "bool") -> "std::uint8_t"
      export_fn Dxmt9Rings.CommandRing.stepSpinMissStreak
        as "stepSpinMissStreak"
        (streak : "std::uint32_t", hit : "bool") -> "std::uint32_t"
      export_fn Dxmt9Rings.CommandRing.sharedRingSpinWindowUs
        as "sharedRingSpinWindowUs"
        (streak : "std::uint32_t") -> "std::uint32_t"

      export_fn Dxmt9Query.canElideZeroWorkTailCb
        as "canElideZeroWorkTailCb"
        (isTail : "bool", hasPresent : "bool", stagedPresentPending : "bool",
         renderPassOpen : "bool", activeCbHasEncodedWork : "bool",
         hasPendingCommitBatch : "bool", hasDeferredResources : "bool",
         hasPendingInitializerUploads : "bool", hasInFlightOrphanBlit : "bool",
         hasPendingRingSpans : "bool") -> "bool"
      export_struct Dxmt9Query.ZeroWorkWaterlineStep as "ZeroWorkWaterlineStep" wide64
      export_fn Dxmt9Query.resolveZeroWorkWaterlineStep
        as "resolveZeroWorkWaterlineStep"
        (completedSeq : "std::uint64_t", depSeq : "std::uint64_t",
         targetSeq : "std::uint64_t", terminalFailed : "bool") -> "ZeroWorkWaterlineStep" wide64
    }

end Dxmt9Semantics.Codegen
