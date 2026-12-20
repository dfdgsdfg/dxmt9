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
  joinLines <|
    banner "formal/lean/Dxmt9Semantics/ConfigPrecedenceSemantics.lean (F-CFG-1.1..1.2)" ++
    [ ""
    , "#include <cstdint>"
    , "#include <optional>"
    , "#include <string_view>"
    , ""
    , "namespace dxmt9::util::generated {"
    , ""
    , "enum class ConfigKeyNamespace : std::uint8_t {"
    , "  D3d9 = 0u,"
    , "  Dxmt9 = 1u,"
    , "  DxmtExcluded = 2u,"
    , "  Unknown = 3u,"
    , "};"
    , ""
    , "[[nodiscard]] inline constexpr ConfigKeyNamespace classifyConfigKeyNamespace("
    , "    std::string_view lowerKey) noexcept {"
    , "  if (lowerKey.starts_with(\"d3d9.\")) return ConfigKeyNamespace::D3d9;"
    , "  if (lowerKey.starts_with(\"dxmt9.\")) return ConfigKeyNamespace::Dxmt9;"
    , "  if (lowerKey.starts_with(\"dxmt.\")) return ConfigKeyNamespace::DxmtExcluded;"
    , "  return ConfigKeyNamespace::Unknown;"
    , "}"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ConfigPrecedence.isAcceptedNamespace
        as "isAcceptedConfigNamespace" (ns : "ConfigKeyNamespace") -> "bool"
        ctors (Dxmt9Semantics.ConfigPrecedence.KeyNamespace.d3d9 => "ConfigKeyNamespace::D3d9",
               Dxmt9Semantics.ConfigPrecedence.KeyNamespace.dxmt9 => "ConfigKeyNamespace::Dxmt9",
               Dxmt9Semantics.ConfigPrecedence.KeyNamespace.dxmtExcluded => "ConfigKeyNamespace::DxmtExcluded",
               Dxmt9Semantics.ConfigPrecedence.KeyNamespace.unknown => "ConfigKeyNamespace::Unknown")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ConfigPrecedence.isValidPresentInterval
        as "isValidPresentInterval" (value : "std::int64_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ConfigPrecedence.isValidMaxFrameRate
        as "isValidMaxFrameRate" (value : "std::uint64_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ConfigPrecedence.isValidMaxFrameLatency
        as "isValidMaxFrameLatency" (value : "std::uint64_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ConfigPrecedence.isValidShaderModel
        as "isValidShaderModel" (value : "std::uint64_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ConfigPrecedence.clampHdrPaperWhiteNits
        as "clampHdrPaperWhiteNits" (value : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ConfigPrecedence.clampHdrMaxNits
        as "clampHdrMaxNits" (value : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ConfigPrecedence.isValidPresentClockMilli
        as "isValidPresentClockMilli" (value : "std::uint32_t") -> "bool"
    , ""
    , "// ============================================================================"
    , "// F-CFG-1.3 / F-CORE-5.1..5.3 / F-BACK-7.1: App Detection & Compat Guards"
    , "// ============================================================================"
    , ""
    , "enum class AppProfileId : std::uint8_t {"
    , "  None = 0u,"
    , "  GtaSa = 1u,"
    , "  Wow = 2u,"
    , "  GtaIv = 3u,"
    , "  Csgo = 4u,"
    , "  Left4Dead = 5u,"
    , "  Halo2 = 6u,"
    , "  Oblivion = 7u,"
    , "  Fallout3 = 8u,"
    , "  FalloutNv = 9u,"
    , "  Postal2 = 10u,"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ConfigPrecedence.resolveAppProfilePriority
        as "resolveAppProfilePriority"
        (explicitDisable : "bool", explicitId : "AppProfileId", steamId : "AppProfileId",
         exeId : "AppProfileId", cmdId : "AppProfileId", markerId : "AppProfileId",
         parentId : "AppProfileId") -> "AppProfileId"
        ctors (Dxmt9Semantics.ConfigPrecedence.AppProfileId.none => "AppProfileId::None",
               Dxmt9Semantics.ConfigPrecedence.AppProfileId.gtaSa => "AppProfileId::GtaSa",
               Dxmt9Semantics.ConfigPrecedence.AppProfileId.wow => "AppProfileId::Wow",
               Dxmt9Semantics.ConfigPrecedence.AppProfileId.gtaIv => "AppProfileId::GtaIv",
               Dxmt9Semantics.ConfigPrecedence.AppProfileId.csgo => "AppProfileId::Csgo",
               Dxmt9Semantics.ConfigPrecedence.AppProfileId.left4dead => "AppProfileId::Left4Dead",
               Dxmt9Semantics.ConfigPrecedence.AppProfileId.halo2 => "AppProfileId::Halo2",
               Dxmt9Semantics.ConfigPrecedence.AppProfileId.oblivion => "AppProfileId::Oblivion",
               Dxmt9Semantics.ConfigPrecedence.AppProfileId.fallout3 => "AppProfileId::Fallout3",
               Dxmt9Semantics.ConfigPrecedence.AppProfileId.falloutnv => "AppProfileId::FalloutNv",
               Dxmt9Semantics.ConfigPrecedence.AppProfileId.postal2 => "AppProfileId::Postal2")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ConfigPrecedence.effectiveBufferLockSize
        as "effectiveBufferLockSize"
        (descSize : "std::uint32_t", offset : "std::uint32_t", reqSize : "std::uint32_t",
         ignoreLockBounds : "bool") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ConfigPrecedence.usesDrawTimeUpload
        as "usesDrawTimeUpload"
        (enabled : "bool", isDynamic : "bool", isWriteOnly : "bool",
         isShared : "bool") -> "bool"
    , ""
    , "enum class DepthAliasBucket : std::uint8_t {"
    , "  None = 0u,"
    , "  Depth16 = 1u,"
    , "  Depth24Or32 = 2u,"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ConfigPrecedence.classifyDepthAliasBucket
        as "classifyDepthAliasBucket"
        (enabled : "bool", isDepthStencil : "bool", isShared : "bool",
         sampleCount : "std::uint32_t", mipLevels : "std::uint32_t",
         is16BitDepth : "bool") -> "DepthAliasBucket"
        ctors (Dxmt9Semantics.ConfigPrecedence.DepthAliasBucket.none => "DepthAliasBucket::None",
               Dxmt9Semantics.ConfigPrecedence.DepthAliasBucket.depth16 => "DepthAliasBucket::Depth16",
               Dxmt9Semantics.ConfigPrecedence.DepthAliasBucket.depth24Or32 => "DepthAliasBucket::Depth24Or32")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ConfigPrecedence.isValidMaxDisplayResolutions
        as "isValidMaxDisplayResolutions" (value : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ConfigPrecedence.effectiveDisplayModeLimit
        as "effectiveDisplayModeLimit"
        (totalCount : "std::uint32_t", maxResolutions : "std::uint32_t") -> "std::uint32_t"
    , ""
    , "// ============================================================================"
    , "// F-CFG-1.4: DXVK D3D9 Compatibility Policy Predicates"
    , "// ============================================================================"
    , ""
    , "enum class FloatEmulationMode : std::uint8_t {"
    , "  Auto = 0u,"
    , "  Strict = 1u,"
    , "  Off = 2u,"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ConfigPrecedence.usesStrictFloatEmulation
        as "usesStrictFloatEmulation" (mode : "FloatEmulationMode") -> "bool"
        ctors (Dxmt9Semantics.ConfigPrecedence.FloatEmulationMode.auto => "FloatEmulationMode::Auto",
               Dxmt9Semantics.ConfigPrecedence.FloatEmulationMode.strict => "FloatEmulationMode::Strict",
               Dxmt9Semantics.ConfigPrecedence.FloatEmulationMode.off => "FloatEmulationMode::Off")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ConfigPrecedence.viewportCoversAttachment
        as "viewportCoversAttachment"
        (vpX : "std::uint32_t", vpY : "std::uint32_t", vpW : "std::uint32_t",
         vpH : "std::uint32_t", surfW : "std::uint32_t", surfH : "std::uint32_t",
         lenientClear : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ConfigPrecedence.resetBlockedWithPolicy
        as "resetBlockedWithPolicy"
        (isEx : "bool", poolDefaultCount : "std::uint64_t",
         countLosableResources : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ConfigPrecedence.effectiveBufferLockFlags
        as "effectiveBufferLockFlags"
        (rawFlags : "std::uint32_t", allowDiscard : "bool") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ConfigPrecedence.effectiveModeCapWithCompat
        as "effectiveModeCapWithCompat"
        (maxDisplayResolutions : "std::uint32_t", modeCountCompat : "bool") -> "std::uint32_t"
    , ""
    , "template <typename T>"
    , "[[nodiscard]] inline constexpr T resolveFiveTierOption("
    , "    T defaultVal, std::optional<T> builtIn, std::optional<T> confGlobal,"
    , "    std::optional<T> confApp, std::optional<T> inlineCfg,"
    , "    std::optional<T> envOverride) noexcept {"
    , "  if (envOverride.has_value()) return *envOverride;"
    , "  if (inlineCfg.has_value()) return *inlineCfg;"
    , "  if (confApp.has_value()) return *confApp;"
    , "  if (confGlobal.has_value()) return *confGlobal;"
    , "  if (builtIn.has_value()) return *builtIn;"
    , "  return defaultVal;"
    , "}"
    , ""
    , "// ============================================================================"
    , "// F-CORE-3.3: GetAvailableTextureMem Monotone Non-Wrapping VRAM Conservation"
    , "// ============================================================================"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ComOwnershipVram.clampVramMiB
        as "clampAvailableVramMiB" (maxAvailableMemoryMiB : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ComOwnershipVram.computeAvailableTextureMem
        as "computeAvailableTextureMem"
        (maxAvailableMemoryMiB : "std::uint32_t", usedBytes : "std::uint64_t") -> "std::uint32_t"
        using (Dxmt9Semantics.ComOwnershipVram.clampVramMiB => "clampAvailableVramMiB")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ComOwnershipVram.allowsDefaultPoolVidmemAlloc
        as "allowsDefaultPoolVidmemAlloc"
        (extended : "bool", isDefaultPool : "bool", maxAvailableMemoryMiB : "std::uint32_t",
         usedBytes : "std::uint64_t", allocBytes : "std::uint64_t") -> "bool"
        using (Dxmt9Semantics.ComOwnershipVram.computeAvailableTextureMem => "computeAvailableTextureMem")
    , ""
    , "}  // namespace dxmt9::util::generated"
    ]

end Dxmt9Semantics.Codegen
