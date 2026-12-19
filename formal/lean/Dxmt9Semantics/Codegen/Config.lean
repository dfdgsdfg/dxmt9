import Dxmt9Semantics
import Dxmt9Semantics.Codegen.Common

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
    , "[[nodiscard]] inline constexpr bool isAcceptedConfigNamespace(ConfigKeyNamespace ns) noexcept {"
    , "  return ns == ConfigKeyNamespace::D3d9 || ns == ConfigKeyNamespace::Dxmt9;"
    , "}"
    , ""
    , "[[nodiscard]] inline constexpr bool isValidPresentInterval(std::int64_t value) noexcept {"
    , "  return value >= -1 && value <= 4;"
    , "}"
    , ""
    , "[[nodiscard]] inline constexpr bool isValidMaxFrameRate(std::uint64_t value) noexcept {"
    , "  return value <= 10000u;"
    , "}"
    , ""
    , "[[nodiscard]] inline constexpr bool isValidMaxFrameLatency(std::uint64_t value) noexcept {"
    , "  return value <= 16u;"
    , "}"
    , ""
    , "[[nodiscard]] inline constexpr bool isValidShaderModel(std::uint64_t value) noexcept {"
    , "  return value <= 3u;"
    , "}"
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
    , "[[nodiscard]] inline constexpr std::uint32_t clampAvailableVramMiB("
    , "    std::uint32_t maxAvailableMemoryMiB) noexcept {"
    , "  if (maxAvailableMemoryMiB < 64u) return 64u;"
    , "  if (maxAvailableMemoryMiB > 4095u) return 4095u;"
    , "  return maxAvailableMemoryMiB;"
    , "}"
    , ""
    , "[[nodiscard]] inline constexpr std::uint32_t computeAvailableTextureMem("
    , "    std::uint32_t maxAvailableMemoryMiB, std::uint64_t usedBytes) noexcept {"
    , "  const std::uint64_t ceiling ="
    , "      static_cast<std::uint64_t>(clampAvailableVramMiB(maxAvailableMemoryMiB)) * 1048576ull;"
    , "  if (usedBytes >= ceiling) return 0u;"
    , "  return static_cast<std::uint32_t>(ceiling - usedBytes);"
    , "}"
    , ""
    , "}  // namespace dxmt9::util::generated"
    ]

end Dxmt9Semantics.Codegen
