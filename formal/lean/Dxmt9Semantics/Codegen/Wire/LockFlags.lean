import Dxmt9Semantics
import Dxmt9Semantics.Codegen.Common
import Dxmt9Semantics.Codegen.CppExtract

open Dxmt9Semantics.StateFormat

namespace Dxmt9Semantics.Codegen

-- ============================================================================
-- Target 1: `src/d3d9/wire/generated/d3d9_lock_flags_tables.generated.hpp`
-- ============================================================================

private def lockIntentCpp : BufferLockIntent → String
  | .readOnly => "BufferLockIntent::ReadOnly"
  | .noOverwrite => "BufferLockIntent::NoOverwrite"
  | .discard => "BufferLockIntent::Discard"
  | .syncWrite => "BufferLockIntent::SyncWrite"

def emitLockFlagsHeader : String :=
  let entries : List String :=
    (List.range 16).map fun idx =>
      if h : idx < 16 then
        let m : Fin 16 := ⟨idx, h⟩
        let raw := lockBitsMask m
        let norm := normalizeD3d9LockFlags raw
        let clearMask := raw ^^^ norm
        let intent := lockIntentCpp (classifyD3d9BufferLock raw)
        let flush := d3d9BufferLockRequiresHazardFlush raw
        let core := lockFlagsToCore raw
        let cDis := (core &&& coreUsageDiscard) != 0
        let cNo := (core &&& coreUsageNoOverwrite) != 0
        let cRo := (core &&& coreUsageReadOnly) != 0
        s!"    \{{clearMask}u, {intent}, {boolCpp flush}, {boolCpp cDis}, {boolCpp cNo}, {boolCpp cRo}},"
      else ""
  let surfaceDiscardEntries : List String :=
    (List.range 64).map fun idx =>
      if h : idx < 64 then
        let pol := surfaceLockDiscardPolicyAt ⟨idx, h⟩
        s!"    \{{boolCpp pol.rejectInvalidCall}, {boolCpp pol.clearDiscard}},"
      else ""
  let bufferSanitizeEntries : List String :=
    (List.range 128).map fun idx =>
      if h : idx < 128 then
        let pol := bufferLockSanitizePolicyAt ⟨idx, h⟩
        s!"    {pol.clearMask}u,"
      else ""
  let lutBlock : String :=
    joinLines <|
      [ "inline constexpr std::array<LockFlagTableEntry, 16> kD3d9LockFlagTable = {{" ] ++
      entries ++
      [ "}};"
      , ""
      , "inline constexpr std::array<SurfaceLockDiscardPolicyEntry, 64> kD3d9SurfaceLockDiscardTable = {{" ] ++
      surfaceDiscardEntries ++
      [ "}};"
      , ""
      , "inline constexpr std::array<std::uint32_t, 128> kD3d9BufferLockSanitizeClearMaskTable = {{" ] ++
      bufferSanitizeEntries ++
      [ "}};" ]
  dxmt9_cpp_header%
    namespace "dxmt9::d3d9::generated"
    source "formal/lean/Dxmt9Semantics/StateFormatSemantics.lean (R-VERIF-20.4..20.7)"
    includes ("<array>")
    {
      export_enum Dxmt9Semantics.StateFormat.BufferLockIntent as "BufferLockIntent"
      verbatim "struct LockFlagTableEntry {\n  std::uint32_t clearMask;\n  BufferLockIntent intent;\n  bool requiresHazardFlush;\n  bool coreDiscard;\n  bool coreNoOverwrite;\n  bool coreReadOnly;\n};"
      verbatim "struct SurfaceLockDiscardPolicyEntry {\n  bool rejectInvalidCall;\n  bool clearDiscard;\n};"
      verbatim "// Maps raw D3DLOCK_* bitmask subset {READONLY(0x10), NOOVERWRITE(0x1000),\n// DISCARD(0x2000), DONOTWAIT(0x4000)} to a 4-bit Fin 16 table index."
      export_fn Dxmt9Semantics.StateFormat.d3d9LockFlagTableIndex
        as "d3d9LockFlagTableIndex" (rawFlags : "std::uint32_t") -> "std::uint32_t"
      verbatim "// Maps (hasDiscard, hasReadOnly, hasNoOverwrite, poolIsDefault, isDynamic,\n// isFullExtent) to a 6-bit Fin 64 table index (R-VERIF-20.5)."
      export_fn Dxmt9Semantics.StateFormat.d3d9SurfaceLockDiscardTableIndex
        as "d3d9SurfaceLockDiscardTableIndex"
        (hasDiscard : "bool", hasReadOnly : "bool", hasNoOverwrite : "bool",
         poolIsDefault : "bool", isDynamic : "bool", isFullExtent : "bool") -> "std::uint32_t"
      verbatim "// Maps (hasDiscard, hasReadOnly, hasNoOverwrite, hasDoNotWait, poolIsDefault,\n// isDynamic, allowDiscard) to a 7-bit Fin 128 table index (R-VERIF-20.6)."
      export_fn Dxmt9Semantics.StateFormat.d3d9BufferLockSanitizeTableIndex
        as "d3d9BufferLockSanitizeTableIndex"
        (hasDiscard : "bool", hasReadOnly : "bool", hasNoOverwrite : "bool",
         hasDoNotWait : "bool", poolIsDefault : "bool", isDynamic : "bool",
         allowDiscard : "bool") -> "std::uint32_t"
      verbatim "// Proved D3DPOOL_DEFAULT texture/volume lockability gate (R-VERIF-20.7)."
      export_fn Dxmt9Semantics.StateFormat.semD3d9DefaultPoolTextureLockAllowed
        as "defaultPoolTextureLockAllowed"
        (isExtended : "bool", poolIsDefault : "bool", isDynamic : "bool") -> "bool"
      raw_expr lutBlock

      heading "Stage 1-B1: SubresourceLockFsm & Tagged BufferBackingMode (SSOT)"
      export_enum Dxmt9Semantics.SubresourceLockFsm.SubresourceLockTag as "SubresourceLockTag"
      export_enum Dxmt9Semantics.SubresourceLockFsm.PeSubresourceKind as "PeSubresourceKind"
      export_enum Dxmt9Semantics.SubresourceLockFsm.PeSubresourceLockRoute as "PeSubresourceLockRoute"
      export_enum Dxmt9Semantics.SubresourceLockFsm.PeSubresourceFlushKind as "PeSubresourceFlushKind"
      export_enum Dxmt9Semantics.SubresourceLockFsm.PeSubresourceUnlockRoute as "PeSubresourceUnlockRoute"
      export_struct Dxmt9Semantics.SubresourceLockFsm.PeSubresourceLockPlan as "PeSubresourceLockPlan"
      export_struct Dxmt9Semantics.SubresourceLockFsm.PeSubresourceUnlockPlan as "PeSubresourceUnlockPlan"
      export_enum Dxmt9Semantics.SubresourceLockFsm.PeBufferLockMode as "PeBufferLockMode"
      export_enum Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLockAction as "PeDirectRingLockAction"
      export_struct Dxmt9Semantics.SubresourceLockFsm.PeDynamicMirrorLockPlan as "PeDynamicMirrorLockPlan"
      export_enum Dxmt9Semantics.SubresourceLockFsm.ProviderBufferLockMode as "ProviderBufferLockMode"
      export_enum Dxmt9Semantics.SubresourceLockFsm.ProviderBufferReadSource as "ProviderBufferReadSource"

      export_fn Dxmt9Semantics.SubresourceLockFsm.isSurfaceKind
        as "isPeSubresourceSurfaceKind"
        (kind : "PeSubresourceKind") -> "bool"
      export_fn Dxmt9Semantics.SubresourceLockFsm.isTextureOwnedKind
        as "isPeSubresourceTextureOwnedKind"
        (kind : "PeSubresourceKind") -> "bool"
      export_fn Dxmt9Semantics.SubresourceLockFsm.applyInitialManagedLockRule
        as "applyInitialManagedLockRule"
        (kind : "PeSubresourceKind", haveDesc : "bool", written : "bool",
         isFullExtent : "bool", pool : "std::uint32_t", flags : "std::uint32_t",
         writableInitialManagedLock : "bool") -> "std::uint32_t"
      export_fn Dxmt9Semantics.SubresourceLockFsm.planPeSubresourceLock
        as "planPeSubresourceLock"
        (kind : "PeSubresourceKind", curState : "SubresourceLockTag",
         hasUserMemory : "bool", hasWireObject : "bool", haveDesc : "bool",
         isRtOrDs : "bool", pool : "std::uint32_t", usage : "std::uint32_t",
         isFullExtent : "bool", sanitizedFlags : "std::uint32_t",
         sanitizeOk : "bool", defaultPoolAllowed : "bool",
         written : "bool", allowUmaFastPath : "bool",
         writableInitialManagedLock : "bool", hasPendingUmaUpload : "bool",
         umaUploadCompleted : "bool") -> "PeSubresourceLockPlan"
        default "PeSubresourceLockPlan{true, 0u, PeSubresourceLockRoute::Reject, PeSubresourceFlushKind::None, false}"
      export_fn Dxmt9Semantics.SubresourceLockFsm.planPeSubresourceUnlock
        as "planPeSubresourceUnlock"
        (kind : "PeSubresourceKind", curState : "SubresourceLockTag",
         hasUserMemory : "bool", isLevel0 : "bool", lockFlags : "std::uint32_t",
         pool : "std::uint32_t", useSurfaceHazardFlush : "bool") -> "PeSubresourceUnlockPlan"
        default "PeSubresourceUnlockPlan{PeSubresourceUnlockRoute::RejectInvalidCall, PeSubresourceFlushKind::None, false, false, SubresourceLockTag::Idle}"
      export_fn Dxmt9Semantics.SubresourceLockFsm.isWriteDirtySubresourceLock
        as "isWriteDirtySubresourceLock"
        (flags : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.SubresourceLockFsm.subresourceSliceForLevel
        as "subresourceSliceForLevel"
        (isCube : "bool", level : "std::uint32_t", levels : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.SubresourceLockFsm.subresourceMipForLevel
        as "subresourceMipForLevel"
        (isCube : "bool", level : "std::uint32_t", levels : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.SubresourceLockFsm.canUseDeferredSubresourceBacking
        as "canUseDeferredSubresourceBacking"
        (wow64 : "bool", isReadOnly : "bool", isFullRect : "bool",
         hasOwnerTex : "bool", palettized : "bool", sharedOpened : "bool",
         everAdmitted : "bool", isRtOrDs : "bool", levelLt64 : "bool",
         levelWritten : "bool", promoted : "bool", allocated : "bool",
         requiresShadow : "bool") -> "bool"
      export_fn Dxmt9Semantics.SubresourceLockFsm.planProviderBufferUnlockDrain
        as "planProviderBufferUnlockDrain"
        (mode : "ProviderBufferLockMode", lastLockSucceeded : "bool",
         lastLockReadOnly : "bool", pool : "std::uint32_t",
         usage : "std::uint32_t", lockFlags : "std::uint32_t",
         hasBackend : "bool") -> "bool"
      export_fn Dxmt9Semantics.SubresourceLockFsm.clampedRangeEnd
        as "clampedRangeEnd"
        (off : "std::uint32_t", size : "std::uint32_t", bufSize : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.SubresourceLockFsm.advancePeBufferValidEnd
        as "advancePeBufferValidEnd"
        (prevValidEnd : "std::uint32_t", off : "std::uint32_t", size : "std::uint32_t",
         bufSize : "std::uint32_t", isDiscard : "bool") -> "std::uint32_t"
      export_const Dxmt9Semantics.SubresourceLockFsm.kPeDirectRingWarmupWrites
        as "kPeDirectRingWarmupWrites" : "std::uint32_t"
      export_fn Dxmt9Semantics.SubresourceLockFsm.shouldProbePeDirectRing
        as "shouldProbePeDirectRing"
        (alreadyProbed : "bool", sanitizedLockFlags : "std::uint32_t",
         priorWritableLocks : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.SubresourceLockFsm.planPeDirectRingLock
        as "planPeDirectRingLock"
        (pool : "std::uint32_t", usage : "std::uint32_t", sizeOk : "bool",
         ringEnabled : "bool", ringActive : "bool",
         sanitizedLockFlags : "std::uint32_t") -> "PeDirectRingLockAction"
      export_fn Dxmt9Semantics.SubresourceLockFsm.directRingOutgoingSlabStampSeq
        as "directRingOutgoingSlabStampSeq"
        (prevLastUse : "std::uint64_t", curProducerSeq : "std::uint64_t",
         referencedInOpenChunk : "bool", lastCommitUsedSharedRing : "bool") -> "std::uint64_t" wide64

      verbatim "// Pilot 2: Pure PeDirectRingSlabLease FSM types & step (R-VERIF-22.5..22.7, 22.10)."
      export_struct Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseState
        as "PeDirectRingLeaseState"
        (activeSlabSwitchSeq : "std::uint64_t" = "0ull")
      export_enum Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseEventTag
        as "PeDirectRingLeaseEventTag"
      export_struct Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseEvent
        as "PeDirectRingLeaseEvent"
        (prevSlotSeq : "std::uint64_t" = "0ull",
         producerSeq : "std::uint64_t" = "0ull",
         switchChunkSeq : "std::uint64_t" = "0ull")
      export_enum Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseEffectTag
        as "PeDirectRingLeaseEffectTag"
      export_struct Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseEffect
        as "PeDirectRingLeaseEffect"
        (stampSeq : "std::uint64_t" = "0ull")
      export_struct Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseStepResult
        as "PeDirectRingLeaseStepResult"
      export_fn Dxmt9Semantics.SubresourceLockFsm.stepPeDirectRingLease
        as "stepPeDirectRingLease"
        (st : "const PeDirectRingLeaseState&",
         ev : "const PeDirectRingLeaseEvent&") -> "PeDirectRingLeaseStepResult" wide64
        default "PeDirectRingLeaseStepResult{st, PeDirectRingLeaseEffect{PeDirectRingLeaseEffectTag::RejectInvalidEvent, 0u, 0ull}}"

      export_fn Dxmt9Semantics.SubresourceLockFsm.planPeDynamicMirrorLock
        as "planPeDynamicMirrorLock"
        (alreadyMirrored : "bool", pool : "std::uint32_t", usage : "std::uint32_t",
         sizeOk : "bool", sharedUploadReady : "bool",
         sanitizedLockFlags : "std::uint32_t") -> "PeDynamicMirrorLockPlan"
      export_fn Dxmt9Semantics.SubresourceLockFsm.peStagedUploadFlushRequired
        as "peStagedUploadFlushRequired"
        (stagedRangeCount : "std::uint32_t", needConsumerAdvance : "bool",
         chunkHasInStreamUploadCommit : "bool") -> "bool"
      export_fn Dxmt9Semantics.SubresourceLockFsm.peStagedUploadAllocBytes
        as "peStagedUploadAllocBytes"
        (size : "std::uint32_t", ringCapacity : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.SubresourceLockFsm.peUploadSliceInBounds
        as "peUploadSliceInBounds"
        (srcOffset : "std::uint32_t", size : "std::uint32_t",
         boundCapacity : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.SubresourceLockFsm.planProviderBufferReadSource
        as "planProviderBufferReadSource"
        (mode : "ProviderBufferLockMode", pool : "std::uint32_t",
         usage : "std::uint32_t", coreLocked : "bool",
         hasCpuStorage : "bool") -> "ProviderBufferReadSource"
        default "ProviderBufferReadSource::CoreStorageOrTempLock"
    }

end Dxmt9Semantics.Codegen
