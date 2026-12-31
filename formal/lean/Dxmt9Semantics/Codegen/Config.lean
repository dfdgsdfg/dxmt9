import Dxmt9Semantics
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

namespace Dxmt9Semantics.Codegen

-- ============================================================================
-- Target 13: `src/util/config/generated/dxmt9_config_policy_tables.generated.hpp`
-- ============================================================================

def emitConfigPolicyTablesHeader : String :=
  dxmt9_cpp_header%
    namespace "dxmt9::util::generated"
    source "formal/lean/Dxmt9Semantics/ConfigPrecedenceSemantics.lean (F-CFG-1.1..1.2)"
    {
      export_enum Dxmt9Semantics.ConfigPrecedence.KeyNamespace as "ConfigKeyNamespace"
      verbatim "[[nodiscard]] inline constexpr ConfigKeyNamespace classifyConfigKeyNamespace(\n    std::string_view lowerKey) noexcept {\n  if (lowerKey.starts_with(\"d3d9.\")) return ConfigKeyNamespace::D3d9;\n  if (lowerKey.starts_with(\"dxmt9.\")) return ConfigKeyNamespace::Dxmt9;\n  if (lowerKey.starts_with(\"dxmt.\")) return ConfigKeyNamespace::DxmtExcluded;\n  return ConfigKeyNamespace::Unknown;\n}"
      export_fn Dxmt9Semantics.ConfigPrecedence.isAcceptedNamespace
        as "isAcceptedConfigNamespace" (ns : "ConfigKeyNamespace") -> "bool"
      export_fn Dxmt9Semantics.ConfigPrecedence.isValidPresentInterval
        as "isValidPresentInterval" (value : "std::int64_t") -> "bool"
      export_fn Dxmt9Semantics.ConfigPrecedence.isValidMaxFrameRate
        as "isValidMaxFrameRate" (value : "std::uint64_t") -> "bool"
      export_fn Dxmt9Semantics.ConfigPrecedence.isValidMaxFrameLatency
        as "isValidMaxFrameLatency" (value : "std::uint64_t") -> "bool"
      export_fn Dxmt9Semantics.ConfigPrecedence.isValidShaderModel
        as "isValidShaderModel" (value : "std::uint64_t") -> "bool"
      export_fn Dxmt9Semantics.ConfigPrecedence.clampHdrPaperWhiteNits
        as "clampHdrPaperWhiteNits" (value : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.ConfigPrecedence.clampHdrMaxNits
        as "clampHdrMaxNits" (value : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.ConfigPrecedence.isValidPresentClockMilli
        as "isValidPresentClockMilli" (value : "std::uint32_t") -> "bool"

      heading "F-CFG-1.3 / F-CORE-5.1..5.3 / F-BACK-7.1: App Detection & Compat Guards"
      export_enum Dxmt9Semantics.ConfigPrecedence.AppProfileId as "AppProfileId"
        renames (Dxmt9Semantics.ConfigPrecedence.AppProfileId.left4dead => "Left4Dead",
                 Dxmt9Semantics.ConfigPrecedence.AppProfileId.falloutnv => "FalloutNv")
      export_fn Dxmt9Semantics.ConfigPrecedence.resolveAppProfilePriority
        as "resolveAppProfilePriority"
        (explicitDisable : "bool", explicitId : "AppProfileId", steamId : "AppProfileId",
         exeId : "AppProfileId", cmdId : "AppProfileId", markerId : "AppProfileId",
         parentId : "AppProfileId") -> "AppProfileId"
      export_fn Dxmt9Semantics.ConfigPrecedence.effectiveBufferLockSize
        as "effectiveBufferLockSize"
        (descSize : "std::uint32_t", offset : "std::uint32_t", reqSize : "std::uint32_t",
         ignoreLockBounds : "bool") -> "std::uint32_t"
      export_fn Dxmt9Semantics.ConfigPrecedence.usesDrawTimeUpload
        as "usesDrawTimeUpload"
        (enabled : "bool", isDynamic : "bool", isWriteOnly : "bool",
         isShared : "bool") -> "bool"
      export_enum Dxmt9Semantics.ConfigPrecedence.DepthAliasBucket as "DepthAliasBucket"
      export_fn Dxmt9Semantics.ConfigPrecedence.classifyDepthAliasBucket
        as "classifyDepthAliasBucket"
        (enabled : "bool", isDepthStencil : "bool", isShared : "bool",
         sampleCount : "std::uint32_t", mipLevels : "std::uint32_t",
         is16BitDepth : "bool") -> "DepthAliasBucket"
      export_fn Dxmt9Semantics.ConfigPrecedence.isValidMaxDisplayResolutions
        as "isValidMaxDisplayResolutions" (value : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.ConfigPrecedence.effectiveDisplayModeLimit
        as "effectiveDisplayModeLimit"
        (totalCount : "std::uint32_t", maxResolutions : "std::uint32_t") -> "std::uint32_t"

      heading "F-CFG-1.4: DXVK D3D9 Compatibility Policy Predicates"
      export_enum Dxmt9Semantics.ConfigPrecedence.FloatEmulationMode as "FloatEmulationMode"
      export_fn Dxmt9Semantics.ConfigPrecedence.usesStrictFloatEmulation
        as "usesStrictFloatEmulation" (mode : "FloatEmulationMode") -> "bool"
      export_fn Dxmt9Semantics.ConfigPrecedence.viewportCoversAttachment
        as "viewportCoversAttachment"
        (vpX : "std::uint32_t", vpY : "std::uint32_t", vpW : "std::uint32_t",
         vpH : "std::uint32_t", surfW : "std::uint32_t", surfH : "std::uint32_t",
         lenientClear : "bool") -> "bool"
      export_fn Dxmt9Semantics.ConfigPrecedence.resetBlockedWithPolicy
        as "resetBlockedWithPolicy"
        (isEx : "bool", poolDefaultCount : "std::uint64_t",
         countLosableResources : "bool") -> "bool"
      export_fn Dxmt9Semantics.ConfigPrecedence.effectiveBufferLockFlags
        as "effectiveBufferLockFlags"
        (rawFlags : "std::uint32_t", allowDiscard : "bool") -> "std::uint32_t"
      export_fn Dxmt9Semantics.ConfigPrecedence.effectiveModeCapWithCompat
        as "effectiveModeCapWithCompat"
        (maxDisplayResolutions : "std::uint32_t", modeCountCompat : "bool") -> "std::uint32_t"
      verbatim "template <typename T>\n[[nodiscard]] inline constexpr T resolveFiveTierOption(\n    T defaultVal, std::optional<T> builtIn, std::optional<T> confGlobal,\n    std::optional<T> confApp, std::optional<T> inlineCfg,\n    std::optional<T> envOverride) noexcept {\n  if (envOverride.has_value()) return *envOverride;\n  if (inlineCfg.has_value()) return *inlineCfg;\n  if (confApp.has_value()) return *confApp;\n  if (confGlobal.has_value()) return *confGlobal;\n  if (builtIn.has_value()) return *builtIn;\n  return defaultVal;\n}"

      heading "F-CORE-3.3: GetAvailableTextureMem Monotone Non-Wrapping VRAM Conservation"
      export_fn Dxmt9Semantics.ComOwnershipVram.clampVramMiB
        as "clampAvailableVramMiB" (maxAvailableMemoryMiB : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.ComOwnershipVram.computeAvailableTextureMem
        as "computeAvailableTextureMem"
        (maxAvailableMemoryMiB : "std::uint32_t", usedBytes : "std::uint64_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.ComOwnershipVram.allowsDefaultPoolVidmemAlloc
        as "allowsDefaultPoolVidmemAlloc"
        (extended : "bool", isDefaultPool : "bool", maxAvailableMemoryMiB : "std::uint32_t",
         usedBytes : "std::uint64_t", allocBytes : "std::uint64_t") -> "bool"
    }

end Dxmt9Semantics.Codegen
