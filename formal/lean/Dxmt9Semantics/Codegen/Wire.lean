import Dxmt9Semantics
import Dxmt9Wire.ChunkValidateV2
import Dxmt9Rings.CommandRing
import Dxmt9Rings.UploadRing
import Dxmt9Rings.UmaConstRing
import Dxmt9Rings.RenameRing
import Dxmt9Query.ReplayReceipt
import Dxmt9Semantics.Codegen.Common
import Dxmt9Semantics.Codegen.CppExtract

open Dxmt9Semantics.Coord
open Dxmt9Semantics.Shader
open Dxmt9Semantics.StateFormat
open Dxmt9Semantics.Vertex
open Dxmt9Semantics.Sampler
open Dxmt9Semantics.ResourceCopy
open Dxmt9Semantics.D3dbc
open Dxmt9Semantics.Ffp
open Dxmt9Semantics.Opt
open Dxmt9Semantics.StateBlock
open Dxmt9Semantics.FvfTopology
open Dxmt9Semantics.AirCacheFp16
open Dxmt9Semantics.FfpLighting
open Dxmt9Semantics.DepthStencil
open Dxmt9Semantics.FormatLayout
open Dxmt9Semantics.FormatCaps
open Dxmt9Semantics.ShaderControlFlow
open Dxmt9Semantics.FfpSkinningPoint
open Dxmt9Semantics.RectBlitClear
open Dxmt9Semantics.PresentParams
open Dxmt9Semantics.TransformMatrix
open Dxmt9Semantics.ShaderAluParity
open Dxmt9Semantics.ResourceCreate
open Dxmt9Semantics.BlendMrtPso
open Dxmt9Semantics.DrawIndexedBounds
open Dxmt9Semantics.QueryApi
open Dxmt9Semantics.D3dbcTexSample
open Dxmt9Semantics.TexturePolicyPresent
open Dxmt9Semantics.WsiLifecycle
open Dxmt9Semantics.ConfigPrecedence
open Dxmt9Semantics.PsoCacheNonInterference
open Dxmt9Semantics.ComOwnershipVram
open Dxmt9Semantics.FlatOpcodeCodec
open Dxmt9Semantics.CrossPathRefinement
open Dxmt9Semantics.TracingHresult
open Dxmt9Semantics.TbdrPassKernel
open Dxmt9Semantics.SubresourceLockFsm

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
  joinLines <|
    banner "formal/lean/Dxmt9Semantics/StateFormatSemantics.lean (R-VERIF-20.4..20.7)" ++
    [ ""
    , "#include <array>"
    , "#include <cstdint>"
    , ""
    , "namespace dxmt9::d3d9::generated {"
    , ""
    , "enum class BufferLockIntent : std::uint8_t {"
    , "  ReadOnly = 0u,"
    , "  NoOverwrite = 1u,"
    , "  Discard = 2u,"
    , "  SyncWrite = 3u,"
    , "};"
    , ""
    , "struct LockFlagTableEntry {"
    , "  std::uint32_t clearMask;"
    , "  BufferLockIntent intent;"
    , "  bool requiresHazardFlush;"
    , "  bool coreDiscard;"
    , "  bool coreNoOverwrite;"
    , "  bool coreReadOnly;"
    , "};"
    , ""
    , "struct SurfaceLockDiscardPolicyEntry {"
    , "  bool rejectInvalidCall;"
    , "  bool clearDiscard;"
    , "};"
    , ""
    , "// Maps raw D3DLOCK_* bitmask subset {READONLY(0x10), NOOVERWRITE(0x1000),"
    , "// DISCARD(0x2000), DONOTWAIT(0x4000)} to a 4-bit Fin 16 table index."
    , dxmt9_cpp_fn% Dxmt9Semantics.StateFormat.d3d9LockFlagTableIndex
        as "d3d9LockFlagTableIndex" (rawFlags : "std::uint32_t") -> "std::uint32_t"
    , ""
    , "// Maps (hasDiscard, hasReadOnly, hasNoOverwrite, poolIsDefault, isDynamic,"
    , "// isFullExtent) to a 6-bit Fin 64 table index (R-VERIF-20.5)."
    , dxmt9_cpp_fn% Dxmt9Semantics.StateFormat.d3d9SurfaceLockDiscardTableIndex
        as "d3d9SurfaceLockDiscardTableIndex"
        (hasDiscard : "bool", hasReadOnly : "bool", hasNoOverwrite : "bool",
         poolIsDefault : "bool", isDynamic : "bool", isFullExtent : "bool") -> "std::uint32_t"
    , ""
    , "// Maps (hasDiscard, hasReadOnly, hasNoOverwrite, hasDoNotWait, poolIsDefault,"
    , "// isDynamic, allowDiscard) to a 7-bit Fin 128 table index (R-VERIF-20.6)."
    , dxmt9_cpp_fn% Dxmt9Semantics.StateFormat.d3d9BufferLockSanitizeTableIndex
        as "d3d9BufferLockSanitizeTableIndex"
        (hasDiscard : "bool", hasReadOnly : "bool", hasNoOverwrite : "bool",
         hasDoNotWait : "bool", poolIsDefault : "bool", isDynamic : "bool",
         allowDiscard : "bool") -> "std::uint32_t"
    , ""
    , "// Proved D3DPOOL_DEFAULT texture/volume lockability gate (R-VERIF-20.7)."
    , dxmt9_cpp_fn% Dxmt9Semantics.StateFormat.semD3d9DefaultPoolTextureLockAllowed
        as "defaultPoolTextureLockAllowed"
        (isExtended : "bool", poolIsDefault : "bool", isDynamic : "bool") -> "bool"
    , ""
    , "inline constexpr std::array<LockFlagTableEntry, 16> kD3d9LockFlagTable = {{"
    ] ++ entries ++
    [ "}};"
    , ""
    , "inline constexpr std::array<SurfaceLockDiscardPolicyEntry, 64> kD3d9SurfaceLockDiscardTable = {{"
    ] ++ surfaceDiscardEntries ++
    [ "}};"
    , ""
    , "inline constexpr std::array<std::uint32_t, 128> kD3d9BufferLockSanitizeClearMaskTable = {{"
    ] ++ bufferSanitizeEntries ++
    [ "}};"
    , ""
    , "// ============================================================================"
    , "// Stage 1-B1: SubresourceLockFsm & Tagged BufferBackingMode (SSOT)"
    , "// ============================================================================"
    , ""
    , "enum class SubresourceLockTag : std::uint8_t {"
    , "  Idle = 0u,"
    , "  BridgeLocked = 1u,"
    , "  UmaLocked = 2u,"
    , "  UserMemoryLocked = 3u,"
    , "  DcActive = 4u,"
    , "};"
    , ""
    , "enum class PeSubresourceKind : std::uint8_t {"
    , "  Texture2D = 0u,"
    , "  CubeFace = 1u,"
    , "  Texture2DSurface = 2u,"
    , "  CubeSurface = 3u,"
    , "  StandaloneSurface = 4u,"
    , "};"
    , ""
    , "enum class PeSubresourceLockRoute : std::uint8_t {"
    , "  Reject = 0u,"
    , "  UserMemory = 1u,"
    , "  TryUmaFastPath = 2u,"
    , "  Bridge = 3u,"
    , "};"
    , ""
    , "enum class PeSubresourceFlushKind : std::uint8_t {"
    , "  None = 0u,"
    , "  FullRecorderFlush = 1u,"
    , "  TextureHazardFlush = 2u,"
    , "  SurfaceHazardFlush = 3u,"
    , "};"
    , ""
    , "enum class PeSubresourceUnlockRoute : std::uint8_t {"
    , "  RejectInvalidCall = 0u,"
    , "  NoopOk = 1u,"
    , "  UserMemory = 2u,"
    , "  UmaCommit = 3u,"
    , "  Bridge = 4u,"
    , "};"
    , ""
    , "struct PeSubresourceLockPlan {"
    , "  bool rejectInvalidCall = false;"
    , "  std::uint32_t effectiveFlags = 0u;"
    , "  PeSubresourceLockRoute route = PeSubresourceLockRoute::Reject;"
    , "  PeSubresourceFlushKind bridgeFlush = PeSubresourceFlushKind::None;"
    , "  bool clearPendingUmaSync = false;"
    , "};"
    , ""
    , "struct PeSubresourceUnlockPlan {"
    , "  PeSubresourceUnlockRoute route = PeSubresourceUnlockRoute::RejectInvalidCall;"
    , "  PeSubresourceFlushKind bridgeFlush = PeSubresourceFlushKind::None;"
    , "  bool markAutogenDirty = false;"
    , "  bool acceptRedundantBridgeInvalidCallAsOk = false;"
    , "  SubresourceLockTag nextStateOnFailure = SubresourceLockTag::Idle;"
    , "};"
    , ""
    , "enum class PeBufferLockMode : std::uint8_t {"
    , "  None = 0u,"
    , "  ReadonlyCache = 1u,"
    , "  DirectRing = 2u,"
    , "  StagedDynamic = 3u,"
    , "  SyncBackend = 4u,"
    , "  DynamicMirror = 5u,"
    , "};"
    , ""
    , "enum class PeDirectRingLockAction : std::uint8_t {"
    , "  None = 0u,"
    , "  ReadActiveSlab = 1u,"
    , "  WriteActiveSlabNoOverwrite = 2u,"
    , "  RotateRetiredSlabDiscard = 3u,"
    , "  RotateRetiredSlabSyncWrite = 4u,"
    , "};"
    , ""
    , "struct PeDynamicMirrorLockPlan {"
    , "  bool useMirror = false;"
    , "  bool writable = false;"
    , "  bool uploadOnUnlock = false;"
    , "  bool fullRenameOnUnlock = false;"
    , "  bool restrictMappedToLockRange = false;"
    , "};"
    , ""
    , "enum class ProviderBufferLockMode : std::uint8_t {"
    , "  None = 0u,"
    , "  DrawTimeUpload = 1u,"
    , "  DirectUmaManaged = 2u,"
    , "  ManagedPartialPatch = 3u,"
    , "  CoreBacked = 4u,"
    , "};"
    , ""
    , "enum class ProviderBufferReadSource : std::uint8_t {"
    , "  DrawTimeUpload = 0u,"
    , "  ManagedPartialPatch = 1u,"
    , "  DirectUmaManaged = 2u,"
    , "  ManagedGpuReadback = 3u,"
    , "  DynamicSeedAndStorage = 4u,"
    , "  CoreStorageOrTempLock = 5u,"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.SubresourceLockFsm.isSurfaceKind
        as "isPeSubresourceSurfaceKind"
        (kind : "PeSubresourceKind") -> "bool"
        ctors (Dxmt9Semantics.SubresourceLockFsm.PeSubresourceKind.texture2D => "PeSubresourceKind::Texture2D",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceKind.cubeFace => "PeSubresourceKind::CubeFace",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceKind.texture2DSurface => "PeSubresourceKind::Texture2DSurface",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceKind.cubeSurface => "PeSubresourceKind::CubeSurface",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceKind.standaloneSurface => "PeSubresourceKind::StandaloneSurface")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.SubresourceLockFsm.isTextureOwnedKind
        as "isPeSubresourceTextureOwnedKind"
        (kind : "PeSubresourceKind") -> "bool"
        ctors (Dxmt9Semantics.SubresourceLockFsm.PeSubresourceKind.texture2D => "PeSubresourceKind::Texture2D",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceKind.cubeFace => "PeSubresourceKind::CubeFace",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceKind.texture2DSurface => "PeSubresourceKind::Texture2DSurface",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceKind.cubeSurface => "PeSubresourceKind::CubeSurface",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceKind.standaloneSurface => "PeSubresourceKind::StandaloneSurface")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.SubresourceLockFsm.applyInitialManagedLockRule
        as "applyInitialManagedLockRule"
        (kind : "PeSubresourceKind", haveDesc : "bool", written : "bool",
         isFullExtent : "bool", pool : "std::uint32_t", flags : "std::uint32_t",
         writableInitialManagedLock : "bool") -> "std::uint32_t"
        ctors (Dxmt9Semantics.SubresourceLockFsm.PeSubresourceKind.texture2D => "PeSubresourceKind::Texture2D",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceKind.cubeFace => "PeSubresourceKind::CubeFace",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceKind.texture2DSurface => "PeSubresourceKind::Texture2DSurface",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceKind.cubeSurface => "PeSubresourceKind::CubeSurface",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceKind.standaloneSurface => "PeSubresourceKind::StandaloneSurface")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.SubresourceLockFsm.planPeSubresourceLock
        as "planPeSubresourceLock"
        (kind : "PeSubresourceKind", curState : "SubresourceLockTag",
         hasUserMemory : "bool", hasWireObject : "bool", haveDesc : "bool",
         isRtOrDs : "bool", pool : "std::uint32_t", usage : "std::uint32_t",
         isFullExtent : "bool", sanitizedFlags : "std::uint32_t",
         sanitizeOk : "bool", defaultPoolAllowed : "bool",
         written : "bool", allowUmaFastPath : "bool",
         writableInitialManagedLock : "bool", hasPendingUmaUpload : "bool",
         umaUploadCompleted : "bool") -> "PeSubresourceLockPlan"
        using (Dxmt9Semantics.SubresourceLockFsm.isSurfaceKind => "isPeSubresourceSurfaceKind",
               Dxmt9Semantics.SubresourceLockFsm.isTextureOwnedKind => "isPeSubresourceTextureOwnedKind",
               Dxmt9Semantics.SubresourceLockFsm.applyInitialManagedLockRule => "applyInitialManagedLockRule")
        ctors (Dxmt9Semantics.SubresourceLockFsm.SubresourceLockTag.idle => "SubresourceLockTag::Idle",
               Dxmt9Semantics.SubresourceLockFsm.SubresourceLockTag.bridgeLocked => "SubresourceLockTag::BridgeLocked",
               Dxmt9Semantics.SubresourceLockFsm.SubresourceLockTag.umaLocked => "SubresourceLockTag::UmaLocked",
               Dxmt9Semantics.SubresourceLockFsm.SubresourceLockTag.userMemoryLocked => "SubresourceLockTag::UserMemoryLocked",
               Dxmt9Semantics.SubresourceLockFsm.SubresourceLockTag.dcActive => "SubresourceLockTag::DcActive",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceKind.texture2D => "PeSubresourceKind::Texture2D",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceKind.cubeFace => "PeSubresourceKind::CubeFace",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceKind.texture2DSurface => "PeSubresourceKind::Texture2DSurface",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceKind.cubeSurface => "PeSubresourceKind::CubeSurface",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceKind.standaloneSurface => "PeSubresourceKind::StandaloneSurface",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceLockRoute.reject => "PeSubresourceLockRoute::Reject",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceLockRoute.userMemory => "PeSubresourceLockRoute::UserMemory",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceLockRoute.tryUmaFastPath => "PeSubresourceLockRoute::TryUmaFastPath",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceLockRoute.bridge => "PeSubresourceLockRoute::Bridge",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceFlushKind.none => "PeSubresourceFlushKind::None",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceFlushKind.fullRecorderFlush => "PeSubresourceFlushKind::FullRecorderFlush",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceFlushKind.textureHazardFlush => "PeSubresourceFlushKind::TextureHazardFlush",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceFlushKind.surfaceHazardFlush => "PeSubresourceFlushKind::SurfaceHazardFlush")
        structs (Dxmt9Semantics.SubresourceLockFsm.PeSubresourceLockPlan.mk => "PeSubresourceLockPlan"
                   ["bool", "std::uint32_t", "PeSubresourceLockRoute", "PeSubresourceFlushKind", "bool"])
        default "PeSubresourceLockPlan{}"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.SubresourceLockFsm.planPeSubresourceUnlock
        as "planPeSubresourceUnlock"
        (kind : "PeSubresourceKind", curState : "SubresourceLockTag",
         hasUserMemory : "bool", isLevel0 : "bool", lockFlags : "std::uint32_t",
         pool : "std::uint32_t", useSurfaceHazardFlush : "bool") -> "PeSubresourceUnlockPlan"
        using (Dxmt9Semantics.SubresourceLockFsm.isTextureOwnedKind => "isPeSubresourceTextureOwnedKind")
        ctors (Dxmt9Semantics.SubresourceLockFsm.SubresourceLockTag.idle => "SubresourceLockTag::Idle",
               Dxmt9Semantics.SubresourceLockFsm.SubresourceLockTag.bridgeLocked => "SubresourceLockTag::BridgeLocked",
               Dxmt9Semantics.SubresourceLockFsm.SubresourceLockTag.umaLocked => "SubresourceLockTag::UmaLocked",
               Dxmt9Semantics.SubresourceLockFsm.SubresourceLockTag.userMemoryLocked => "SubresourceLockTag::UserMemoryLocked",
               Dxmt9Semantics.SubresourceLockFsm.SubresourceLockTag.dcActive => "SubresourceLockTag::DcActive",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceKind.texture2D => "PeSubresourceKind::Texture2D",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceKind.cubeFace => "PeSubresourceKind::CubeFace",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceKind.texture2DSurface => "PeSubresourceKind::Texture2DSurface",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceKind.cubeSurface => "PeSubresourceKind::CubeSurface",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceKind.standaloneSurface => "PeSubresourceKind::StandaloneSurface",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceUnlockRoute.rejectInvalidCall => "PeSubresourceUnlockRoute::RejectInvalidCall",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceUnlockRoute.noopOk => "PeSubresourceUnlockRoute::NoopOk",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceUnlockRoute.userMemory => "PeSubresourceUnlockRoute::UserMemory",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceUnlockRoute.umaCommit => "PeSubresourceUnlockRoute::UmaCommit",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceUnlockRoute.bridge => "PeSubresourceUnlockRoute::Bridge",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceFlushKind.none => "PeSubresourceFlushKind::None",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceFlushKind.fullRecorderFlush => "PeSubresourceFlushKind::FullRecorderFlush",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceFlushKind.textureHazardFlush => "PeSubresourceFlushKind::TextureHazardFlush",
               Dxmt9Semantics.SubresourceLockFsm.PeSubresourceFlushKind.surfaceHazardFlush => "PeSubresourceFlushKind::SurfaceHazardFlush")
        structs (Dxmt9Semantics.SubresourceLockFsm.PeSubresourceUnlockPlan.mk => "PeSubresourceUnlockPlan"
                   ["PeSubresourceUnlockRoute", "PeSubresourceFlushKind", "bool", "bool", "SubresourceLockTag"])
        default "PeSubresourceUnlockPlan{}"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.SubresourceLockFsm.isWriteDirtySubresourceLock
        as "isWriteDirtySubresourceLock"
        (flags : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.SubresourceLockFsm.subresourceSliceForLevel
        as "subresourceSliceForLevel"
        (isCube : "bool", level : "std::uint32_t", levels : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.SubresourceLockFsm.subresourceMipForLevel
        as "subresourceMipForLevel"
        (isCube : "bool", level : "std::uint32_t", levels : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.SubresourceLockFsm.canUseDeferredSubresourceBacking
        as "canUseDeferredSubresourceBacking"
        (wow64 : "bool", isReadOnly : "bool", isFullRect : "bool",
         hasOwnerTex : "bool", palettized : "bool", sharedOpened : "bool",
         everAdmitted : "bool", isRtOrDs : "bool", levelLt64 : "bool",
         levelWritten : "bool", promoted : "bool", allocated : "bool",
         requiresShadow : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.SubresourceLockFsm.planProviderBufferUnlockDrain
        as "planProviderBufferUnlockDrain"
        (mode : "ProviderBufferLockMode", lastLockSucceeded : "bool",
         lastLockReadOnly : "bool", pool : "std::uint32_t",
         usage : "std::uint32_t", lockFlags : "std::uint32_t",
         hasBackend : "bool") -> "bool"
        ctors (Dxmt9Semantics.SubresourceLockFsm.ProviderBufferLockMode.none => "ProviderBufferLockMode::None",
               Dxmt9Semantics.SubresourceLockFsm.ProviderBufferLockMode.drawTimeUpload => "ProviderBufferLockMode::DrawTimeUpload",
               Dxmt9Semantics.SubresourceLockFsm.ProviderBufferLockMode.directUmaManaged => "ProviderBufferLockMode::DirectUmaManaged",
               Dxmt9Semantics.SubresourceLockFsm.ProviderBufferLockMode.managedPartialPatch => "ProviderBufferLockMode::ManagedPartialPatch",
               Dxmt9Semantics.SubresourceLockFsm.ProviderBufferLockMode.coreBacked => "ProviderBufferLockMode::CoreBacked")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.SubresourceLockFsm.clampedRangeEnd
        as "clampedRangeEnd"
        (off : "std::uint32_t", size : "std::uint32_t", bufSize : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.SubresourceLockFsm.advancePeBufferValidEnd
        as "advancePeBufferValidEnd"
        (prevValidEnd : "std::uint32_t", off : "std::uint32_t", size : "std::uint32_t",
         bufSize : "std::uint32_t", isDiscard : "bool") -> "std::uint32_t"
        using (Dxmt9Semantics.SubresourceLockFsm.clampedRangeEnd => "clampedRangeEnd")
    , ""
    , s!"inline constexpr std::uint32_t kPeDirectRingWarmupWrites = {Dxmt9Semantics.SubresourceLockFsm.kPeDirectRingWarmupWrites}u;"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.SubresourceLockFsm.shouldProbePeDirectRing
        as "shouldProbePeDirectRing"
        (alreadyProbed : "bool", sanitizedLockFlags : "std::uint32_t",
         priorWritableLocks : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.SubresourceLockFsm.planPeDirectRingLock
        as "planPeDirectRingLock"
        (pool : "std::uint32_t", usage : "std::uint32_t", sizeOk : "bool",
         ringEnabled : "bool", ringActive : "bool",
         sanitizedLockFlags : "std::uint32_t") -> "PeDirectRingLockAction"
        ctors (Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLockAction.none => "PeDirectRingLockAction::None",
               Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLockAction.readActiveSlab => "PeDirectRingLockAction::ReadActiveSlab",
               Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLockAction.writeActiveSlabNoOverwrite => "PeDirectRingLockAction::WriteActiveSlabNoOverwrite",
               Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLockAction.rotateRetiredSlabDiscard => "PeDirectRingLockAction::RotateRetiredSlabDiscard",
               Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLockAction.rotateRetiredSlabSyncWrite => "PeDirectRingLockAction::RotateRetiredSlabSyncWrite")
        default "PeDirectRingLockAction::None"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.SubresourceLockFsm.directRingOutgoingSlabStampSeq
        as "directRingOutgoingSlabStampSeq"
        (prevLastUse : "std::uint64_t", curProducerSeq : "std::uint64_t",
         referencedInOpenChunk : "bool", lastCommitUsedSharedRing : "bool") -> "std::uint64_t"
        wide64
    , ""
    , "// Pilot 2: Pure PeDirectRingSlabLease FSM types & step (R-VERIF-22.5..22.7)."
    , dxmt9_cpp_struct% Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseState
        as "PeDirectRingLeaseState"
        (priorWritableLocks : "std::uint32_t" = "0u",
         slabCount : "std::uint32_t" = "0u",
         slabSize : "std::uint32_t" = "0u",
         activeSlab : "std::uint32_t" = "0u",
         activeSlabSwitchSeq : "std::uint64_t" = "0ull")
    , ""
    , dxmt9_cpp_enum% Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseEventTag
        as "PeDirectRingLeaseEventTag"
    , ""
    , dxmt9_cpp_struct% Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseEvent
        as "PeDirectRingLeaseEvent"
        (tag : "PeDirectRingLeaseEventTag" = "PeDirectRingLeaseEventTag::MarkProbed",
         slabCount : "std::uint32_t" = "0u",
         slabSize : "std::uint32_t" = "0u",
         requestedActiveSlab : "std::uint32_t" = "0u",
         minSize : "std::uint32_t" = "0u",
         prevSlotSeq : "std::uint64_t" = "0ull",
         producerSeq : "std::uint64_t" = "0ull",
         newSlab : "std::uint32_t" = "0u",
         switchChunkSeq : "std::uint64_t" = "0ull")
    , ""
    , dxmt9_cpp_enum% Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseEffectTag
        as "PeDirectRingLeaseEffectTag"
    , ""
    , dxmt9_cpp_struct% Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseEffect
        as "PeDirectRingLeaseEffect"
        (tag : "PeDirectRingLeaseEffectTag" = "PeDirectRingLeaseEffectTag::None",
         slabIndex : "std::uint32_t" = "0u",
         stampSeq : "std::uint64_t" = "0ull")
    , ""
    , dxmt9_cpp_struct% Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseStepResult
        as "PeDirectRingLeaseStepResult"
        types (Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseState => "PeDirectRingLeaseState",
               Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseEffect => "PeDirectRingLeaseEffect")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.SubresourceLockFsm.stepPeDirectRingLease
        as "stepPeDirectRingLease"
        (st : "const PeDirectRingLeaseState&",
         ev : "const PeDirectRingLeaseEvent&") -> "PeDirectRingLeaseStepResult"
        auto_enums (Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseEventTag => "PeDirectRingLeaseEventTag",
                    Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseEffectTag => "PeDirectRingLeaseEffectTag")
        auto_structs (Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseState => "PeDirectRingLeaseState"
                        ["bool", "bool", "bool", "std::uint32_t", "std::uint32_t", "std::uint32_t", "std::uint32_t", "std::uint64_t"],
                      Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseEffect => "PeDirectRingLeaseEffect"
                        ["", "std::uint32_t", "std::uint64_t"],
                      Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseStepResult => "PeDirectRingLeaseStepResult")
        using (Dxmt9Semantics.SubresourceLockFsm.directRingOutgoingSlabStampSeq => "directRingOutgoingSlabStampSeq")
        wide64
        default "PeDirectRingLeaseStepResult{}"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.SubresourceLockFsm.planPeDynamicMirrorLock
        as "planPeDynamicMirrorLock"
        (alreadyMirrored : "bool", pool : "std::uint32_t", usage : "std::uint32_t",
         sizeOk : "bool", sharedUploadReady : "bool",
         sanitizedLockFlags : "std::uint32_t") -> "PeDynamicMirrorLockPlan"
        structs (Dxmt9Semantics.SubresourceLockFsm.PeDynamicMirrorLockPlan.mk => "PeDynamicMirrorLockPlan"
                   ["bool", "bool", "bool", "bool", "bool"])
        default "PeDynamicMirrorLockPlan{}"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.SubresourceLockFsm.peStagedUploadFlushRequired
        as "peStagedUploadFlushRequired"
        (stagedRangeCount : "std::uint32_t", needConsumerAdvance : "bool",
         chunkHasInStreamUploadCommit : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.SubresourceLockFsm.peStagedUploadAllocBytes
        as "peStagedUploadAllocBytes"
        (size : "std::uint32_t", ringCapacity : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.SubresourceLockFsm.peUploadSliceInBounds
        as "peUploadSliceInBounds"
        (srcOffset : "std::uint32_t", size : "std::uint32_t",
         boundCapacity : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.SubresourceLockFsm.planProviderBufferReadSource
        as "planProviderBufferReadSource"
        (mode : "ProviderBufferLockMode", pool : "std::uint32_t",
         usage : "std::uint32_t", coreLocked : "bool",
         hasCpuStorage : "bool") -> "ProviderBufferReadSource"
        ctors (Dxmt9Semantics.SubresourceLockFsm.ProviderBufferLockMode.none => "ProviderBufferLockMode::None",
               Dxmt9Semantics.SubresourceLockFsm.ProviderBufferLockMode.drawTimeUpload => "ProviderBufferLockMode::DrawTimeUpload",
               Dxmt9Semantics.SubresourceLockFsm.ProviderBufferLockMode.directUmaManaged => "ProviderBufferLockMode::DirectUmaManaged",
               Dxmt9Semantics.SubresourceLockFsm.ProviderBufferLockMode.managedPartialPatch => "ProviderBufferLockMode::ManagedPartialPatch",
               Dxmt9Semantics.SubresourceLockFsm.ProviderBufferLockMode.coreBacked => "ProviderBufferLockMode::CoreBacked",
               Dxmt9Semantics.SubresourceLockFsm.ProviderBufferReadSource.drawTimeUpload => "ProviderBufferReadSource::DrawTimeUpload",
               Dxmt9Semantics.SubresourceLockFsm.ProviderBufferReadSource.managedPartialPatch => "ProviderBufferReadSource::ManagedPartialPatch",
               Dxmt9Semantics.SubresourceLockFsm.ProviderBufferReadSource.directUmaManaged => "ProviderBufferReadSource::DirectUmaManaged",
               Dxmt9Semantics.SubresourceLockFsm.ProviderBufferReadSource.managedGpuReadback => "ProviderBufferReadSource::ManagedGpuReadback",
               Dxmt9Semantics.SubresourceLockFsm.ProviderBufferReadSource.dynamicSeedAndStorage => "ProviderBufferReadSource::DynamicSeedAndStorage",
               Dxmt9Semantics.SubresourceLockFsm.ProviderBufferReadSource.coreStorageOrTempLock => "ProviderBufferReadSource::CoreStorageOrTempLock")
        default "ProviderBufferReadSource::CoreStorageOrTempLock"
    , ""
    , "}  // namespace dxmt9::d3d9::generated"
    ]


-- ============================================================================
-- Target 4: `src/d3d9/wire/generated/d3d9_resource_copy_tables.generated.hpp`
-- ============================================================================

def emitResourceCopyHeader : String :=
  let ops : List CopyOp := [.updateTexture, .updateSurface, .stretchRect, .getRenderTargetData]
  let pools : List D3dPool := [.default, .managed, .systemMem, .scratch]
  let opBlocks : List String :=
    ops.map fun op =>
      let srcRows : List String :=
        pools.map fun sp =>
          let cols := pools.map fun dp => boolCpp (copyOpPoolsValid op sp dp)
          s!"        \{\{{String.intercalate ", " cols}}},"
      String.intercalate "\n" (["    {{"] ++ srcRows ++ ["    }},"])
  joinLines <|
    banner "formal/lean/Dxmt9Semantics/ResourceCopySemantics.lean (R-VERIF-25)" ++
    [ ""
    , "#include <algorithm>"
    , "#include <array>"
    , "#include <cstdint>"
    , "#include <optional>"
    , ""
    , "namespace dxmt9::d3d9::generated {"
    , ""
    , "enum class CopyOpKind : std::uint8_t {"
    , "  UpdateTexture = 0u,"
    , "  UpdateSurface = 1u,"
    , "  StretchRect = 2u,"
    , "  GetRenderTargetData = 3u,"
    , "};"
    , ""
    , "// Exhaustive 4x4x4 [CopyOpKind][srcPool][dstPool] compatibility matrix"
    , "// proved in ResourceCopySemantics.lean (pool ordinals: 0=DEFAULT, 1=MANAGED,"
    , "// 2=SYSTEMMEM, 3=SCRATCH)."
    , "inline constexpr std::array<std::array<std::array<bool, 4>, 4>, 4> kCopyOpPoolValidTable = {{"
    ] ++ opBlocks ++
    [ "}};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ResourceCopy.isCopyOpPoolPairValidOrd
        as "isCopyOpPoolPairValid"
        (op : "CopyOpKind", srcPool : "std::uint32_t", dstPool : "std::uint32_t") -> "bool"
        ctors (Dxmt9Semantics.ResourceCopy.CopyOp.updateTexture => "CopyOpKind::UpdateTexture",
               Dxmt9Semantics.ResourceCopy.CopyOp.updateSurface => "CopyOpKind::UpdateSurface",
               Dxmt9Semantics.ResourceCopy.CopyOp.stretchRect => "CopyOpKind::StretchRect",
               Dxmt9Semantics.ResourceCopy.CopyOp.getRenderTargetData => "CopyOpKind::GetRenderTargetData")
    , ""
    , "struct UpdateTextureMipPlan {"
    , "  std::uint32_t srcBase = 0u;"
    , "  std::uint32_t dstBase = 0u;"
    , "  std::uint32_t copyLevels = 0u;"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ResourceCopy.mipDimClamped
        as "mipDimClamped"
        (base : "std::uint32_t", level : "std::uint32_t") -> "std::uint32_t"
    , ""
    , "// Proved UpdateTexture mip-chain sub-level alignment (R-VERIF-25.3)."
    , "// Returns std::nullopt when no valid matching sub-level exists."
    , "[[nodiscard]] inline constexpr std::optional<UpdateTextureMipPlan> resolveUpdateTextureMipPlan("
    , "    std::uint32_t srcW, std::uint32_t srcH, std::uint32_t srcD, std::uint32_t srcLevels,"
    , "    std::uint32_t dstW, std::uint32_t dstH, std::uint32_t dstD,"
    , "    std::uint32_t dstLevels) noexcept {"
    , "  if (srcW == 0u || srcH == 0u || srcD == 0u || dstW == 0u || dstH == 0u || dstD == 0u ||"
    , "      srcLevels == 0u || dstLevels == 0u) {"
    , "    return std::nullopt;"
    , "  }"
    , "  if (srcW == dstW && srcH == dstH && srcD == dstD) {"
    , "    return UpdateTextureMipPlan{0u, 0u, std::min(srcLevels, dstLevels)};"
    , "  }"
    , "  if (srcW <= dstW && srcH <= dstH && srcD <= dstD) {"
    , "    for (std::uint32_t lvl = 0u; lvl < dstLevels; ++lvl) {"
    , "      if (mipDimClamped(dstW, lvl) == srcW && mipDimClamped(dstH, lvl) == srcH &&"
    , "          mipDimClamped(dstD, lvl) == srcD) {"
    , "        const std::uint32_t count = std::min(srcLevels, dstLevels - lvl);"
    , "        if (count > 0u) return UpdateTextureMipPlan{0u, lvl, count};"
    , "        return std::nullopt;"
    , "      }"
    , "    }"
    , "    return std::nullopt;"
    , "  }"
    , "  if (dstW <= srcW && dstH <= srcH && dstD <= srcD) {"
    , "    for (std::uint32_t lvl = 0u; lvl < srcLevels; ++lvl) {"
    , "      if (mipDimClamped(srcW, lvl) == dstW && mipDimClamped(srcH, lvl) == dstH &&"
    , "          mipDimClamped(srcD, lvl) == dstD) {"
    , "        const std::uint32_t count = std::min(srcLevels - lvl, dstLevels);"
    , "        if (count > 0u) return UpdateTextureMipPlan{lvl, 0u, count};"
    , "        return std::nullopt;"
    , "      }"
    , "    }"
    , "    return std::nullopt;"
    , "  }"
    , "  return std::nullopt;"
    , "}"
    , ""
    , "// ============================================================================"
    , "// F-CORE-1.1..1.4: D3D9 / D3D9Ex Resource Creation Pool, Usage, Mip & SharedHandle"
    , "// ============================================================================"
    , ""
    , "enum class ResourceKind : std::uint8_t {"
    , "  Texture2D = 0u,"
    , "  VolumeTexture = 1u,"
    , "  CubeTexture = 2u,"
    , "  VertexBuffer = 3u,"
    , "  IndexBuffer = 4u,"
    , "  OffscreenPlainSurface = 5u,"
    , "  RenderTargetSurface = 6u,"
    , "  DepthStencilSurface = 7u,"
    , "};"
    , ""
    , "enum class ResourceCreateStatus : std::uint8_t {"
    , "  Ok = 0u,"
    , "  InvalidCall = 1u,"
    , "  NotImpl = 2u,"
    , "  NotAvailable = 3u,"
    , "};"
    , ""
    , "[[nodiscard]] inline constexpr std::uint32_t fullMipLevelCount("
    , "    std::uint32_t maxDim) noexcept {"
    , "  std::uint32_t dim = maxDim;"
    , "  std::uint32_t levels = 1u;"
    , "  while (dim > 1u) {"
    , "    dim >>= 1u;"
    , "    ++levels;"
    , "  }"
    , "  return levels;"
    , "}"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ResourceCreate.seedTextureLevelCount
        as "seedTextureLevelCount"
        (levels : "std::uint32_t", usage : "std::uint32_t", w : "std::uint32_t",
         h : "std::uint32_t", d : "std::uint32_t") -> "std::uint32_t"
        using (Dxmt9Semantics.ResourceCreate.fullMipLevelCount => "fullMipLevelCount")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ResourceCreate.validateTextureLevels
        as "validateTextureLevels"
        (minDim : "std::uint32_t", maxDim : "std::uint32_t", levels : "std::uint32_t") -> "bool"
        using (Dxmt9Semantics.ResourceCreate.fullMipLevelCount => "fullMipLevelCount")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ResourceCreate.validateAutogenTexture
        as "validateAutogenTexture"
        (usage : "std::uint32_t", pool : "std::uint32_t", levels : "std::uint32_t",
         isVolume : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ResourceCreate.validateResourcePoolAndUsage
        as "validateResourcePoolAndUsage"
        (kind : "ResourceKind", extended : "bool", pool : "std::uint32_t",
         usage : "std::uint32_t") -> "bool"
        ctors (Dxmt9Semantics.ResourceCreate.ResourceKind.texture2D => "ResourceKind::Texture2D",
               Dxmt9Semantics.ResourceCreate.ResourceKind.volumeTexture => "ResourceKind::VolumeTexture",
               Dxmt9Semantics.ResourceCreate.ResourceKind.cubeTexture => "ResourceKind::CubeTexture",
               Dxmt9Semantics.ResourceCreate.ResourceKind.vertexBuffer => "ResourceKind::VertexBuffer",
               Dxmt9Semantics.ResourceCreate.ResourceKind.indexBuffer => "ResourceKind::IndexBuffer",
               Dxmt9Semantics.ResourceCreate.ResourceKind.offscreenPlainSurface => "ResourceKind::OffscreenPlainSurface",
               Dxmt9Semantics.ResourceCreate.ResourceKind.renderTargetSurface => "ResourceKind::RenderTargetSurface",
               Dxmt9Semantics.ResourceCreate.ResourceKind.depthStencilSurface => "ResourceKind::DepthStencilSurface")
    , ""
    , "// Proved RT/DS bind-time validation (F-CORE-1.5): intentionally independent"
    , "// of the opposite attachment's MultiSampleType so MSAA <-> non-MSAA target"
    , "// switches never deadlock."
    , dxmt9_cpp_fn% Dxmt9Semantics.ResourceCreate.validateRenderTargetBind
        as "validateRenderTargetBind"
        (idx : "std::uint32_t", hasSurf : "bool", pool : "std::uint32_t",
         usage : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ResourceCreate.validateDepthStencilBind
        as "validateDepthStencilBind"
        (hasSurf : "bool", pool : "std::uint32_t", usage : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ResourceCreate.validateSharedHandle
        as "validateSharedHandle"
        (kind : "ResourceKind", extended : "bool", hasHandle : "bool",
         pool : "std::uint32_t", levels : "std::uint32_t") -> "ResourceCreateStatus"
        ctors (Dxmt9Semantics.ResourceCreate.ResourceKind.texture2D => "ResourceKind::Texture2D",
               Dxmt9Semantics.ResourceCreate.ResourceKind.volumeTexture => "ResourceKind::VolumeTexture",
               Dxmt9Semantics.ResourceCreate.ResourceKind.cubeTexture => "ResourceKind::CubeTexture",
               Dxmt9Semantics.ResourceCreate.ResourceKind.vertexBuffer => "ResourceKind::VertexBuffer",
               Dxmt9Semantics.ResourceCreate.ResourceKind.indexBuffer => "ResourceKind::IndexBuffer",
               Dxmt9Semantics.ResourceCreate.ResourceKind.offscreenPlainSurface => "ResourceKind::OffscreenPlainSurface",
               Dxmt9Semantics.ResourceCreate.ResourceKind.renderTargetSurface => "ResourceKind::RenderTargetSurface",
               Dxmt9Semantics.ResourceCreate.ResourceKind.depthStencilSurface => "ResourceKind::DepthStencilSurface",
               Dxmt9Semantics.ResourceCreate.ResourceCreateStatus.ok => "ResourceCreateStatus::Ok",
               Dxmt9Semantics.ResourceCreate.ResourceCreateStatus.invalidCall => "ResourceCreateStatus::InvalidCall",
               Dxmt9Semantics.ResourceCreate.ResourceCreateStatus.notImpl => "ResourceCreateStatus::NotImpl",
               Dxmt9Semantics.ResourceCreate.ResourceCreateStatus.notAvailable => "ResourceCreateStatus::NotAvailable")
        default "ResourceCreateStatus::InvalidCall"
    , ""
    , "// Track 3a: Raw D3D9 buffer versioned-backing predicate (0823c701)."
    , dxmt9_cpp_fn% Dxmt9Semantics.ResourceCreate.d3d9BufferMayHaveVersionedBacking
        as "d3d9BufferMayHaveVersionedBacking"
        (rawPool : "std::uint32_t", rawUsage : "std::uint32_t") -> "bool"
    , ""
    , "// Track 3a: MANAGED texture CPU mirror release eligibility (30a7042d)."
    , dxmt9_cpp_fn% Dxmt9Semantics.ComOwnershipVram.canReleaseManagedCpuMirror
        as "canReleaseManagedCpuMirror"
        (isManaged : "bool", formatEligible : "bool", isShared : "bool",
         backendSupports : "bool", locked : "bool", lockCount : "std::uint32_t",
         isLow4GBPromoted : "bool", byteSize : "std::uint64_t") -> "bool"
    , ""
    , "}  // namespace dxmt9::d3d9::generated"
    ]


private def sbScopeCpp : StateBlockScope → String
  | .none => "StateBlockScope::None"
  | .pixelOnly => "StateBlockScope::PixelOnly"
  | .vertexOnly => "StateBlockScope::VertexOnly"
  | .pixelAndVertex => "StateBlockScope::PixelAndVertex"


def emitStateBlockTablesHeader : String :=
  let rsScopeRows : List String :=
    (chunkList 4 ((List.range 256).map fun k => sbScopeCpp (renderStateScope k))).map fun row =>
      s!"    {String.intercalate ", " row},"
  let tssScopeRows : List String :=
    (chunkList 4 ((List.range 64).map fun k => sbScopeCpp (tssScope k))).map fun row =>
      s!"    {String.intercalate ", " row},"
  let sampScopeRows : List String :=
    (chunkList 4 ((List.range 16).map fun k => sbScopeCpp (samplerStateScope k))).map fun row =>
      s!"    {String.intercalate ", " row},"
  let catScopeRows : List String :=
    (chunkList 4 (allCategories.map fun c => sbScopeCpp (categoryScope c))).map fun row =>
      s!"    {String.intercalate ", " row},"
  let defRsRows : List String :=
    (chunkList 8 ((List.range 256).map fun k =>
      let v := defaultRenderStateValue k false 0
      s!"0x{String.ofList (Nat.toDigits 16 v)}u")).map fun row =>
      s!"    {String.intercalate ", " row},"
  let defTss0Rows : List String :=
    (chunkList 8 ((List.range 64).map fun k =>
      s!"{defaultTextureStageStateValue 0 k}u")).map fun row =>
      s!"    {String.intercalate ", " row},"
  let defTssNRows : List String :=
    (chunkList 8 ((List.range 64).map fun k =>
      s!"{defaultTextureStageStateValue 1 k}u")).map fun row =>
      s!"    {String.intercalate ", " row},"
  let defSampVals : String :=
    String.intercalate ", " ((List.range 16).map fun k => s!"{defaultSamplerStateValue 0 k}u")
  joinLines <|
    banner "formal/lean/Dxmt9Semantics/StateBlockSemantics.lean (R-VERIF-29)" ++
    [ ""
    , "#include <array>"
    , "#include <cstdint>"
    , ""
    , "namespace dxmt9::d3d9::generated {"
    , ""
    , "// Closed 4-way StateBlock membership classification (R-VERIF-29.1)."
    , "enum class StateBlockScope : std::uint8_t {"
    , "  None = 0u,"
    , "  PixelOnly = 1u,"
    , "  VertexOnly = 2u,"
    , "  PixelAndVertex = 3u,"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.StateBlock.scopeIncludesPixel
        as "scopeIncludesPixel" (scope : "StateBlockScope") -> "bool"
        ctors (Dxmt9Semantics.StateBlock.StateBlockScope.none => "StateBlockScope::None",
               Dxmt9Semantics.StateBlock.StateBlockScope.pixelOnly => "StateBlockScope::PixelOnly",
               Dxmt9Semantics.StateBlock.StateBlockScope.vertexOnly => "StateBlockScope::VertexOnly",
               Dxmt9Semantics.StateBlock.StateBlockScope.pixelAndVertex => "StateBlockScope::PixelAndVertex")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.StateBlock.scopeIncludesVertex
        as "scopeIncludesVertex" (scope : "StateBlockScope") -> "bool"
        ctors (Dxmt9Semantics.StateBlock.StateBlockScope.none => "StateBlockScope::None",
               Dxmt9Semantics.StateBlock.StateBlockScope.pixelOnly => "StateBlockScope::PixelOnly",
               Dxmt9Semantics.StateBlock.StateBlockScope.vertexOnly => "StateBlockScope::VertexOnly",
               Dxmt9Semantics.StateBlock.StateBlockScope.pixelAndVertex => "StateBlockScope::PixelAndVertex")
    , ""
    , "// Complete Fin 256 D3DRS_* StateBlock membership table (61 pixel, 45 vertex, 4 shared)."
    , "inline constexpr std::array<StateBlockScope, 256> kRenderStateScopeTable = {{"
    ] ++ rsScopeRows ++
    [ "}};"
    , ""
    , "// Complete Fin 64 D3DTSS_* StateBlock membership table (18 pixel, 2 vertex)."
    , "inline constexpr std::array<StateBlockScope, 64> kTssScopeTable = {{"
    ] ++ tssScopeRows ++
    [ "}};"
    , ""
    , "// Complete Fin 16 D3DSAMP_* StateBlock membership table (1..12 pixel, 13 vertex)."
    , "inline constexpr std::array<StateBlockScope, 16> kSamplerStateScopeTable = {{"
    ] ++ sampScopeRows ++
    [ "}};"
    , ""
    , "// Complete 22-entry StateBlockCaptureCategory scope table (R-VERIF-29.1)."
    , "inline constexpr std::array<StateBlockScope, 22> kCategoryScopeTable = {{"
    ] ++ catScopeRows ++
    [ "}};"
    , ""
    , "// Complete Fin 256 D3DRS_* static default value table (R-VERIF-29.2)."
    , "// Dynamic overrides: key 7 (ZENABLE = autoDS), key 166 (POINTSIZE_MAX = maxPointSize)."
    , "inline constexpr std::array<std::uint32_t, 256> kDefaultRenderStateBaseTable = {{"
    ] ++ defRsRows ++
    [ "}};"
    , ""
    , "inline constexpr std::array<std::uint32_t, 64> kDefaultTssStage0Table = {{"
    ] ++ defTss0Rows ++
    [ "}};"
    , ""
    , "inline constexpr std::array<std::uint32_t, 64> kDefaultTssStageNTable = {{"
    ] ++ defTssNRows ++
    [ "}};"
    , ""
    , "inline constexpr std::array<std::uint32_t, 16> kDefaultSamplerStateTable = {{"
    , s!"    {defSampVals}"
    , "}};"
    , ""
    , "[[nodiscard]] inline constexpr StateBlockScope lookupRenderStateScope("
    , "    std::uint32_t key) noexcept {"
    , "  return key < kRenderStateScopeTable.size() ? kRenderStateScopeTable[key]"
    , "                                             : StateBlockScope::None;"
    , "}"
    , ""
    , "[[nodiscard]] inline constexpr StateBlockScope lookupTssScope(std::uint32_t key) noexcept {"
    , "  return key < kTssScopeTable.size() ? kTssScopeTable[key] : StateBlockScope::None;"
    , "}"
    , ""
    , "[[nodiscard]] inline constexpr StateBlockScope lookupSamplerStateScope("
    , "    std::uint32_t key) noexcept {"
    , "  return key < kSamplerStateScopeTable.size() ? kSamplerStateScopeTable[key]"
    , "                                              : StateBlockScope::None;"
    , "}"
    , ""
    , "[[nodiscard]] inline constexpr StateBlockScope lookupCategoryScope("
    , "    std::uint32_t categoryOrdinal) noexcept {"
    , "  return categoryOrdinal < kCategoryScopeTable.size() ? kCategoryScopeTable[categoryOrdinal]"
    , "                                                      : StateBlockScope::None;"
    , "}"
    , ""
    , "[[nodiscard]] inline constexpr std::uint32_t lookupDefaultRenderState("
    , "    std::uint32_t key, bool enableAutoDepthStencil, std::uint32_t maxPointSizeBits) noexcept {"
    , "  if (key == 7u) return enableAutoDepthStencil ? 1u : 0u;"
    , "  if (key == 166u) return maxPointSizeBits;"
    , "  return key < kDefaultRenderStateBaseTable.size() ? kDefaultRenderStateBaseTable[key] : 0u;"
    , "}"
    , ""
    , "[[nodiscard]] inline constexpr std::uint32_t lookupDefaultTextureStageState("
    , "    std::uint32_t stage, std::uint32_t key) noexcept {"
    , "  if (stage >= 8u || key >= kDefaultTssStage0Table.size()) return 0u;"
    , "  if (key == 11u) return stage;"
    , "  return stage == 0u ? kDefaultTssStage0Table[key] : kDefaultTssStageNTable[key];"
    , "}"
    , ""
    , "[[nodiscard]] inline constexpr std::uint32_t lookupDefaultSamplerState("
    , "    std::uint32_t sampler, std::uint32_t key) noexcept {"
    , "  if (sampler >= 20u || key >= kDefaultSamplerStateTable.size()) return 0u;"
    , "  return kDefaultSamplerStateTable[key];"
    , "}"
    , ""
    , "// ============================================================================"
    , "// Wave 2: 5-State PE Chunk Commit FSM (`Dxmt9Semantics.PeRecorder`)"
    , "// ============================================================================"
    , ""
    , "enum class PeChunkCommitPhase : std::uint8_t {"
    , "  Idle = 0u,"
    , "  Collecting = 1u,"
    , "  Sealed = 2u,"
    , "  Retryable = 3u,"
    , "  Poisoned = 4u,"
    , "};"
    , ""
    , "enum class PeChunkCommitEvent : std::uint8_t {"
    , "  BeginChunk = 0u,"
    , "  EmitAccepted = 1u,"
    , "  EmitRolledBackEmpty = 2u,"
    , "  EmitRolledBackNonEmpty = 3u,"
    , "  SealAccepted = 4u,"
    , "  SealFailed = 5u,"
    , "  BridgePreFailed = 6u,"
    , "  ReopenRetry = 7u,"
    , "  BridgeAccepted = 8u,"
    , "  BridgeEffectUnknown = 9u,"
    , "  Poison = 10u,"
    , "  Discard = 11u,"
    , "};"
    , ""
    , "struct PeChunkCommitStep {"
    , "  bool valid = false;"
    , "  PeChunkCommitPhase next = PeChunkCommitPhase::Idle;"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PeRecorder.stepPeChunkCommit
        as "stepPeChunkCommit"
        (phase : "PeChunkCommitPhase", ev : "PeChunkCommitEvent") -> "PeChunkCommitStep"
        ctors (Dxmt9Semantics.PeRecorder.PeChunkCommitPhase.Idle => "PeChunkCommitPhase::Idle",
               Dxmt9Semantics.PeRecorder.PeChunkCommitPhase.Collecting => "PeChunkCommitPhase::Collecting",
               Dxmt9Semantics.PeRecorder.PeChunkCommitPhase.Sealed => "PeChunkCommitPhase::Sealed",
               Dxmt9Semantics.PeRecorder.PeChunkCommitPhase.Retryable => "PeChunkCommitPhase::Retryable",
               Dxmt9Semantics.PeRecorder.PeChunkCommitPhase.Poisoned => "PeChunkCommitPhase::Poisoned",
               Dxmt9Semantics.PeRecorder.PeChunkCommitEvent.BeginChunk => "PeChunkCommitEvent::BeginChunk",
               Dxmt9Semantics.PeRecorder.PeChunkCommitEvent.EmitAccepted => "PeChunkCommitEvent::EmitAccepted",
               Dxmt9Semantics.PeRecorder.PeChunkCommitEvent.EmitRolledBackEmpty => "PeChunkCommitEvent::EmitRolledBackEmpty",
               Dxmt9Semantics.PeRecorder.PeChunkCommitEvent.EmitRolledBackNonEmpty => "PeChunkCommitEvent::EmitRolledBackNonEmpty",
               Dxmt9Semantics.PeRecorder.PeChunkCommitEvent.SealAccepted => "PeChunkCommitEvent::SealAccepted",
               Dxmt9Semantics.PeRecorder.PeChunkCommitEvent.SealFailed => "PeChunkCommitEvent::SealFailed",
               Dxmt9Semantics.PeRecorder.PeChunkCommitEvent.BridgePreFailed => "PeChunkCommitEvent::BridgePreFailed",
               Dxmt9Semantics.PeRecorder.PeChunkCommitEvent.ReopenRetry => "PeChunkCommitEvent::ReopenRetry",
               Dxmt9Semantics.PeRecorder.PeChunkCommitEvent.BridgeAccepted => "PeChunkCommitEvent::BridgeAccepted",
               Dxmt9Semantics.PeRecorder.PeChunkCommitEvent.BridgeEffectUnknown => "PeChunkCommitEvent::BridgeEffectUnknown",
               Dxmt9Semantics.PeRecorder.PeChunkCommitEvent.Poison => "PeChunkCommitEvent::Poison",
               Dxmt9Semantics.PeRecorder.PeChunkCommitEvent.Discard => "PeChunkCommitEvent::Discard")
        structs (Dxmt9Semantics.PeRecorder.PeChunkCommitStep.mk => "PeChunkCommitStep"
                   ["bool", "PeChunkCommitPhase"])
        default "PeChunkCommitStep{false, phase}"
    , ""
    , "}  // namespace dxmt9::d3d9::generated"
    ]

def emitFvfTopologyTablesHeader : String :=
  let tcRows : List String :=
    (List.finRange 4).map fun b =>
      let f := decodeFvfTexcoordFormat b
      s!"    \{{f.declType}u, {f.components}u, {f.byteSize}u},"
  joinLines <|
    banner "formal/lean/Dxmt9Semantics/FvfTopologySemantics.lean (R-VERIF-30)" ++
    [ ""
    , "#include <array>"
    , "#include <cstdint>"
    , "#include <optional>"
    , ""
    , "namespace dxmt9::d3d9::generated {"
    , ""
    , "// Proved D3D9 FVF position classification using exact D3DFVF_POSITION_MASK = 0x400E"
    , "// (R-VERIF-30.1). Distinguishes D3DFVF_XYZW (0x4002) from D3DFVF_XYZ (0x0002)."
    , "enum class FvfPositionKind : std::uint8_t {"
    , "  Xyz = 1u,"
    , "  XyzRhw = 2u,"
    , "  Xyzw = 3u,"
    , "  XyzB1 = 4u,"
    , "  XyzB2 = 5u,"
    , "  XyzB3 = 6u,"
    , "  XyzB4 = 7u,"
    , "  XyzB5 = 8u,"
    , "};"
    , ""
    , "struct FvfPositionInfo {"
    , "  FvfPositionKind kind;"
    , "  std::uint8_t declType;"
    , "  std::uint8_t usage;"
    , "  std::uint8_t byteSize;"
    , "  std::uint8_t betaCount;"
    , "  bool pretransformed;"
    , "  bool hasW;"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FvfTopology.lookupFvfPosition
        as "lookupFvfPosition" (rawFvf : "std::uint32_t") -> "std::optional<FvfPositionInfo>"
        ctors (Dxmt9Semantics.FvfTopology.FvfPositionKind.xyz => "FvfPositionKind::Xyz",
               Dxmt9Semantics.FvfTopology.FvfPositionKind.xyzRhw => "FvfPositionKind::XyzRhw",
               Dxmt9Semantics.FvfTopology.FvfPositionKind.xyzw => "FvfPositionKind::Xyzw",
               Dxmt9Semantics.FvfTopology.FvfPositionKind.xyzB1 => "FvfPositionKind::XyzB1",
               Dxmt9Semantics.FvfTopology.FvfPositionKind.xyzB2 => "FvfPositionKind::XyzB2",
               Dxmt9Semantics.FvfTopology.FvfPositionKind.xyzB3 => "FvfPositionKind::XyzB3",
               Dxmt9Semantics.FvfTopology.FvfPositionKind.xyzB4 => "FvfPositionKind::XyzB4",
               Dxmt9Semantics.FvfTopology.FvfPositionKind.xyzB5 => "FvfPositionKind::XyzB5")
        structs (Dxmt9Semantics.FvfTopology.FvfPositionInfo.mk => "FvfPositionInfo"
                   ["FvfPositionKind", "std::uint8_t", "std::uint8_t", "std::uint8_t",
                    "std::uint8_t", "bool", "bool"])
    , ""
    , "struct FvfTexcoordFormat {"
    , "  std::uint8_t declType;"
    , "  std::uint8_t components;"
    , "  std::uint8_t byteSize;"
    , "};"
    , ""
    , "// Proved D3D9 2-bit D3DFVF_TEXTUREFORMAT* table: 0->FLOAT2, 1->FLOAT3, 2->FLOAT4, 3->FLOAT1."
    , "inline constexpr std::array<FvfTexcoordFormat, 4> kFvfTexcoordFormatTable = {{"
    ] ++ tcRows ++
    [ "}};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FvfTopology.lookupFvfTexcoordFormat
        as "lookupFvfTexcoordFormat"
        (rawFvf : "std::uint32_t", texStage : "std::uint32_t") -> "FvfTexcoordFormat"
        structs (Dxmt9Semantics.FvfTopology.FvfTexcoordFormat.mk => "FvfTexcoordFormat"
                   ["std::uint8_t", "std::uint8_t", "std::uint8_t"])
    , ""
    , "// Proved D3D9 primitive topology vertex/index count (R-VERIF-30.2)."
    , "// Returns 0u for primitiveCount == 0 across all valid topologies, and"
    , "// std::nullopt for invalid primitive types or 32-bit overflow."
    , dxmt9_cpp_fn% Dxmt9Semantics.FvfTopology.checkedPrimitiveVertexCount
        as "checkedPrimitiveVertexCount"
        (d3dPrimitiveType : "std::uint32_t", primitiveCount : "std::uint32_t")
        -> "std::optional<std::uint32_t>"
        wide64
    , ""
    , "// ============================================================================"
    , "// F-BACK-5.1: Shared-Ring Flat Opcode Framing, OP_WRAP & Producer Identity"
    , "// ============================================================================"
    , ""
    , "inline constexpr std::uint32_t kFlatCodecMinOpcode = 1u;"
    , "inline constexpr std::uint32_t kFlatCodecMaxOpcode = 23u;"
    , "inline constexpr std::uint32_t kFlatCodecOpWrap = 0xFFFFu;"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FlatOpcodeCodec.alignUp8
        as "alignUp8" (bytes : "std::uint64_t") -> "std::uint64_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FlatOpcodeCodec.totalFrameBytes
        as "flatPacketFrameBytes" (payloadBytes : "std::uint32_t") -> "std::uint64_t"
        using (Dxmt9Semantics.FlatOpcodeCodec.alignUp8 => "alignUp8")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FlatOpcodeCodec.validateFlatRecordHeader
        as "validateFlatRecordHeader"
        (opcode : "std::uint32_t", payloadBytes : "std::uint32_t",
         remainingBytes : "std::uint64_t") -> "bool"
        using (Dxmt9Semantics.FlatOpcodeCodec.totalFrameBytes => "flatPacketFrameBytes")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FlatOpcodeCodec.producerIdentityImportable
        as "producerIdentityImportable"
        (firstEvent : "std::uint64_t", lastEvent : "std::uint64_t",
         firstSource : "std::uint64_t", lastSource : "std::uint64_t") -> "bool"
    , ""
    , "// F-REC-1.2: Public vs. internal UP post-draw stream0/IB reset predicates (R-CORE-REC-7.72)."
    , "// Kind ordinals: 0=PublicNonIndexed, 1=PublicIndexed, 2=InternalRegularLowering."
    , dxmt9_cpp_fn% Dxmt9Semantics.FlatOpcodeCodec.upPostDrawClearsStream0
        as "upPostDrawClearsStream0"
        (upKindOrd : "std::uint8_t", admitted : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FlatOpcodeCodec.upPostDrawClearsIndexBuffer
        as "upPostDrawClearsIndexBuffer"
        (upKindOrd : "std::uint8_t", admitted : "bool") -> "bool"
    , ""
    , "}  // namespace dxmt9::d3d9::generated"
    ]

-- ============================================================================
-- Target 9: `src/d3d9/wire/generated/d3d9_format_layout_tables.generated.hpp`
-- ============================================================================

def emitFormatLayoutTablesHeader : String :=
  let allD3dFmts : List Nat :=
    [ 20, 21, 22, 23, 24, 25, 26, 27, 28, 30, 31, 32, 33, 34, 35, 36, 40, 41
    , 50, 51, 52, 60, 63, 64, 70, 71, 73, 75, 77, 79, 80, 81, 82, 83, 84, 85
    , 101, 102, 110, 111, 112, 113, 114, 115, 116
    , 826889281, 827611204, 842094158, 842094169, 843666497, 844388420, 844715353
    , 861165636, 875710020, 877942852, 894720068, 909198916, 1280070990, 1498831189
    , 1515474505
    ]
  let switchCases : List String :=
    allD3dFmts.filterMap fun f =>
      match lookupD3d9FormatLayout f with
      | some info =>
        let cStr := if info.compressed then "true" else "false"
        let uStr := if info.umaDirectUpload then "true" else "false"
        let xStr := if info.needsX8AlphaFill then "true" else "false"
        some s!"    case {f}u:\n      return FormatLayoutInfo\{{info.blockWidth}u, {info.blockHeight}u, {info.blockBytes}u, {cStr}, {uStr}, {xStr}};"
      | none => none
  joinLines <|
    banner "formal/lean/Dxmt9Semantics/{FormatLayout,FormatCaps}Semantics.lean (R-VERIF-34, R-VERIF-35)" ++
    [ ""
    , "#include <algorithm>"
    , "#include <cstdint>"
    , "#include <optional>"
    , ""
    , "namespace dxmt9::d3d9::generated {"
    , ""
    , "struct FormatLayoutInfo {"
    , "  std::uint8_t blockWidth;"
    , "  std::uint8_t blockHeight;"
    , "  std::uint8_t blockBytes;"
    , "  bool compressed;"
    , "  bool umaDirectUpload;"
    , "  bool needsX8AlphaFill;"
    , "};"
    , ""
    , "[[nodiscard]] inline constexpr std::optional<FormatLayoutInfo> lookupD3d9FormatLayout("
    , "    std::uint32_t d3dFmt) noexcept {"
    , "  switch (d3dFmt) {"
    ] ++ switchCases ++
    [ "    default:"
    , "      return std::nullopt;"
    , "  }"
    , "}"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FormatLayout.mipDimensionU32
        as "mipDimension"
        (dim : "std::uint32_t", level : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FormatLayout.formatRowPitch
        as "formatRowPitch64"
        (info : "const FormatLayoutInfo&", width : "std::uint32_t") -> "std::uint64_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FormatLayout.formatRowCount
        as "formatRowCount64"
        (info : "const FormatLayoutInfo&", height : "std::uint32_t") -> "std::uint64_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FormatLayout.lockSubrectByteOffsetFlat
        as "computeLockSubrectOffset"
        (blockWidth : "std::uint32_t", blockHeight : "std::uint32_t",
         blockBytes : "std::uint32_t", width : "std::uint32_t",
         height : "std::uint32_t", pitch : "std::uint32_t",
         left : "std::uint32_t", top : "std::uint32_t") -> "std::uint64_t"
    , ""
    , "struct UmaUploadLayout {"
    , "  std::uint32_t rowPitch;"
    , "  std::uint32_t byteSize;"
    , "  bool needsX8AlphaFill;"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FormatLayout.computeDirectUmaUploadLayout
        as "computeDirectUmaUploadLayout"
        (d3dFmt : "std::uint32_t", width : "std::uint32_t",
         height : "std::uint32_t") -> "std::optional<UmaUploadLayout>"
        wide64
        using (Dxmt9Semantics.FormatLayout.lookupD3d9FormatLayout => "lookupD3d9FormatLayout",
               Dxmt9Semantics.FormatLayout.formatRowPitch => "formatRowPitch64",
               Dxmt9Semantics.FormatLayout.formatRowCount => "formatRowCount64")
        structs (Dxmt9Semantics.FormatLayout.UmaUploadLayout.mk => "UmaUploadLayout"
                   ["std::uint32_t", "std::uint32_t", "bool"])
    , ""
    , "// Proved raw D3DFORMAT depth-stencil & stencil-aspect classifiers (R-VERIF-34.3)."
    , dxmt9_cpp_fn% Dxmt9Semantics.FormatLayout.isDepthStencilD3dFormat
        as "isDepthStencilD3dFormat" (d3dFmt : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FormatLayout.hasStencilD3dFormat
        as "hasStencilD3dFormat" (d3dFmt : "std::uint32_t") -> "bool"
    , ""
    , "// Proved PE CheckDeviceFormat capability gates (FormatCapsSemantics.lean, R-VERIF-35.3)."
    , dxmt9_cpp_fn% Dxmt9Semantics.FormatCaps.isDepthAsTextureAllowed
        as "isDepthAsTextureAllowed" (d3dFmt : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FormatCaps.isAutogenQueryAllowed
        as "isAutogenQueryAllowed"
        (usageDynamic : "bool", d3dRtype : "std::uint32_t") -> "bool"
    , ""
    , "// ============================================================================"
    , "// F-CAPS-1.1..1.3: Factory Validation & Capability Cross-Consistency Algebra"
    , "// ============================================================================"
    , ""
    , "enum class FactoryCheckOutcome : std::uint8_t {"
    , "  Ok = 0u,"
    , "  InvalidCall = 1u,"
    , "  NotAvailable = 2u,"
    , "};"
    , ""
    , "struct ShaderModelCaps {"
    , "  std::uint32_t vsVersion = 0xfffe0300u;"
    , "  std::uint32_t psVersion = 0xffff0300u;"
    , "  bool supportsVs20 = true;"
    , "  bool supportsPs20 = true;"
    , "  std::uint32_t maxVsConst = 256u;"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FactoryCapsAlgebra.isKnownDeviceType
        as "isKnownFactoryDeviceType" (rawDevType : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FactoryCapsAlgebra.validateFactoryAdapterAndDevType
        as "validateFactoryAdapterAndDevType"
        (adapter : "std::uint32_t", adapterCount : "std::uint32_t",
         rawDevType : "std::uint32_t") -> "FactoryCheckOutcome"
        using (Dxmt9Semantics.FactoryCapsAlgebra.isKnownDeviceType => "isKnownFactoryDeviceType")
        ctors (Dxmt9Semantics.FactoryCapsAlgebra.FactoryCheckOutcome.Ok => "FactoryCheckOutcome::Ok",
               Dxmt9Semantics.FactoryCapsAlgebra.FactoryCheckOutcome.InvalidCall => "FactoryCheckOutcome::InvalidCall",
               Dxmt9Semantics.FactoryCapsAlgebra.FactoryCheckOutcome.NotAvailable => "FactoryCheckOutcome::NotAvailable")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FactoryCapsAlgebra.isDisplayModeFormat
        as "isFactoryDisplayModeFormat" (rawFmt : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FactoryCapsAlgebra.checkDeviceTypePair
        as "checkDeviceTypePair"
        (adapter : "std::uint32_t", adapterCount : "std::uint32_t",
         rawDevType : "std::uint32_t", adapterFmt : "std::uint32_t",
         backBufFmt : "std::uint32_t", windowed : "bool") -> "FactoryCheckOutcome"
        using (Dxmt9Semantics.FactoryCapsAlgebra.validateFactoryAdapterAndDevType => "validateFactoryAdapterAndDevType",
               Dxmt9Semantics.FactoryCapsAlgebra.isDisplayModeFormat => "isFactoryDisplayModeFormat")
        ctors (Dxmt9Semantics.FactoryCapsAlgebra.FactoryCheckOutcome.Ok => "FactoryCheckOutcome::Ok",
               Dxmt9Semantics.FactoryCapsAlgebra.FactoryCheckOutcome.InvalidCall => "FactoryCheckOutcome::InvalidCall",
               Dxmt9Semantics.FactoryCapsAlgebra.FactoryCheckOutcome.NotAvailable => "FactoryCheckOutcome::NotAvailable")
        default "FactoryCheckOutcome::NotAvailable"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FactoryCapsAlgebra.dsBitDepth
        as "factoryDsBitDepth" (dsFmt : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FactoryCapsAlgebra.isDepthStencilFormatCompatible
        as "isDepthStencilFormatCompatible"
        (rtFmt : "std::uint32_t", dsFmt : "std::uint32_t") -> "bool"
        using (Dxmt9Semantics.FactoryCapsAlgebra.dsBitDepth => "factoryDsBitDepth")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FactoryCapsAlgebra.checkDepthStencilMatch
        as "checkDepthStencilMatch"
        (adapter : "std::uint32_t", adapterCount : "std::uint32_t",
         rawDevType : "std::uint32_t", rtFmt : "std::uint32_t",
         dsFmt : "std::uint32_t") -> "FactoryCheckOutcome"
        using (Dxmt9Semantics.FactoryCapsAlgebra.validateFactoryAdapterAndDevType => "validateFactoryAdapterAndDevType",
               Dxmt9Semantics.FactoryCapsAlgebra.isDepthStencilFormatCompatible => "isDepthStencilFormatCompatible")
        ctors (Dxmt9Semantics.FactoryCapsAlgebra.FactoryCheckOutcome.Ok => "FactoryCheckOutcome::Ok",
               Dxmt9Semantics.FactoryCapsAlgebra.FactoryCheckOutcome.InvalidCall => "FactoryCheckOutcome::InvalidCall",
               Dxmt9Semantics.FactoryCapsAlgebra.FactoryCheckOutcome.NotAvailable => "FactoryCheckOutcome::NotAvailable")
        default "FactoryCheckOutcome::NotAvailable"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FactoryCapsAlgebra.isYuvFourcc
        as "isYuvFourcc" (fmt : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FactoryCapsAlgebra.isStretchRgbTarget
        as "isStretchRgbTarget" (fmt : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FactoryCapsAlgebra.canConvertFormatPair
        as "canConvertFormatPair"
        (srcFmt : "std::uint32_t", dstFmt : "std::uint32_t") -> "bool"
        using (Dxmt9Semantics.FactoryCapsAlgebra.isYuvFourcc => "isYuvFourcc",
               Dxmt9Semantics.FactoryCapsAlgebra.isStretchRgbTarget => "isStretchRgbTarget")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FactoryCapsAlgebra.checkFormatConversion
        as "checkFormatConversion"
        (adapter : "std::uint32_t", adapterCount : "std::uint32_t",
         rawDevType : "std::uint32_t", srcFmt : "std::uint32_t",
         dstFmt : "std::uint32_t") -> "FactoryCheckOutcome"
        using (Dxmt9Semantics.FactoryCapsAlgebra.validateFactoryAdapterAndDevType => "validateFactoryAdapterAndDevType",
               Dxmt9Semantics.FactoryCapsAlgebra.canConvertFormatPair => "canConvertFormatPair")
        ctors (Dxmt9Semantics.FactoryCapsAlgebra.FactoryCheckOutcome.Ok => "FactoryCheckOutcome::Ok",
               Dxmt9Semantics.FactoryCapsAlgebra.FactoryCheckOutcome.InvalidCall => "FactoryCheckOutcome::InvalidCall",
               Dxmt9Semantics.FactoryCapsAlgebra.FactoryCheckOutcome.NotAvailable => "FactoryCheckOutcome::NotAvailable")
        default "FactoryCheckOutcome::NotAvailable"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FactoryCapsAlgebra.resolveShaderModelCaps
        as "resolveShaderModelCaps" (rawSetting : "std::uint32_t") -> "ShaderModelCaps"
        structs (Dxmt9Semantics.FactoryCapsAlgebra.ShaderModelCaps.mk => "ShaderModelCaps"
                   ["std::uint32_t", "std::uint32_t", "bool", "bool", "std::uint32_t"])
    , ""
    , "}  // namespace dxmt9::d3d9::generated"
    ]

-- ============================================================================
-- Target 10: `src/d3d9/wire/generated/d3d9_present_params_tables.generated.hpp`
-- ============================================================================

def emitPresentParamsTablesHeader : String :=
  joinLines <|
    banner "formal/lean/Dxmt9Semantics/{PresentParams,TransformMatrix}Semantics.lean (R-VERIF-39, R-VERIF-40)" ++
    [ ""
    , "#include <cstdint>"
    , "#include <optional>"
    , ""
    , "namespace dxmt9::d3d9::generated {"
    , ""
    , "enum class PresentValidationResult : std::uint8_t {"
    , "  Ok = 0u,"
    , "  InvalidSwapEffect = 1u,"
    , "  BackBufferCountExceeded = 2u,"
    , "  CopySwapBackBufferLimit = 3u,"
    , "  InvalidPresentationInterval = 4u,"
    , "  MultisampleRequiresDiscard = 5u,"
    , "  MultisampleQualityWithoutType = 6u,"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PresentParams.isValidPresentationIntervalRaw
        as "isValidPresentationIntervalRaw" (interval : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PresentParams.isValidSwapEffect
        as "isValidSwapEffect" (swapEffect : "std::uint32_t", extended : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PresentParams.normalizeBackBufferCount
        as "normalizeBackBufferCount" (rawCount : "std::uint32_t") -> "std::uint32_t"
    , ""
    , "// Proved extraFrontbuffer adjustment preserving D3DSWAPEFFECT_COPY <= 1 (R-VERIF-39.4)."
    , dxmt9_cpp_fn% Dxmt9Semantics.PresentParams.effectiveBackBufferCountWithExtraFrontbuffer
        as "effectiveBackBufferCountWithExtraFrontbuffer"
        (swapEffect : "std::uint32_t", count : "std::uint32_t",
         extraFrontbuffer : "bool") -> "std::uint32_t"
    , ""
    , "// Proved D3D9Ex SetMaximumFrameLatency contract (R-VERIF-39.5): 0 -> 3, 1..30 -> req, >30 -> nullopt."
    , dxmt9_cpp_fn% Dxmt9Semantics.PresentParams.normalizeMaxFrameLatency
        as "normalizeMaxFrameLatency"
        (requested : "std::uint32_t") -> "std::optional<std::uint32_t>"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PresentParams.validatePresentParametersFlat
        as "validatePresentParameters"
        (swapEffect : "std::uint32_t", backBufferCount : "std::uint32_t",
         presentationInterval : "std::uint32_t", multiSampleType : "std::uint32_t",
         multiSampleQuality : "std::uint32_t", extended : "bool") -> "PresentValidationResult"
        using (Dxmt9Semantics.PresentParams.isValidSwapEffect => "isValidSwapEffect",
               Dxmt9Semantics.PresentParams.isValidPresentationIntervalRaw => "isValidPresentationIntervalRaw")
        ctors (Dxmt9Semantics.PresentParams.PresentValidationResult.ok => "PresentValidationResult::Ok",
               Dxmt9Semantics.PresentParams.PresentValidationResult.invalidSwapEffect => "PresentValidationResult::InvalidSwapEffect",
               Dxmt9Semantics.PresentParams.PresentValidationResult.backBufferCountExceeded => "PresentValidationResult::BackBufferCountExceeded",
               Dxmt9Semantics.PresentParams.PresentValidationResult.copySwapBackBufferLimit => "PresentValidationResult::CopySwapBackBufferLimit",
               Dxmt9Semantics.PresentParams.PresentValidationResult.invalidPresentationInterval => "PresentValidationResult::InvalidPresentationInterval",
               Dxmt9Semantics.PresentParams.PresentValidationResult.multisampleRequiresDiscard => "PresentValidationResult::MultisampleRequiresDiscard",
               Dxmt9Semantics.PresentParams.PresentValidationResult.multisampleQualityWithoutType => "PresentValidationResult::MultisampleQualityWithoutType")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PresentParams.validateResetExMode
        as "validateResetExMode"
        (windowed : "bool", hasMode : "bool", modeSize : "std::uint32_t",
         expectedModeSize : "std::uint32_t", modeW : "std::uint32_t",
         modeH : "std::uint32_t", ppW : "std::uint32_t", ppH : "std::uint32_t") -> "bool"
    , ""
    , "// Proved D3D9 row-major MultiplyTransform(state, pM): M_new = arg * cur"
    , "// so row-vector transform v * M_new = (v * arg) * cur (R-VERIF-40.2)."
    , "inline constexpr void multiplyTransformRowMajor(const float cur[16], const float arg[16],"
    , "                                                float out[16]) noexcept {"
    , "  for (int r = 0; r < 4; ++r) {"
    , "    for (int c = 0; c < 4; ++c) {"
    , "      float s = 0.0f;"
    , "      for (int k = 0; k < 4; ++k) {"
    , "        s += arg[r * 4 + k] * cur[k * 4 + c];"
    , "      }"
    , "      out[r * 4 + c] = s;"
    , "    }"
    , "  }"
    , "}"
    , ""
    , "// ============================================================================"
    , "// F-CORE-2.1..2.2: Device Lifecycle, Cooperative Level, Reset & Scene FSM"
    , "// ============================================================================"
    , ""
    , "enum class DevicePhase : std::uint8_t {"
    , "  Active = 0u,"
    , "  Lost = 1u,"
    , "  NotReset = 2u,"
    , "};"
    , ""
    , "enum class LifecycleOutcome : std::uint8_t {"
    , "  Ok = 0u,"
    , "  InvalidCall = 1u,"
    , "  DeviceLost = 2u,"
    , "  DeviceNotReset = 3u,"
    , "  PresentOccluded = 4u,"
    , "};"
    , ""
    , "struct SceneStepResult {"
    , "  LifecycleOutcome outcome = LifecycleOutcome::Ok;"
    , "  bool inScene = false;"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.DeviceLifecycle.queryCooperativeLevel
        as "queryCooperativeLevel"
        (isEx : "bool", phase : "DevicePhase") -> "LifecycleOutcome"
        ctors (Dxmt9Semantics.DeviceLifecycle.DevicePhase.Active => "DevicePhase::Active",
               Dxmt9Semantics.DeviceLifecycle.DevicePhase.Lost => "DevicePhase::Lost",
               Dxmt9Semantics.DeviceLifecycle.DevicePhase.NotReset => "DevicePhase::NotReset",
               Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.Ok => "LifecycleOutcome::Ok",
               Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.InvalidCall => "LifecycleOutcome::InvalidCall",
               Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.DeviceLost => "LifecycleOutcome::DeviceLost",
               Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.DeviceNotReset => "LifecycleOutcome::DeviceNotReset",
               Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.PresentOccluded => "LifecycleOutcome::PresentOccluded")
        default "LifecycleOutcome::DeviceNotReset"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.DeviceLifecycle.queryCheckDeviceState
        as "queryCheckDeviceState"
        (phase : "DevicePhase", occluded : "bool") -> "LifecycleOutcome"
        ctors (Dxmt9Semantics.DeviceLifecycle.DevicePhase.Active => "DevicePhase::Active",
               Dxmt9Semantics.DeviceLifecycle.DevicePhase.Lost => "DevicePhase::Lost",
               Dxmt9Semantics.DeviceLifecycle.DevicePhase.NotReset => "DevicePhase::NotReset",
               Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.Ok => "LifecycleOutcome::Ok",
               Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.InvalidCall => "LifecycleOutcome::InvalidCall",
               Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.DeviceLost => "LifecycleOutcome::DeviceLost",
               Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.DeviceNotReset => "LifecycleOutcome::DeviceNotReset",
               Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.PresentOccluded => "LifecycleOutcome::PresentOccluded")
        default "LifecycleOutcome::DeviceNotReset"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.DeviceLifecycle.deriveDevicePhase
        as "deriveDevicePhase"
        (isEx : "bool", notReset : "bool", recorderPoisoned : "bool",
         queueTerminal : "bool", coreLost : "bool") -> "DevicePhase"
        ctors (Dxmt9Semantics.DeviceLifecycle.DevicePhase.Active => "DevicePhase::Active",
               Dxmt9Semantics.DeviceLifecycle.DevicePhase.Lost => "DevicePhase::Lost",
               Dxmt9Semantics.DeviceLifecycle.DevicePhase.NotReset => "DevicePhase::NotReset")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.DeviceLifecycle.stepSceneToggle
        as "stepSceneToggle"
        (isEx : "bool", phase : "DevicePhase", inScene : "bool",
         isBegin : "bool") -> "SceneStepResult"
        ctors (Dxmt9Semantics.DeviceLifecycle.DevicePhase.Active => "DevicePhase::Active",
               Dxmt9Semantics.DeviceLifecycle.DevicePhase.Lost => "DevicePhase::Lost",
               Dxmt9Semantics.DeviceLifecycle.DevicePhase.NotReset => "DevicePhase::NotReset",
               Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.Ok => "LifecycleOutcome::Ok",
               Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.InvalidCall => "LifecycleOutcome::InvalidCall",
               Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.DeviceLost => "LifecycleOutcome::DeviceLost",
               Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.DeviceNotReset => "LifecycleOutcome::DeviceNotReset",
               Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.PresentOccluded => "LifecycleOutcome::PresentOccluded")
        structs (Prod.mk => "SceneStepResult" ["LifecycleOutcome", "bool"])
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.DeviceLifecycle.resetPoolDefaultBlocked
        as "resetPoolDefaultBlocked"
        (isEx : "bool", poolDefaultCount : "std::uint64_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.DeviceLifecycle.resetFailureEntersNotReset
        as "resetFailureEntersNotReset" (isEx : "bool") -> "bool"
    , ""
    , "// ============================================================================"
    , "// F-WSI-1.1..1.2: WSI Adapter Selection Priority & Surface Lifecycle FSM"
    , "// ============================================================================"
    , ""
    , "enum class WsiAdapterKind : std::uint8_t {"
    , "  WineSurfaceUnixCall = 0u,"
    , "  OwnedLayer = 1u,"
    , "  ExtEscape = 2u,"
    , "  LegacyMacdrv = 3u,"
    , "  Headless = 4u,"
    , "  Unavailable = 5u,"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.WsiLifecycle.selectWsiAdapterFlat
        as "selectWsiAdapter"
        (hasUnixCallSurface : "bool", hasOwnedLayer : "bool", hasExtEscape : "bool",
         hasLegacyMacdrv : "bool", headlessTarget : "bool") -> "WsiAdapterKind"
        ctors (Dxmt9Semantics.WsiLifecycle.WsiAdapter.wineSurfaceUnixCall => "WsiAdapterKind::WineSurfaceUnixCall",
               Dxmt9Semantics.WsiLifecycle.WsiAdapter.ownedLayer => "WsiAdapterKind::OwnedLayer",
               Dxmt9Semantics.WsiLifecycle.WsiAdapter.extEscape => "WsiAdapterKind::ExtEscape",
               Dxmt9Semantics.WsiLifecycle.WsiAdapter.legacyMacdrv => "WsiAdapterKind::LegacyMacdrv",
               Dxmt9Semantics.WsiLifecycle.WsiAdapter.headless => "WsiAdapterKind::Headless",
               Dxmt9Semantics.WsiLifecycle.WsiAdapter.unavailable => "WsiAdapterKind::Unavailable")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.WsiLifecycle.selectCurrentSurfaceProtocol
        as "selectCurrentSurfaceProtocolOrd"
        (escapeQuerySupported : "bool", legacyQualified : "bool", ownedLayerQualified : "bool") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.WsiLifecycle.validWsiAdoptionCandidate
        as "validWsiAdoptionCandidate"
        (protocolOrd : "std::uint32_t", hwnd : "std::uint64_t",
         surfaceToken : "std::uint64_t", layerToken : "std::uint64_t",
         releaseAttempted : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.WsiLifecycle.validWsiPresenterRestore
        as "validWsiPresenterRestore"
        (protocolOrd : "std::uint32_t", hwnd : "std::uint64_t",
         layerToken : "std::uint64_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.WsiLifecycle.canAttemptWsiWineRelease
        as "canAttemptWsiWineRelease"
        (protocolOrd : "std::uint32_t", surfaceToken : "std::uint64_t",
         hasAcquisitionDc : "bool", unixQuiescent : "bool",
         releaseAttempted : "bool") -> "bool"
    , ""
    , "// F-WSI-1.3: Primary & additional SwapChain Present DirectWire routing."
    , "enum class SwapChainPresentRoute : std::uint8_t {"
    , "  DirectWirePrimary = 0u,"
    , "  DirectWireAdditional = 1u,"
    , "  LegacyUnixFallback = 2u,"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.WsiLifecycle.resolveSwapChainPresentRoute
        as "resolveSwapChainPresentRoute"
        (isPrimary : "bool", hasRecorderContext : "bool",
         hasDirtyRegion : "bool", hasBackBuffer0 : "bool") -> "SwapChainPresentRoute"
        ctors (Dxmt9Semantics.WsiLifecycle.SwapChainPresentRoute.directWirePrimary => "SwapChainPresentRoute::DirectWirePrimary",
               Dxmt9Semantics.WsiLifecycle.SwapChainPresentRoute.directWireAdditional => "SwapChainPresentRoute::DirectWireAdditional",
               Dxmt9Semantics.WsiLifecycle.SwapChainPresentRoute.legacyUnixFallback => "SwapChainPresentRoute::LegacyUnixFallback")
    , ""
    , "// R-BACK-6.15: MetalFX Spatial upscaling factor clamp, target dimensions & eligibility."
    , dxmt9_cpp_fn% Dxmt9Semantics.WsiLifecycle.clampMetalFxSpatialFactorMilli
        as "clampMetalFxSpatialFactorMilli" (milli : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.WsiLifecycle.computeMetalFxScaledDim
        as "computeMetalFxScaledDim"
        (srcDim : "std::uint32_t", factorMilli : "std::uint32_t", maxDim : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.WsiLifecycle.metalFxSpatialEligible
        as "metalFxSpatialEligible"
        (enabled : "bool", hardwareSupported : "bool",
         srcW : "std::uint32_t", srcH : "std::uint32_t",
         dstW : "std::uint32_t", dstH : "std::uint32_t", applyGamma : "bool") -> "bool"
    , ""
    , "// Track C (3.9): macdrv Objective-C handle & layer token guards."
    , dxmt9_cpp_fn% Dxmt9Semantics.WsiLifecycle.isPlausibleObjCHandle
        as "isPlausibleObjCHandle"
        (handle : "std::uint64_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.WsiLifecycle.canBorrowLayerToken
        as "canBorrowLayerToken"
        (hwnd : "std::uint64_t", layerToken : "std::uint64_t") -> "bool"
        wide64
    , ""
    , "// F-CORE-3.1: Implicit backbuffer/container child pool-default reset contribution."
    , dxmt9_cpp_fn% Dxmt9Semantics.ComOwnershipVram.poolDefaultResetContribution
        as "poolDefaultResetContribution"
        (poolOrd : "std::uint32_t", isImplicitContainerChild : "bool") -> "std::uint32_t"
    , ""
    , "// F-CORE-3.1: D3D9 surface/subresource COM ownership classification and delegated"
    , "// container-subresource refcount/device/default-pool policy."
    , dxmt9_cpp_fn% Dxmt9Semantics.ComOwnershipVram.classifySurfaceComOwnership
        as "classifySurfaceComOwnership"
        (hasContainer : "bool", containerIsTexture : "bool") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ComOwnershipVram.comSubresourceDelegatesRefcount
        as "comSubresourceDelegatesRefcount"
        (ownershipKind : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ComOwnershipVram.comSubresourceHoldsDeviceRef
        as "comSubresourceHoldsDeviceRef"
        (ownershipKind : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ComOwnershipVram.comSubresourceTracksDefaultPool
        as "comSubresourceTracksDefaultPool"
        (ownershipKind : "std::uint32_t", poolOrd : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ComOwnershipVram.surfaceHoldsSwapChainPrivateRef
        as "surfaceHoldsSwapChainPrivateRef"
        (ownershipKind : "std::uint32_t", containerIsDevice : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ComOwnershipVram.implicitSurfaceTracksResetPoolDefault
        as "implicitSurfaceTracksResetPoolDefault"
        (ownershipKind : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ComOwnershipVram.swapChainTracksResetPoolDefault
        as "swapChainTracksResetPoolDefault"
        (isPrimary : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ComOwnershipVram.implicitSwapChainIndexValid
        as "implicitSwapChainIndexValid"
        (index : "std::uint32_t", implicitCount : "std::uint32_t") -> "bool"
    , ""
    , "// ============================================================================"
    , "// F-CORE-4.2: Wire Fail-Closed HRESULT Codec"
    , "// ============================================================================"
    , ""
    , "enum class Dxmt9WireStatus : std::uint8_t {"
    , "  Ok = 0u,"
    , "  FalsePending = 1u,"
    , "  PresentOccluded = 2u,"
    , "  InvalidCall = 3u,"
    , "  NotAvailable = 4u,"
    , "  DeviceLost = 5u,"
    , "  DeviceNotReset = 6u,"
    , "  NotFound = 7u,"
    , "  OutOfVideoMemory = 8u,"
    , "  OutOfMemory = 9u,"
    , "  NotImpl = 10u,"
    , "  GenericFail = 11u,"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TracingHresult.statusToHresult
        as "wireStatusToHresult" (s : "Dxmt9WireStatus") -> "std::uint32_t"
        ctors (Dxmt9Semantics.TracingHresult.Dxmt9Status.ok => "Dxmt9WireStatus::Ok",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.falsePending => "Dxmt9WireStatus::FalsePending",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.presentOccluded => "Dxmt9WireStatus::PresentOccluded",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.invalidCall => "Dxmt9WireStatus::InvalidCall",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.notAvailable => "Dxmt9WireStatus::NotAvailable",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.deviceLost => "Dxmt9WireStatus::DeviceLost",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.deviceNotReset => "Dxmt9WireStatus::DeviceNotReset",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.notFound => "Dxmt9WireStatus::NotFound",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.outOfVideoMemory => "Dxmt9WireStatus::OutOfVideoMemory",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.outOfMemory => "Dxmt9WireStatus::OutOfMemory",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.notImpl => "Dxmt9WireStatus::NotImpl",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.genericFail => "Dxmt9WireStatus::GenericFail")
        default "2147500037u"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TracingHresult.hresultSucceeded
        as "wireHresultSucceeded" (hr : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TracingHresult.decodeBridgeHresult
        as "decodeBridgeHresultFailClosed" (rawHr : "std::uint32_t") -> "Dxmt9WireStatus"
        ctors (Dxmt9Semantics.TracingHresult.Dxmt9Status.ok => "Dxmt9WireStatus::Ok",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.falsePending => "Dxmt9WireStatus::FalsePending",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.presentOccluded => "Dxmt9WireStatus::PresentOccluded",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.invalidCall => "Dxmt9WireStatus::InvalidCall",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.notAvailable => "Dxmt9WireStatus::NotAvailable",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.deviceLost => "Dxmt9WireStatus::DeviceLost",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.deviceNotReset => "Dxmt9WireStatus::DeviceNotReset",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.notFound => "Dxmt9WireStatus::NotFound",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.outOfVideoMemory => "Dxmt9WireStatus::OutOfVideoMemory",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.outOfMemory => "Dxmt9WireStatus::OutOfMemory",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.notImpl => "Dxmt9WireStatus::NotImpl",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.genericFail => "Dxmt9WireStatus::GenericFail")
    , ""
    , "}  // namespace dxmt9::d3d9::generated"
    ]

-- ============================================================================
-- Target 11: `src/d3d9/wire/generated/d3d9_query_api_tables.generated.hpp`
-- ============================================================================

def emitQueryApiTablesHeader : String :=
  let sizeRows := (List.range 24).map fun t => s!"  {queryDataSize t}u,"
  let beginRows := (List.range 24).map fun t => s!"  {if querySupportsBegin t then "true" else "false"},"
  joinLines <|
    banner "Dxmt9Semantics.QueryApiSemantics" ++
    [ "#pragma once"
    , ""
    , "#include <array>"
    , "#include <cstdint>"
    , ""
    , "namespace dxmt9::d3d9::generated {"
    , ""
    , "// ============================================================================"
    , "// F-QUERY-1.1..1.3: D3D9 Query Public API FSM, GetDataSize & GetData Semantics"
    , "// ============================================================================"
    , ""
    , "enum class QueryApiPhase : std::uint8_t {"
    , "  Signaled = 0u,"
    , "  Building = 1u,"
    , "  Issued = 2u,"
    , "};"
    , ""
    , "enum class QueryApiOutcome : std::uint8_t {"
    , "  Ok = 0u,"
    , "  FalsePending = 1u,"
    , "  InvalidCall = 2u,"
    , "  NotAvailable = 3u,"
    , "};"
    , ""
    , "struct QueryApiStepResult {"
    , "  QueryApiOutcome outcome = QueryApiOutcome::Ok;"
    , "  QueryApiPhase nextPhase = QueryApiPhase::Signaled;"
    , "};"
    , ""
    , "struct QueryGetDataDecision {"
    , "  QueryApiOutcome outcome = QueryApiOutcome::Ok;"
    , "  std::uint32_t copyBytes = 0u;"
    , "};"
    , ""
    , "inline constexpr std::array<std::uint32_t, 24> kQueryDataSizeTable = {"
    ] ++ sizeRows ++
    [ "};"
    , ""
    , "inline constexpr std::array<bool, 24> kQuerySupportsBeginTable = {"
    ] ++ beginRows ++
    [ "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.QueryApi.queryDataSize
        as "queryDataSize" (rawType : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.QueryApi.queryTypeSupported
        as "queryTypeSupported" (rawType : "std::uint32_t") -> "bool"
        using (Dxmt9Semantics.QueryApi.queryDataSize => "queryDataSize")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.QueryApi.querySupportsBegin
        as "querySupportsBegin" (rawType : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.QueryApi.stepQueryApi
        as "stepQueryApi"
        (rawType : "std::uint32_t", phase : "QueryApiPhase",
         rawFlags : "std::uint32_t") -> "QueryApiStepResult"
        using (Dxmt9Semantics.QueryApi.queryTypeSupported => "queryTypeSupported",
               Dxmt9Semantics.QueryApi.querySupportsBegin => "querySupportsBegin")
        ctors (Dxmt9Semantics.QueryApi.QueryApiPhase.Signaled => "QueryApiPhase::Signaled",
               Dxmt9Semantics.QueryApi.QueryApiPhase.Building => "QueryApiPhase::Building",
               Dxmt9Semantics.QueryApi.QueryApiPhase.Issued => "QueryApiPhase::Issued",
               Dxmt9Semantics.QueryApi.QueryApiOutcome.Ok => "QueryApiOutcome::Ok",
               Dxmt9Semantics.QueryApi.QueryApiOutcome.FalsePending => "QueryApiOutcome::FalsePending",
               Dxmt9Semantics.QueryApi.QueryApiOutcome.InvalidCall => "QueryApiOutcome::InvalidCall",
               Dxmt9Semantics.QueryApi.QueryApiOutcome.NotAvailable => "QueryApiOutcome::NotAvailable")
        structs (Prod.mk => "QueryApiStepResult" ["QueryApiOutcome", "QueryApiPhase"])
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.QueryApi.classifyQueryGetData
        as "classifyQueryGetData"
        (phase : "QueryApiPhase", pDataNull : "bool", size : "std::uint32_t",
         requiredSize : "std::uint32_t", rawFlags : "std::uint32_t",
         gpuReady : "bool") -> "QueryGetDataDecision"
        ctors (Dxmt9Semantics.QueryApi.QueryApiPhase.Signaled => "QueryApiPhase::Signaled",
               Dxmt9Semantics.QueryApi.QueryApiPhase.Building => "QueryApiPhase::Building",
               Dxmt9Semantics.QueryApi.QueryApiPhase.Issued => "QueryApiPhase::Issued",
               Dxmt9Semantics.QueryApi.QueryApiOutcome.Ok => "QueryApiOutcome::Ok",
               Dxmt9Semantics.QueryApi.QueryApiOutcome.FalsePending => "QueryApiOutcome::FalsePending",
               Dxmt9Semantics.QueryApi.QueryApiOutcome.InvalidCall => "QueryApiOutcome::InvalidCall",
               Dxmt9Semantics.QueryApi.QueryApiOutcome.NotAvailable => "QueryApiOutcome::NotAvailable")
        structs (Prod.mk => "QueryGetDataDecision" ["QueryApiOutcome", "std::uint32_t"])
        default "QueryGetDataDecision{QueryApiOutcome::InvalidCall, 0u}"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.QueryApi.queryAllowsImmediateCompletion
        as "queryAllowsImmediateCompletion"
        (rawType : "std::uint32_t", phase : "QueryApiPhase", rawFlags : "std::uint32_t",
         eventImmediate : "bool", flushImmediate : "bool") -> "bool"
        ctors (Dxmt9Semantics.QueryApi.QueryApiPhase.Signaled => "QueryApiPhase::Signaled",
               Dxmt9Semantics.QueryApi.QueryApiPhase.Building => "QueryApiPhase::Building",
               Dxmt9Semantics.QueryApi.QueryApiPhase.Issued => "QueryApiPhase::Issued")
    , ""
    , "// ============================================================================"
    , "// R-VERIF-14: PE Query Stall / Occlusion Hint Budget"
    , "// ============================================================================"
    , ""
    , "struct PeQueryStallStepResult {"
    , "  std::uint64_t nextMask = 0u;"
    , "  bool nextLatched = false;"
    , "  bool hint = false;"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Query.peQueryStallOnEndDecision
        as "peQueryStallOnEndDecision"
        (policyOrd : "std::uint8_t", stallMask : "std::uint64_t",
         latched : "bool", epochChanged : "bool",
         popcountMask0 : "std::uint32_t") -> "PeQueryStallStepResult"
        structs (Dxmt9Query.PeQueryStallStepResult.mk => "PeQueryStallStepResult"
                   ["std::uint64_t", "bool", "bool"])
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Query.peQueryStallNotePendingMask
        as "peQueryStallNotePendingMask"
        (policyOrd : "std::uint8_t", stallMask : "std::uint64_t",
         flush : "bool", currentEnd : "bool") -> "std::uint64_t"
        wide64
    , ""
    , "enum class PeOcclusionBudgetPhase : std::uint8_t {"
    , "  Open = 0u,"
    , "  AfterEnd = 1u,"
    , "  AfterBegin = 2u,"
    , "  Spent = 3u,"
    , "};"
    , ""
    , "struct PeOcclusionBudgetStepResult {"
    , "  PeOcclusionBudgetPhase nextPhase = PeOcclusionBudgetPhase::Open;"
    , "  std::uint32_t nextEpoch = 0u;"
    , "  bool result = false;"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Query.peOcclusionBudgetGroupPendingPhase
        as "peOcclusionBudgetGroupPendingPhase"
        (phase : "PeOcclusionBudgetPhase") -> "bool"
        ctors (Dxmt9Query.PeOcclusionBudgetPhase.open_ => "PeOcclusionBudgetPhase::Open",
               Dxmt9Query.PeOcclusionBudgetPhase.afterEnd => "PeOcclusionBudgetPhase::AfterEnd",
               Dxmt9Query.PeOcclusionBudgetPhase.afterBegin => "PeOcclusionBudgetPhase::AfterBegin",
               Dxmt9Query.PeOcclusionBudgetPhase.spent => "PeOcclusionBudgetPhase::Spent")
    , ""
    , dxmt9_cpp_fn% Dxmt9Query.peOcclusionBudgetReadyForDrawPhase
        as "peOcclusionBudgetReadyForDrawPhase"
        (phase : "PeOcclusionBudgetPhase") -> "bool"
        ctors (Dxmt9Query.PeOcclusionBudgetPhase.open_ => "PeOcclusionBudgetPhase::Open",
               Dxmt9Query.PeOcclusionBudgetPhase.afterEnd => "PeOcclusionBudgetPhase::AfterEnd",
               Dxmt9Query.PeOcclusionBudgetPhase.afterBegin => "PeOcclusionBudgetPhase::AfterBegin",
               Dxmt9Query.PeOcclusionBudgetPhase.spent => "PeOcclusionBudgetPhase::Spent")
    , ""
    , dxmt9_cpp_fn% Dxmt9Query.peOcclusionBudgetOnQualifiedEndStep
        as "peOcclusionBudgetOnQualifiedEndStep"
        (phase : "PeOcclusionBudgetPhase", curEpoch : "std::uint32_t",
         ownsEnd : "bool", epoch : "std::uint32_t") -> "PeOcclusionBudgetStepResult"
        ctors (Dxmt9Query.PeOcclusionBudgetPhase.open_ => "PeOcclusionBudgetPhase::Open",
               Dxmt9Query.PeOcclusionBudgetPhase.afterEnd => "PeOcclusionBudgetPhase::AfterEnd",
               Dxmt9Query.PeOcclusionBudgetPhase.afterBegin => "PeOcclusionBudgetPhase::AfterBegin",
               Dxmt9Query.PeOcclusionBudgetPhase.spent => "PeOcclusionBudgetPhase::Spent")
        structs (Dxmt9Query.PeOcclusionBudgetStepResult.mk => "PeOcclusionBudgetStepResult"
                   ["PeOcclusionBudgetPhase", "std::uint32_t", "bool"])
    , ""
    , dxmt9_cpp_fn% Dxmt9Query.peOcclusionBudgetOnBoundaryPhase
        as "peOcclusionBudgetOnBoundaryPhase"
        (phase : "PeOcclusionBudgetPhase", isBegin : "bool") -> "PeOcclusionBudgetPhase"
        ctors (Dxmt9Query.PeOcclusionBudgetPhase.open_ => "PeOcclusionBudgetPhase::Open",
               Dxmt9Query.PeOcclusionBudgetPhase.afterEnd => "PeOcclusionBudgetPhase::AfterEnd",
               Dxmt9Query.PeOcclusionBudgetPhase.afterBegin => "PeOcclusionBudgetPhase::AfterBegin",
               Dxmt9Query.PeOcclusionBudgetPhase.spent => "PeOcclusionBudgetPhase::Spent")
        default "PeOcclusionBudgetPhase::Open"
    , ""
    , dxmt9_cpp_fn% Dxmt9Query.peOcclusionBudgetBeforeDrawStep
        as "peOcclusionBudgetBeforeDrawStep"
        (phase : "PeOcclusionBudgetPhase", curEpoch : "std::uint32_t",
         live : "bool", epoch : "std::uint32_t") -> "PeOcclusionBudgetStepResult"
        ctors (Dxmt9Query.PeOcclusionBudgetPhase.open_ => "PeOcclusionBudgetPhase::Open",
               Dxmt9Query.PeOcclusionBudgetPhase.afterEnd => "PeOcclusionBudgetPhase::AfterEnd",
               Dxmt9Query.PeOcclusionBudgetPhase.afterBegin => "PeOcclusionBudgetPhase::AfterBegin",
               Dxmt9Query.PeOcclusionBudgetPhase.spent => "PeOcclusionBudgetPhase::Spent")
        structs (Dxmt9Query.PeOcclusionBudgetStepResult.mk => "PeOcclusionBudgetStepResult"
                   ["PeOcclusionBudgetPhase", "std::uint32_t", "bool"])
    , ""
    , dxmt9_cpp_fn% Dxmt9Query.peOcclusionBudgetOnWriterClosedPhase
        as "peOcclusionBudgetOnWriterClosedPhase"
        (phase : "PeOcclusionBudgetPhase", publishedPresent : "bool") -> "PeOcclusionBudgetPhase"
        ctors (Dxmt9Query.PeOcclusionBudgetPhase.open_ => "PeOcclusionBudgetPhase::Open",
               Dxmt9Query.PeOcclusionBudgetPhase.afterEnd => "PeOcclusionBudgetPhase::AfterEnd",
               Dxmt9Query.PeOcclusionBudgetPhase.afterBegin => "PeOcclusionBudgetPhase::AfterBegin",
               Dxmt9Query.PeOcclusionBudgetPhase.spent => "PeOcclusionBudgetPhase::Spent")
        default "PeOcclusionBudgetPhase::Open"
    , ""
    , "inline constexpr std::uint32_t kQueryPrePublishMinRecords = 128u;"
    , ""
    , dxmt9_cpp_fn% Dxmt9Query.peQueryShouldPrePublishPendingChunk
        as "peQueryShouldPrePublishPendingChunk"
        (isFlushPoll : "bool", queryRefInPending : "bool",
         pendingHasQueryIssue : "bool", pendingHasPresentOrReadback : "bool",
         occlusionGroupPending : "bool", sharedRingActive : "bool",
         ringHasFreeSlot : "bool", ringFailStop : "bool",
         pendingRecordCount : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Query.peQueryFlushTargetSeq
        as "peQueryFlushTargetSeq"
        (lastQueryPublishedSeq : "std::uint64_t",
         currentProducerSeq : "std::uint64_t") -> "std::uint64_t"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Query.peQueryUpdateLastPublishedSeq
        as "peQueryUpdateLastPublishedSeq"
        (prevLastQuerySeq : "std::uint64_t",
         hasQueryIssue : "bool",
         usedSharedRing : "bool",
         nextProducerSeq : "std::uint64_t") -> "std::uint64_t"
        wide64
    , ""
    , "}  // namespace dxmt9::d3d9::generated"
    ]

-- ============================================================================
-- Target 12: `src/d3d9/wire/generated/d3d9_shader_validate_tables.generated.hpp`
-- ============================================================================

def emitShaderValidateTablesHeader : String :=
  let fixedCases : List String :=
    ((List.range 97) ++ [0xfffd, 0xfffe, 0xffff]).filterMap fun op =>
      match d3dbcFixedOperandCount op with
      | some n => some s!"    case {op}u:\n      return {n}u;"
      | none => none
  joinLines <|
    banner "formal/lean/Dxmt9Semantics/{D3dbcTexSample,D3dbc}Semantics.lean (F-SHADER-2.1, R-VERIF-26.5)" ++
    [ ""
    , "#include <cstdint>"
    , "#include <optional>"
    , ""
    , "namespace dxmt9::d3d9::generated {"
    , ""
    , "inline constexpr std::uint32_t kD3dbcHeaderVS = 0xFFFEu;"
    , "inline constexpr std::uint32_t kD3dbcHeaderPS = 0xFFFFu;"
    , "inline constexpr std::uint32_t kD3dbcMaxMajor = 3u;"
    , "inline constexpr std::uint32_t kD3dbcTokenEnd = 0x0000FFFFu;"
    , "inline constexpr std::uint32_t kD3dbcTokenCommentOpcode = 0xFFFEu;"
    , "inline constexpr std::uint32_t kD3dbcTokenRunawaySentinel = 0xFFFFFFFFu;"
    , "inline constexpr std::uint32_t kD3dbcImplicitVs11AddrXToken = 0xB0000000u;"
    , ""
    , "enum class D3dbcTokenClass : std::uint8_t {"
    , "  EndToken = 0u,"
    , "  Comment = 1u,"
    , "  RunawaySentinel = 2u,"
    , "  Regular = 3u,"
    , "};"
    , ""
    , "struct D3dbcClassifiedToken {"
    , "  D3dbcTokenClass kind = D3dbcTokenClass::Regular;"
    , "  std::uint32_t commentPayloadWords = 0u;"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbcTexSample.validateD3dbcVersionHeader
        as "validateD3dbcVersionHeader"
        (token : "std::uint32_t", expectVertex : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbcTexSample.classifyD3dbcTokenFlat
        as "classifyD3dbcToken"
        (word : "std::uint32_t") -> "D3dbcClassifiedToken"
        ctors (Dxmt9Semantics.D3dbcTexSample.D3dbcTokenClass.endToken => "D3dbcTokenClass::EndToken",
               Dxmt9Semantics.D3dbcTexSample.D3dbcTokenClass.comment => "D3dbcTokenClass::Comment",
               Dxmt9Semantics.D3dbcTexSample.D3dbcTokenClass.runawaySentinel => "D3dbcTokenClass::RunawaySentinel",
               Dxmt9Semantics.D3dbcTexSample.D3dbcTokenClass.regular => "D3dbcTokenClass::Regular")
        structs (Dxmt9Semantics.D3dbcTexSample.D3dbcClassifiedTokenFlat.mk => "D3dbcClassifiedToken"
                   ["D3dbcTokenClass", "std::uint32_t"])
    , ""
    , "enum class D3dbcStrictRegKind : std::uint8_t {"
    , "  Temp = 0u,"
    , "  ConstFloat = 1u,"
    , "  ConstInt = 2u,"
    , "  ConstBool = 3u,"
    , "  Sampler = 4u,"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbcTexSample.strictRegMaxCount
        as "strictRegMaxCount" (kind : "D3dbcStrictRegKind") -> "std::uint32_t"
        ctors (Dxmt9Semantics.D3dbcTexSample.StrictRegKind.temp => "D3dbcStrictRegKind::Temp",
               Dxmt9Semantics.D3dbcTexSample.StrictRegKind.constFloat => "D3dbcStrictRegKind::ConstFloat",
               Dxmt9Semantics.D3dbcTexSample.StrictRegKind.constInt => "D3dbcStrictRegKind::ConstInt",
               Dxmt9Semantics.D3dbcTexSample.StrictRegKind.constBool => "D3dbcStrictRegKind::ConstBool",
               Dxmt9Semantics.D3dbcTexSample.StrictRegKind.sampler => "D3dbcStrictRegKind::Sampler")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbcTexSample.validateStrictRegIndex
        as "validateStrictRegIndex"
        (kind : "D3dbcStrictRegKind", index : "std::uint32_t") -> "bool"
        using (Dxmt9Semantics.D3dbcTexSample.strictRegMaxCount => "strictRegMaxCount")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbc.d3dbcIsSupportedDeclUsage
        as "d3dbcIsSupportedDeclUsage" (usage : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbc.d3dbcIsSupportedDeclMethod
        as "d3dbcIsSupportedDeclMethod" (method : "std::uint32_t") -> "bool"
    , ""
    , "// ============================================================================"
    , "// R-VERIF-26.5: Single-Source D3DBC Instruction Framing & Relative Addressing"
    , "// ============================================================================"
    , ""
    , "[[nodiscard]] inline constexpr std::optional<std::uint32_t> d3dbcFixedOperandCount("
    , "    std::uint32_t opcode) noexcept {"
    , "  switch (opcode) {"
    ] ++ fixedCases ++
    [ "    default:"
    , "      return std::nullopt;"
    , "  }"
    , "}"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbc.d3dbcLegacyPixelOperandCount
        as "d3dbcLegacyPixelOperandCount"
        (opcode : "std::uint32_t", isVertex : "bool", major : "std::uint32_t",
         minor : "std::uint32_t") -> "std::optional<std::uint32_t>"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbc.d3dbcHasExplicitRelAddrToken
        as "d3dbcHasExplicitRelAddrToken" (major : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbc.d3dbcOperandIsRegister
        as "d3dbcOperandIsRegister"
        (opcode : "std::uint32_t", operandIdx : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbc.d3dbcResolveLogicalOperandCount
        as "d3dbcResolveLogicalOperandCount"
        (opcode : "std::uint32_t", isVertex : "bool", major : "std::uint32_t",
         minor : "std::uint32_t", encodedInstLen : "std::uint32_t") -> "std::optional<std::uint32_t>"
        using (Dxmt9Semantics.D3dbc.d3dbcLegacyPixelOperandCount => "d3dbcLegacyPixelOperandCount",
               Dxmt9Semantics.D3dbc.d3dbcFixedOperandCount => "d3dbcFixedOperandCount")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbc.d3dbcResolveLogicalOperandCountEx
        as "d3dbcResolveLogicalOperandCountEx"
        (opcode : "std::uint32_t", isVertex : "bool", major : "std::uint32_t",
         minor : "std::uint32_t", encodedInstLen : "std::uint32_t",
         predicated : "bool") -> "std::optional<std::uint32_t>"
        using (Dxmt9Semantics.D3dbc.d3dbcResolveLogicalOperandCount => "d3dbcResolveLogicalOperandCount")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbc.d3dbcUsesSm2WordBudget
        as "d3dbcUsesSm2WordBudget"
        (major : "std::uint32_t", encodedInstLen : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbc.d3dbcResolveStreamSkipWords
        as "d3dbcResolveStreamSkipWords"
        (opcode : "std::uint32_t", isVertex : "bool", major : "std::uint32_t",
         minor : "std::uint32_t", encodedInstLen : "std::uint32_t") -> "std::uint32_t"
        using (Dxmt9Semantics.D3dbc.d3dbcLegacyPixelOperandCount => "d3dbcLegacyPixelOperandCount",
               Dxmt9Semantics.D3dbc.d3dbcFixedOperandCount => "d3dbcFixedOperandCount")
    , ""
    , "// Proved operand-skip count after a regular D3DBC instruction token during"
    , "// bounded END scan (D3dbcTexSampleSemantics.lean, F-SHADER-2.1)."
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbcTexSample.d3dbcScanSkipAfterRegularToken
        as "d3dbcScanSkipAfterRegularToken"
        (token : "std::uint32_t", isVertex : "bool", major : "std::uint32_t",
         minor : "std::uint32_t") -> "std::uint32_t"
        using (Dxmt9Semantics.D3dbc.d3dbcResolveStreamSkipWords => "d3dbcResolveStreamSkipWords")
    , ""
    , "// ============================================================================"
    , "// F-SHADER-5.1: Tight-Coupled D3DBC Token, Register-Kind & Opcode SSOT"
    , "// ============================================================================"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbc.d3dbcDecodeRegisterType
        as "d3dbcDecodeRegisterType" (tok : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbc.d3dbcDecodeRegisterIndex
        as "d3dbcDecodeRegisterIndex" (tok : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbc.d3dbcDecodeSwizzleLane
        as "d3dbcDecodeSwizzleLane"
        (tok : "std::uint32_t", lane : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbc.d3dbcDecodeSourceModifier
        as "d3dbcDecodeSourceModifier" (tok : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbc.d3dbcDecodeDestModifier
        as "d3dbcDecodeDestModifier" (tok : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbc.d3dbcDecodeWriteMask
        as "d3dbcDecodeWriteMask" (tok : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbc.d3dbcHasRelAddrBit
        as "d3dbcHasRelAddrBit" (tok : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbc.d3dbcDecodeVersionSupported
        as "d3dbcDecodeVersionSupported"
        (isVertex : "bool", major : "std::uint32_t", minor : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbc.d3dbcDecodeRegisterKindOrd
        as "d3dbcDecodeRegisterKindOrd"
        (rawType : "std::uint32_t", isVertex : "bool") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbc.d3dbcOpcodeWritesFirstOperand
        as "d3dbcOpcodeWritesFirstOperand" (opcode : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbc.d3dbcMatrixConstantRows
        as "d3dbcMatrixConstantRows" (opcode : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbc.d3dbcIsTextureSampleOpcode
        as "d3dbcIsTextureSampleOpcode" (opcode : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbc.d3dbcIsLegacyTextureSampleOpcode
        as "d3dbcIsLegacyTextureSampleOpcode" (opcode : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbc.d3dbcDecodeDclTextureTypeOrd
        as "d3dbcDecodeDclTextureTypeOrd" (token : "std::uint32_t") -> "std::uint32_t"
    , ""
    , "}  // namespace dxmt9::d3d9::generated"
    ]

-- ============================================================================
-- W1.3 / W1.4: Chunk Geometry & Monotonic Ring Cursor Kernels (SSOT)
-- ============================================================================

def emitChunkLayoutTablesHeader : String :=
  joinLines <|
    banner "formal/lean/Dxmt9Wire/ChunkValidateV2.lean & Dxmt9Rings/UploadRing.lean" ++
    [ ""
    , "#include <cstdint>"
    , ""
    , "namespace dxmt9::d3d9::generated {"
    , ""
    , "inline constexpr std::uint64_t kPayloadFirstArenaOffset = 64ull;"
    , ""
    , dxmt9_cpp_fn% Dxmt9Wire.validateContiguousGeomU64
        as "validateContiguousChunkGeometry"
        (blobSize : "std::uint64_t", recOff : "std::uint64_t",
         hdlOff : "std::uint64_t", payOff : "std::uint64_t",
         recCount : "std::uint32_t", hdlCount : "std::uint32_t",
         paySize : "std::uint32_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Wire.validatePayloadFirstGeomU64
        as "validatePayloadFirstChunkGeometry"
        (blobSize : "std::uint64_t", recOff : "std::uint64_t",
         hdlOff : "std::uint64_t", payOff : "std::uint64_t",
         recCount : "std::uint32_t", hdlCount : "std::uint32_t",
         paySize : "std::uint32_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Wire.validateRecordSliceU64
        as "validateRecordSlice"
        (payloadArenaBytes : "std::uint64_t", handleCount : "std::uint64_t",
         payloadOffset : "std::uint64_t", payloadSize : "std::uint64_t",
         firstHandle : "std::uint64_t", handleCountRec : "std::uint64_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Wire.validateSectionSliceU64
        as "validateSectionSlice"
        (recordPayloadSize : "std::uint64_t", sectionTableOffset : "std::uint64_t",
         sectionCount : "std::uint64_t", sectionPayloadOffset : "std::uint64_t",
         elementSize : "std::uint64_t", count : "std::uint64_t",
         payloadOffset : "std::uint64_t", byteSize : "std::uint64_t",
         extraHeaderBytes : "std::uint64_t") -> "bool"
        wide64
    , ""
    , "struct RingReserveResult {"
    , "  bool ok = false;"
    , "  std::uint64_t cursor = 0u;"
    , "  std::uint32_t physOffset = 0u;"
    , "  std::uint64_t nextCursor = 0u;"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.UploadRing.tryReserveMonotonicChecked
        as "tryReserveMonotonicRing"
        (writeCursor : "std::uint64_t", completedCursor : "std::uint64_t",
         capacity : "std::uint64_t", allocSize : "std::uint64_t") -> "RingReserveResult"
        structs (Dxmt9Rings.UploadRing.RingReserveResult.mk => "RingReserveResult" ["bool", "std::uint64_t", "std::uint32_t", "std::uint64_t"])
        wide64
    , ""
    , "// ============================================================================"
    , "// R-VERIF-10: CommandRing, UmaConstRing & Direct-Ring Retirement Kernels"
    , "// ============================================================================"
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.CommandRing.canPublishSharedCommandSlot
        as "canPublishSharedCommandSlot"
        (failStop : "std::uint32_t", slotCount : "std::uint32_t",
         slotState : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.CommandRing.stepPrefixGpuIdleStreak
        as "stepPrefixGpuIdleStreak"
        (streak : "std::uint32_t", prevSubmittedPresent : "std::uint64_t",
         completedPresent : "std::uint64_t") -> "std::uint32_t"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.CommandRing.shouldPublishCommandPrefix
        as "shouldPublishCommandPrefix"
        (firstWriter : "bool", records : "std::uint32_t",
         grouped : "bool", sleeping : "bool", failed : "bool",
         producer : "std::uint64_t", consumer : "std::uint64_t",
         submittedPresent : "std::uint64_t", completedPresent : "std::uint64_t",
         cpuIdleStreak : "std::uint32_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.UmaConstRing.capacityValid
        as "umaConstRingCapacityValid"
        (cap : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.UmaConstRing.bankCount
        as "umaBankCount"
        (stage : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.UmaConstRing.bankStartReg
        as "umaBankStartReg"
        (stage : "std::uint32_t", bank : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.UmaConstRing.bankRegCount
        as "umaBankRegCount"
        (stage : "std::uint32_t", bank : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.UmaConstRing.bankForReg
        as "umaBankForReg"
        (stage : "std::uint32_t", reg : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.UmaConstRing.bankValid
        as "umaBankValid"
        (stage : "std::uint32_t", bank : "std::uint32_t",
         regCount : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.UmaConstRing.shouldPromoteStaticUmaBank
        as "shouldPromoteStaticUmaBank"
        (highWaterCursor : "std::uint64_t", bankCursor : "std::uint64_t",
         capacity : "std::uint32_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.UmaConstRing.umaUpFitsFlat
        as "umaUpFits"
        (span : "std::uint32_t", cursor : "std::uint64_t",
         cap : "std::uint32_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.UmaConstRing.umaUpLiveFlat
        as "umaUpLive"
        (span : "std::uint32_t", cursor : "std::uint64_t",
         cap : "std::uint32_t", completed : "std::uint64_t",
         published : "std::uint64_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.RenameRing.isDirectRingRetiredSlab
        as "isDirectRingRetiredSlab"
        (activeIdx : "std::uint32_t", slotIdx : "std::uint32_t",
         direct : "bool", lastUse : "std::uint64_t",
         completed : "std::uint64_t") -> "bool"
        wide64
    , ""
    , "}  // namespace dxmt9::d3d9::generated"
    ]

end Dxmt9Semantics.Codegen
