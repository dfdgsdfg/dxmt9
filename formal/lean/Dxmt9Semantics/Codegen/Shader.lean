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
-- Target 3: `src/dxmt9/shader/dxmt9_sm3_varying_tables.generated.hpp`
-- ============================================================================

private def sm3KindCpp : Sm3VaryingKind → String
  | .position0 => "Sm3VaryingKind::Position0"
  | .pointSize0 => "Sm3VaryingKind::PointSize0"
  | .color0 => "Sm3VaryingKind::Color0"
  | .color1 => "Sm3VaryingKind::Color1"
  | .texcoord => "Sm3VaryingKind::Texcoord"
  | .fog0 => "Sm3VaryingKind::Fog0"
  | .extra => "Sm3VaryingKind::Extra"

def emitSm3VaryingHeader : String :=
  let kindRows : List String :=
    (List.range 14).map fun u =>
      let cols := (List.range 16).map fun i => sm3KindCpp (classifySm3Varying u i)
      s!"    \{\{{String.intercalate ", " cols}}},"
  let tcLocns : String :=
    String.intercalate ", " ((List.range 16).map fun i => s!"{texcoordLocn i}u")
  let extraLocns : String :=
    String.intercalate ", " ((List.range 10).map fun i => s!"{extraVaryingLocn i}u")
  let alphaRows : List String :=
    [false, true].map fun en =>
      let cols := (List.range 10).map fun fn => s!"{resolveFragmentAlphaTestMode en fn}u"
      s!"    \{\{{String.intercalate ", " cols}}},"
  let fogRows : List String :=
    (List.range 5).map fun mode =>
      let c0 := encodeFogConfig (mode, 0)
      let c1 := encodeFogConfig (mode, 1)
      s!"    \{\{{c0}u, {c1}u}},"
  joinLines <|
    banner "formal/lean/Dxmt9Semantics/ShaderSemantics.lean (R-VERIF-19.4, R-VERIF-19.5)" ++
    [ ""
    , "#include <array>"
    , "#include <cstdint>"
    , "#include <variant>"
    , ""
    , "namespace dxmt9::shaders::generated {"
    , ""
    , "inline constexpr std::uint32_t kSm3MaxUsageCount = 14u;"
    , "inline constexpr std::uint32_t kSm3MaxUsageIndexCount = 16u;"
    , ""
    , "enum class Sm3VaryingKind : std::uint8_t {"
    , "  Position0 = 0u,"
    , "  PointSize0 = 1u,"
    , "  Color0 = 2u,"
    , "  Color1 = 3u,"
    , "  Texcoord = 4u,"
    , "  Fog0 = 5u,"
    , "  Extra = 6u,"
    , "};"
    , ""
    , "// Tier-2 closed sum type for resolved SM3.0 varying bindings."
    , "// Makes illegal states (e.g. Fallback with a Metal locn) unrepresentable."
    , "struct Sm3SystemPosition {};"
    , "struct Sm3SystemPointSize {};"
    , "struct Sm3LocnFloat4 {"
    , "  std::uint32_t locn = 0u;"
    , "  int extraSlot = -1;"
    , "};"
    , "struct Sm3LocnScalarF32 {"
    , "  std::uint32_t locn = 0u;"
    , "};"
    , "struct Sm3FallbackOne {};"
    , "struct Sm3FallbackZero {};"
    , "struct Sm3FallbackTexDefault {};"
    , ""
    , "using Sm3ResolvedVarying = std::variant<Sm3SystemPosition, Sm3SystemPointSize, Sm3LocnFloat4,"
    , "                                        Sm3LocnScalarF32, Sm3FallbackOne, Sm3FallbackZero,"
    , "                                        Sm3FallbackTexDefault>;"
    , ""
    , "// Complete Fin 14 x Fin 16 (224-entry) SM3.0 (D3DDECLUSAGE, usageIndex)"
    , "// varying classification table proved in ShaderSemantics.lean."
    , "inline constexpr std::array<std::array<Sm3VaryingKind, 16>, 14> kSm3VaryingKindTable = {{"
    ] ++ kindRows ++
    [ "}};"
    , ""
    , "inline constexpr std::array<std::uint32_t, 16> kTexcoordLocationTable = {{"
    , s!"    {tcLocns}"
    , "}};"
    , ""
    , "inline constexpr std::array<std::uint32_t, 10> kExtraVaryingLocationTable = {{"
    , s!"    {extraLocns}"
    , "}};"
    , ""
    , "// Encoded fragment alpha-test mode table [enabled ? 1 : 0][func] (R-VERIF-19.4)."
    , "inline constexpr std::array<std::array<std::uint8_t, 10>, 2> kAlphaTestModeTable = {{"
    ] ++ alphaRows ++
    [ "}};"
    , ""
    , "// Encoded FFP fog config table [fogMode][fogSource != 0] (R-VERIF-19.4)."
    , "inline constexpr std::array<std::array<std::uint8_t, 2>, 5> kFogConfigTable = {{"
    ] ++ fogRows ++
    [ "}};"
    , ""
    , "}  // namespace dxmt9::shaders::generated"
    ]


-- ============================================================================
-- Target 5: `src/dxmt9/shader/generated/dxmt9_shader_semantics_tables.generated.hpp`
-- ============================================================================

private def metalVtxFmtId : MetalVertexFormat → Nat
  | .invalid => 0
  | .float => 1
  | .float2 => 2
  | .float3 => 3
  | .float4 => 4
  | .uchar4NormalizedBGRA => 5
  | .uchar4 => 6
  | .short2 => 7
  | .short4 => 8
  | .uchar4Normalized => 9
  | .short2Normalized => 10
  | .short4Normalized => 11
  | .ushort2Normalized => 12
  | .ushort4Normalized => 13
  | .uint => 14
  | .int1010102Normalized => 15
  | .half2 => 16
  | .half4 => 17

private def mslTypeOfDecl : D3dDeclType → String × String × String
  | .float1    => ("float",  "float4(", ", 0.0f, 0.0f, 1.0f)")
  | .float2    => ("float2", "float4(", ", 0.0f, 1.0f)")
  | .float3    => ("float3", "float4(", ", 1.0f)")
  | .float4    => ("float4", "", "")
  | .d3dColor  => ("float4", "", "")
  | .ubyte4    => ("uint4",  "float4(", ")")
  | .short2    => ("int2",   "float4(float2(", "), 0.0f, 1.0f)")
  | .short4    => ("int4",   "float4(", ")")
  | .ubyte4N   => ("float4", "", "")
  | .short2N   => ("float2", "float4(", ", 0.0f, 1.0f)")
  | .short4N   => ("float4", "", "")
  | .ushort2N  => ("float2", "float4(", ", 0.0f, 1.0f)")
  | .ushort4N  => ("float4", "", "")
  | .udec3     => ("uint",   "", "")
  | .dec3N     => ("float4", "float4((", ").xyz, 1.0f)")
  | .float16_2 => ("half2",  "float4(float2(", "), 0.0f, 1.0f)")
  | .float16_4 => ("half4",  "float4(", ")")

private def ps1ShiftCpp (code : Nat) : String :=
  let r := ps1ResultShiftScale code
  if r.den == 1 then s!"{r.num}.0f"
  else if r.den == 2 then "0.5f"
  else if r.den == 4 then "0.25f"
  else if r.den == 8 then "0.125f"
  else "1.0f"

def emitShaderSemanticsHeader : String :=
  let vtxRows : List String :=
    (List.range 17).map fun i =>
      match d3dDeclTypeOfNat? i with
      | some dt =>
        let m := toMetalVertexMapping dt
        let (mslTy, pfx, sfx) := mslTypeOfDecl dt
        s!"    \{{metalVtxFmtId m.metalFormat}u, {m.alignBytes}u, {m.byteSize}u, true, {m.airMtlDataType}u, \"{mslTy}\", \"{pfx}\", \"{sfx}\"},"
      | none =>
        "    {0u, 4u, 0u, false, 6u, \"float4\", \"\", \"\"},"
  let shiftVals : String :=
    String.intercalate ", " ((List.range 16).map ps1ShiftCpp)
  let texkillSm1Vals : String :=
    String.intercalate ", " ((List.range 16).map fun m => s!"{effectiveTexkillMask 1 m}u")
  let texkillSm2Vals : String :=
    String.intercalate ", " ((List.range 16).map fun m => s!"{effectiveTexkillMask 2 m}u")
  let matSrcCpp : MaterialSource → String
    | .material => "MaterialSource::Material"
    | .vertexDiffuse => "MaterialSource::VertexDiffuse"
    | .vertexSpecular => "MaterialSource::VertexSpecular"
  let matSrcLayoutRows : List String :=
    ([false, true]).map fun cv =>
      let diffRows := ([false, true]).map fun hd =>
        let specRows := ([false, true]).map fun hs =>
          let cols := (List.range 4).map fun rs =>
            matSrcCpp (resolveMaterialSourceForLayout cv hd hs rs)
          "{" ++ String.intercalate ", " cols ++ "}"
        "{" ++ String.intercalate ", " specRows ++ "}"
      "    {" ++ String.intercalate ", " diffRows ++ "},"
  joinLines <|
    banner "formal/lean/Dxmt9Semantics/{Vertex,D3dbc,Ffp}Semantics.lean (R-VERIF-23, R-VERIF-26, R-VERIF-27)" ++
    [ ""
    , "#include <array>"
    , "#include <cstdint>"
    , "#include <optional>"
    , "#include <variant>"
    , ""
    , "namespace dxmt9::shaders::generated {"
    , ""
    , "struct VertexDeclFormatEntry {"
    , "  std::uint8_t metalFormatId;"
    , "  std::uint8_t alignBytes;"
    , "  std::uint8_t byteSize;"
    , "  bool supported;"
    , "  std::uint8_t airMtlDataType;"
    , "  const char* mslType;"
    , "  const char* mslConvertPrefix;"
    , "  const char* mslConvertSuffix;"
    , "};"
    , ""
    , "inline constexpr std::array<VertexDeclFormatEntry, 17> kVertexDeclFormatTable = {{"
    ] ++ vtxRows ++
    [ "}};"
    , ""
    , "// Proved SetStreamSourceFreq per-vertex vs per-instance predicate (R-VERIF-23.4)."
    , "// Stream 0 is ALWAYS per-vertex; streams 1..15 are per-instance iff"
    , "// D3DSTREAMSOURCE_INSTANCEDATA (0x80000000) is set."
    , "[[nodiscard]] inline constexpr bool streamIsPerVertexStep("
    , "    std::uint32_t streamIndex, std::uint32_t rawFrequency) noexcept {"
    , "  return streamIndex == 0u || (rawFrequency & 0x80000000u) == 0u;"
    , "}"
    , ""
    , "// Proved multi-stream FFP vertex declaration classification, buffer slot mapping,"
    , "// and StageIn stream eligibility (VertexSemantics.lean, R-VERIF-23.5)."
    , dxmt9_cpp_fn% Dxmt9Semantics.Vertex.ffpStreamBufferSlot
        as "ffpStreamBufferSlot"
        (stream : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Vertex.ffpDeclTypeComponents
        as "ffpDeclTypeComponents"
        (declType : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Vertex.classifyFfpDeclAttribute
        as "classifyFfpDeclAttribute"
        (stream : "std::uint32_t", usage : "std::uint32_t",
         usageIndex : "std::uint32_t", declType : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Vertex.ffpStageInStreamEligible
        as "ffpStageInStreamEligible"
        (stream : "std::uint32_t", nonNullMask : "std::uint32_t",
         validOffsetMask : "std::uint32_t", stride : "std::uint32_t",
         rawFreq : "std::uint32_t") -> "bool"
    , ""
    , "// Proved ps_1_x 4-bit resultShift scale table (Fin 16, R-VERIF-26.2)."
    , "inline constexpr std::array<float, 16> kPs1ResultShiftScaleTable = {{"
    , s!"    {shiftVals}"
    , "}};"
    , ""
    , "// Proved TEXKILL version-aware component mask table [smMajor >= 2][rawMask] (R-VERIF-26.3)."
    , "inline constexpr std::array<std::array<std::uint8_t, 16>, 2> kTexkillMaskTable = {{"
    , s!"    \{\{{texkillSm1Vals}}},"
    , s!"    \{\{{texkillSm2Vals}}},"
    , "}};"
    , ""
    , "[[nodiscard]] inline constexpr std::uint8_t effectiveTexkillMask("
    , "    std::uint32_t shaderMajor, std::uint32_t rawWriteMask) noexcept {"
    , "  return kTexkillMaskTable[shaderMajor >= 2u ? 1u : 0u][rawWriteMask & 0xfu];"
    , "}"
    , ""
    , "// Proved D3D9 FVF position & texcoord decoders (FvfTopologySemantics.lean, R-VERIF-30.1)."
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
    , "[[nodiscard]] inline constexpr std::optional<FvfPositionInfo> lookupFvfPosition("
    , "    std::uint32_t rawFvf) noexcept {"
    , "  switch (rawFvf & 0x400eu) {"
    , "    case 0x0002u:"
    , "      return FvfPositionInfo{FvfPositionKind::Xyz, 2u, 0u, 12u, 0u, false, false};"
    , "    case 0x0004u:"
    , "      return FvfPositionInfo{FvfPositionKind::XyzRhw, 3u, 9u, 16u, 0u, true, true};"
    , "    case 0x4002u:"
    , "      return FvfPositionInfo{FvfPositionKind::Xyzw, 3u, 0u, 16u, 0u, false, true};"
    , "    case 0x0006u:"
    , "      return FvfPositionInfo{FvfPositionKind::XyzB1, 2u, 0u, 12u, 1u, false, false};"
    , "    case 0x0008u:"
    , "      return FvfPositionInfo{FvfPositionKind::XyzB2, 2u, 0u, 12u, 2u, false, false};"
    , "    case 0x000au:"
    , "      return FvfPositionInfo{FvfPositionKind::XyzB3, 2u, 0u, 12u, 3u, false, false};"
    , "    case 0x000cu:"
    , "      return FvfPositionInfo{FvfPositionKind::XyzB4, 2u, 0u, 12u, 4u, false, false};"
    , "    case 0x000eu:"
    , "      return FvfPositionInfo{FvfPositionKind::XyzB5, 2u, 0u, 12u, 5u, false, false};"
    , "    default:"
    , "      return std::nullopt;"
    , "  }"
    , "}"
    , ""
    , "struct FvfTexcoordFormat {"
    , "  std::uint8_t declType;"
    , "  std::uint8_t components;"
    , "  std::uint8_t byteSize;"
    , "};"
    , ""
    , "inline constexpr std::array<FvfTexcoordFormat, 4> kFvfTexcoordFormatTable = {{"
    ] ++ ((List.finRange 4).map fun b =>
      let f := decodeFvfTexcoordFormat b
      s!"    \{{f.declType}u, {f.components}u, {f.byteSize}u},") ++
    [ "}};"
    , ""
    , "[[nodiscard]] inline constexpr FvfTexcoordFormat lookupFvfTexcoordFormat("
    , "    std::uint32_t rawFvf, std::uint32_t texStage) noexcept {"
    , "  return kFvfTexcoordFormatTable[(rawFvf >> (16u + texStage * 2u)) & 0x3u];"
    , "}"
    , ""
    , "// Proved Direct AIR FP16 sample safety & cache-key non-interference helpers"
    , "// (AirCacheFp16Semantics.lean, R-VERIF-31)."
    , "[[nodiscard]] inline constexpr std::uint16_t normalizeHalfSampleSafeMask("
    , "    std::uint16_t rawHalf, std::uint16_t depthMask, std::uint16_t shadowMask,"
    , "    std::uint16_t fetch4Mask, std::uint16_t declaredMask) noexcept {"
    , "  const std::uint16_t excl = static_cast<std::uint16_t>(depthMask | shadowMask | fetch4Mask);"
    , "  return static_cast<std::uint16_t>(rawHalf & declaredMask & ~excl);"
    , "}"
    , ""
    , "[[nodiscard]] inline constexpr std::uint16_t normalizeSampledDepthMask("
    , "    std::uint16_t depthMask, std::uint16_t shadowMask, std::uint16_t sampledMask) noexcept {"
    , "  return static_cast<std::uint16_t>((depthMask | shadowMask) & sampledMask);"
    , "}"
    , ""
    , "[[nodiscard]] inline constexpr std::uint64_t encodePixelAirFlagBits("
    , "    bool useFunctionConstants, bool fcFogEligible, bool alphaTestActive, bool fogActive,"
    , "    bool stripAlphaTest, bool stripFog, bool samplerLodBias, bool psDirectBankedFloat,"
    , "    bool multisampleMaskActive, bool forceTextureWhite, bool forceSampledDepthWhite,"
    , "    bool pointSpriteEnable, bool flatShading = false) noexcept {"
    , "  return ((!useFunctionConstants && alphaTestActive) ? 1ull : 0ull) |"
    , "         ((!fcFogEligible && fogActive) ? 2ull : 0ull) |"
    , "         (stripAlphaTest ? 4ull : 0ull) | (stripFog ? 8ull : 0ull) |"
    , "         (samplerLodBias ? 16ull : 0ull) | (psDirectBankedFloat ? 32ull : 0ull) |"
    , "         (multisampleMaskActive ? 64ull : 0ull) | (forceTextureWhite ? 128ull : 0ull) |"
    , "         (forceSampledDepthWhite ? 256ull : 0ull) | (useFunctionConstants ? 512ull : 0ull) |"
    , "         (pointSpriteEnable ? 1024ull : 0ull) | (fcFogEligible ? 2048ull : 0ull) |"
    , "         (flatShading ? 4096ull : 0ull);"
    , "}"
    , ""
    , "// Proved FFP lighting, clip-plane, and fog precedence Tier-2 ADTs"
    , "// (FfpLightingSemantics.lean, R-VERIF-32)."
    , "enum class MaterialSource : std::uint8_t {"
    , "  Material = 0u,"
    , "  VertexDiffuse = 1u,"
    , "  VertexSpecular = 2u,"
    , "};"
    , ""
    , "[[nodiscard]] inline constexpr MaterialSource resolveMaterialSource("
    , "    bool colorVertexEnabled, std::uint32_t rawSource) noexcept {"
    , "  if (!colorVertexEnabled) return MaterialSource::Material;"
    , "  if (rawSource == 1u) return MaterialSource::VertexDiffuse;"
    , "  if (rawSource == 2u) return MaterialSource::VertexSpecular;"
    , "  return MaterialSource::Material;"
    , "}"
    , ""
    , "inline constexpr MaterialSource kResolveMaterialSourceForLayoutTable[2][2][2][4] = {"
    ] ++ matSrcLayoutRows ++
    [ "};"
    , ""
    , "[[nodiscard]] inline constexpr MaterialSource resolveMaterialSourceForLayout("
    , "    bool colorVertexEnabled, bool hasDiffuse, bool hasSpecular,"
    , "    std::uint32_t rawSource) noexcept {"
    , "  const std::uint32_t idx = rawSource < 3u ? rawSource : 3u;"
    , "  return kResolveMaterialSourceForLayoutTable[colorVertexEnabled ? 1u : 0u]"
    , "                                             [hasDiffuse ? 1u : 0u]"
    , "                                             [hasSpecular ? 1u : 0u][idx];"
    , "}"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FfpLighting.ffpLightingActive
        as "ffpLightingActive" (preTransformed : "bool", lightingEnabled : "bool") -> "bool"
    , ""
    , "// Proved D3D9 D3DLIGHTTYPE ordinals (FfpLightingSemantics.lean, R-VERIF-32.1)."
    , "enum class FfpLightKind : std::uint8_t {"
    , "  Point = 1u,"
    , "  Spot = 2u,"
    , "  Directional = 3u,"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FfpLighting.ffpClipPlanesEnabled
        as "ffpClipPlanesEnabled"
        (keyClipMask : "std::uint32_t", ctxClipMask : "std::uint32_t") -> "bool"
    , ""
    , "enum class FfpFogKind : std::uint8_t {"
    , "  None = 0u,"
    , "  Exp = 1u,"
    , "  Exp2 = 2u,"
    , "  Linear = 3u,"
    , "};"
    , ""
    , "struct FfpFogDisabled {};"
    , "struct FfpTableFog {"
    , "  FfpFogKind mode;"
    , "};"
    , "struct FfpVertexFog {"
    , "  FfpFogKind mode;"
    , "};"
    , "using FfpFogSelection = std::variant<FfpFogDisabled, FfpTableFog, FfpVertexFog>;"
    , ""
    , "[[nodiscard]] inline constexpr FfpFogSelection resolveFfpFogSelection("
    , "    bool fogEnable, std::uint32_t rawTableMode, std::uint32_t rawVertexMode) noexcept {"
    , "  if (!fogEnable) return FfpFogDisabled{};"
    , "  if (rawTableMode >= 1u && rawTableMode <= 3u) {"
    , "    return FfpTableFog{static_cast<FfpFogKind>(rawTableMode)};"
    , "  }"
    , "  if (rawVertexMode >= 1u && rawVertexMode <= 3u) {"
    , "    return FfpVertexFog{static_cast<FfpFogKind>(rawVertexMode)};"
    , "  }"
    , "  return FfpFogDisabled{};"
    , "}"
    , ""
    , "// Proved D3D9 shader loop-count clamp & IFC/BREAKC LLVM fcmp mapping"
    , "// (ShaderControlFlowSemantics.lean, R-VERIF-36)."
    , "inline constexpr std::int32_t kMaxD3d9LoopIterations = 255;"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ShaderControlFlow.clampD3d9LoopCount
        as "clampD3d9LoopCount" (rawCount : "std::int32_t") -> "std::int32_t"
    , ""
    , "// LLVM CmpInst::Predicate codes for D3D9 IFC/BREAKC controls 1..6 (0/other -> OEQ=1)."
    , "// Note: BinaryKind::Ne (control 5) maps to FCMP_UNE (14), NOT FCMP_ONE (6),"
    , "// matching IEEE-754/MSL `!=` semantics on NaN (R-VERIF-36.3)."
    , "inline constexpr std::array<std::uint8_t, 16> kD3dCompareControlToLlvmFcmp = {{"
    , "    1u, 2u, 1u, 3u, 4u, 14u, 5u, 1u, 1u, 1u, 1u, 1u, 1u, 1u, 1u, 1u"
    , "}};"
    , ""
    , "[[nodiscard]] inline constexpr std::uint32_t d3dCompareControlToLlvmFcmp("
    , "    std::uint32_t rawControl) noexcept {"
    , "  return kD3dCompareControlToLlvmFcmp[rawControl & 0xfu];"
    , "}"
    , ""
    , "// Proved FFP vertex skinning, point-sprite & point-scale Tier-2 ADTs"
    , "// (FfpSkinningPointSemantics.lean, R-VERIF-37)."
    , "struct VertexBlendDisabled {};"
    , "struct VertexBlendIndexedRigid {};"
    , "struct VertexBlendWeighted {"
    , "  std::uint8_t weightCount;"
    , "  bool indexed;"
    , "};"
    , "using VertexBlendPlan ="
    , "    std::variant<VertexBlendDisabled, VertexBlendIndexedRigid, VertexBlendWeighted>;"
    , ""
    , "[[nodiscard]] inline constexpr VertexBlendPlan resolveVertexBlendPlan("
    , "    std::uint32_t rawVertexBlend, bool indexedBlendEnable, bool hasBlendWeight,"
    , "    bool hasBlendIndices) noexcept {"
    , "  if (rawVertexBlend == 256u /* D3DVBF_0WEIGHTS */) {"
    , "    if (indexedBlendEnable && hasBlendIndices) return VertexBlendIndexedRigid{};"
    , "    return VertexBlendDisabled{};"
    , "  }"
    , "  if (rawVertexBlend >= 1u && rawVertexBlend <= 3u && hasBlendWeight) {"
    , "    return VertexBlendWeighted{static_cast<std::uint8_t>(rawVertexBlend),"
    , "                               indexedBlendEnable && hasBlendIndices};"
    , "  }"
    , "  return VertexBlendDisabled{};"
    , "}"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FfpSkinningPoint.blendMatrixUploadCount
        as "blendMatrixUploadCount"
        (rawVertexBlend : "std::uint32_t", indexedBlendEnable : "bool") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FfpSkinningPoint.pointSpriteActive
        as "pointSpriteActive"
        (isPointPrimitive : "bool", pointSpriteEnable : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FfpSkinningPoint.pointScaleActive
        as "pointScaleActive"
        (preTransformed : "bool", pointScaleEnable : "bool") -> "bool"
    , ""
    , "// Proved FFP EMBM stage coupling, FFP sampler dimensionality, and PS projected"
    , "// divisor lane (FfpSemantics.lean, R-VERIF-27.4)."
    , "enum class FfpStageBumpMode : std::uint8_t {"
    , "  None = 0u,"
    , "  BumpEnvMap = 1u,"
    , "  BumpEnvMapLuminance = 2u,"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Ffp.resolveFfpStageBumpMode
        as "resolveFfpStageBumpMode"
        (stage : "std::uint32_t", prevColorOp : "std::uint32_t") -> "FfpStageBumpMode"
        ctors (Dxmt9Semantics.Ffp.FfpStageBumpMode.none => "FfpStageBumpMode::None",
               Dxmt9Semantics.Ffp.FfpStageBumpMode.bumpEnvMap => "FfpStageBumpMode::BumpEnvMap",
               Dxmt9Semantics.Ffp.FfpStageBumpMode.bumpEnvMapLuminance =>
                 "FfpStageBumpMode::BumpEnvMapLuminance")
    , ""
    , "enum class FfpSamplerKind : std::uint8_t {"
    , "  Tex2D = 0u,"
    , "  TexCube = 1u,"
    , "  Tex3D = 2u,"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Ffp.resolveFfpSamplerKind
        as "resolveFfpSamplerKind"
        (rawTexType : "std::uint32_t") -> "FfpSamplerKind"
        ctors (Dxmt9Semantics.Ffp.FfpSamplerKind.tex2D => "FfpSamplerKind::Tex2D",
               Dxmt9Semantics.Ffp.FfpSamplerKind.texCube => "FfpSamplerKind::TexCube",
               Dxmt9Semantics.Ffp.FfpSamplerKind.tex3D => "FfpSamplerKind::Tex3D")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Ffp.ffpPsProjDivisorLane
        as "ffpPsProjDivisorLane"
        (rawFlags : "std::uint32_t", rawTexType : "std::uint32_t") -> "std::uint32_t"
    , ""
    , "// ============================================================================"
    , "// F-SHADER-1.1..1.4: Shader ALU & Address-Rounding Dual-Backend Parity"
    , "// ============================================================================"
    , ""
    , "enum class AddressRoundMode : std::uint8_t {"
    , "  Floor = 0u,"
    , "  RoundNearest = 1u,"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ShaderAluParity.resolveAddressRoundMode
        as "resolveAddressRoundMode" (shaderMajor : "std::uint32_t") -> "AddressRoundMode"
        ctors (Dxmt9Semantics.ShaderAluParity.AddressRoundMode.floor => "AddressRoundMode::Floor",
               Dxmt9Semantics.ShaderAluParity.AddressRoundMode.roundNearest => "AddressRoundMode::RoundNearest")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ShaderAluParity.powExponentNeedsZeroGuard
        as "powExponentNeedsZeroGuard"
        (rhsIsHalf : "bool", rhsIsNonZeroConst : "bool") -> "bool"
    , ""
    , "// Proved SM-version-dependent EXPP lowering mode (ShaderAluParitySemantics.lean)."
    , "// SM 1.x (major < 2): 4-component [2^floor(s), s - floor(s), 2^s, 1.0]."
    , "// SM 2.0+ (major >= 2): partial-precision scalar exp2(s)."
    , "enum class ExppLoweringMode : std::uint8_t {"
    , "  Sm1FourComponent = 0u,"
    , "  Sm2ScalarExp2 = 1u,"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ShaderAluParity.resolveExppLoweringMode
        as "resolveExppLoweringMode" (shaderMajor : "std::uint32_t") -> "ExppLoweringMode"
        ctors (Dxmt9Semantics.ShaderAluParity.ExppLoweringMode.sm1FourComponent => "ExppLoweringMode::Sm1FourComponent",
               Dxmt9Semantics.ShaderAluParity.ExppLoweringMode.sm2ScalarExp2 => "ExppLoweringMode::Sm2ScalarExp2")
    , ""
    , "// Proved D3D9 SM-version-dependent shader output [0, 1] saturation policy"
    , "// (ShaderAluParitySemantics.lean). outputSemanticOrd matches dxmt9::ir::OutputSemantic"
    , "// (1=Color, 4=SecondaryColor, 5=Fog)."
    , "[[nodiscard]] inline constexpr bool shouldSaturateShaderOutput("
    , "    bool isVertex, std::uint32_t shaderMajor, std::uint8_t outputSemanticOrd) noexcept {"
    , "  if (isVertex) {"
    , "    return shaderMajor < 3u &&"
    , "           (outputSemanticOrd == 1u || outputSemanticOrd == 4u || outputSemanticOrd == 5u);"
    , "  }"
    , "  return shaderMajor == 1u && outputSemanticOrd == 1u;"
    , "}"
    , ""
    , "// ============================================================================"
    , "// F-SHADER-2.2..2.3: Texture Sampling Projection, Controls & DSX/DSY Polarity"
    , "// ============================================================================"
    , ""
    , "inline constexpr int kDsxScreenPolarity = 1;"
    , "inline constexpr int kDsyScreenPolarity = 1;"
    , ""
    , "// Unified projective-divide predicate across Standalone SSA-MSL, Runtime-MSL,"
    , "// and Direct AIR (D3dbcTexSampleSemantics.lean, F-SHADER-2.2)."
    , "[[nodiscard]] inline constexpr bool shouldProjectTextureCoord("
    , "    bool isProjectKind, bool projectedFlag, bool isCube) noexcept {"
    , "  return (projectedFlag || isProjectKind) && !isCube;"
    , "}"
    , ""
    , "// Coordinate lane count for core::TextureType ordinals: 0=TwoD, 1=Cube, 2=Volume, 3=Array2D."
    , "[[nodiscard]] inline constexpr std::uint32_t sampleCoordLaneCount("
    , "    std::uint32_t coreTextureType) noexcept {"
    , "  return (coreTextureType == 0u || coreTextureType == 3u) ? 2u : 3u;"
    , "}"
    , ""
    , "// Stage gating for D3DBC texture opcodes: 0=TEX, 1=TEXLDL, 2=TEXLDD."
    , "[[nodiscard]] inline constexpr bool stageAllowsTexOp("
    , "    bool isPixelStage, std::uint32_t texOpOrdinal) noexcept {"
    , "  return isPixelStage || texOpOrdinal == 1u;"
    , "}"
    , ""
    , "// SM2+ TEX instruction-control decoder (R-CORE-SHADER-2.16 / F-SHADER-2.2)."
    , "// Returns SampleKind ordinal (0=Plain, 1=Project, 2=Bias), or 0xFFu on fail-closed reject."
    , "[[nodiscard]] inline constexpr std::uint8_t resolveTexControlsOrdinal("
    , "    std::uint32_t shaderMajor, std::uint32_t controls) noexcept {"
    , "  if (shaderMajor < 2u) return 0u;"
    , "  if (controls <= 2u) return static_cast<std::uint8_t>(controls);"
    , "  return 0xFFu;"
    , "}"
    , ""
    , "// ============================================================================"
    , "// F-SHADER-5.1: Tight-Coupled D3DBC -> SSA IR Lowering SSOT"
    , "// ============================================================================"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbc.d3dbcIsScalarBroadcastSwizzle
        as "d3dbcIsScalarBroadcastSwizzle" (tok : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbc.d3dbcSsaOpcodeWritesFirstOperand
        as "d3dbcSsaOpcodeWritesFirstOperand" (opcode : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbc.d3dbcMatrixDotLanes
        as "d3dbcMatrixDotLanes" (opcode : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbc.d3dbcCompareControlToBinOpOrd
        as "d3dbcCompareControlToBinOpOrd" (controls : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbc.d3dbcResolveEffectiveWriteMask
        as "d3dbcResolveEffectiveWriteMask"
        (rawMask : "std::uint32_t", regKindOrd : "std::uint32_t",
         regIndex : "std::uint32_t") -> "std::uint32_t"
    , ""
    , "}  // namespace dxmt9::shaders::generated"
    ]

def emitOptTablesHeader : String :=
  let sampleRow (is3d : Bool) : String :=
    let r00 := sampleTexDemandedCoordMask is3d false false
    let r01 := sampleTexDemandedCoordMask is3d false true
    let r10 := sampleTexDemandedCoordMask is3d true false
    let r11 := sampleTexDemandedCoordMask is3d true true
    s!"    \{\{\{\{{r00}u, {r01}u}}, \{\{{r10}u, {r11}u}}}},"
  let shadowRows : List String :=
    (List.finRange 16).map fun m1 =>
      let cols := (List.finRange 16).map fun m2 =>
        match classifyWriteMaskShadow m1 m2 with
        | .shadowInner => "1u"
        | .keep => "0u"
      s!"    \{\{{String.intercalate ", " cols}}},"
  let powCols : String :=
    String.intercalate ", " ((List.range 17).map fun k => s!"{powStrengthReduceKind k}u")
  joinLines <|
    banner "formal/lean/Dxmt9Semantics/OptSemantics.lean (R-VERIF-28)" ++
    [ ""
    , "#include <array>"
    , "#include <cstdint>"
    , ""
    , "namespace dxmt9::ir::generated {"
    , ""
    , "// Proved SampleTex demanded coordinate lane mask [is3d][mayCompareZ][needsW] (R-VERIF-28.1)."
    , "inline constexpr std::array<std::array<std::array<std::uint8_t, 2>, 2>, 2>"
    , "    kSampleTexCoordMaskTable = {{"
    , sampleRow false
    , sampleRow true
    , "}};"
    , ""
    , "[[nodiscard]] inline constexpr std::uint8_t sampleTexDemandedCoordMask("
    , "    bool is3d, bool mayCompareZ, bool needsW) noexcept {"
    , "  return kSampleTexCoordMaskTable[is3d ? 1u : 0u][mayCompareZ ? 1u : 0u]"
    , "                                 [needsW ? 1u : 0u];"
    , "}"
    , ""
    , "// Proved SM 1.x pre-ABI unresolved-sampler-aware coordinate/derivative demand masks"
    , "// (OptSemantics.lean, R-VERIF-28.1). declaredTexType uses core::TextureType ordinals"
    , "// (0=TwoD, 1=Cube, 2=Volume, 3=Array2D)."
    , dxmt9_cpp_fn% Dxmt9Semantics.Opt.isSm1UnresolvedSampler
        as "isSm1UnresolvedSampler"
        (isPixelStage : "bool", shaderMajor : "std::uint32_t", hasAbiContract : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Opt.effectiveSampleTexIs3d
        as "effectiveSampleTexIs3d"
        (isPixelStage : "bool", shaderMajor : "std::uint32_t",
         hasAbiContract : "bool", declaredTexType : "std::uint32_t") -> "bool"
        using (Dxmt9Semantics.Opt.isSm1UnresolvedSampler => "isSm1UnresolvedSampler")
    , ""
    , "[[nodiscard]] inline constexpr std::uint8_t sampleTexDemandedCoordMaskEx("
    , "    bool isPixelStage, std::uint32_t shaderMajor, bool hasAbiContract,"
    , "    std::uint32_t declaredTexType, bool mayCompareZ, bool needsW) noexcept {"
    , "  return sampleTexDemandedCoordMask("
    , "      effectiveSampleTexIs3d(isPixelStage, shaderMajor, hasAbiContract, declaredTexType),"
    , "      mayCompareZ, needsW);"
    , "}"
    , ""
    , "[[nodiscard]] inline constexpr std::uint8_t sampleTexDemandedCoordMaskFull("
    , "    bool isPixelStage, std::uint32_t shaderMajor, bool hasAbiContract,"
    , "    std::uint32_t declaredTexType, bool abiShadowCompareBit, bool preserveShadowCompareZ,"
    , "    std::uint32_t sampleKind, bool projected, bool hasExplicitBiasOrLod) noexcept {"
    , "  const bool mayCompareZ ="
    , "      isPixelStage && declaredTexType == 0u &&"
    , "      (hasAbiContract ? abiShadowCompareBit : preserveShadowCompareZ);"
    , "  const bool needsProjectW = (projected || sampleKind == 1u) && declaredTexType != 1u;"
    , "  const bool needsInlineLodW = (sampleKind == 2u || sampleKind == 4u) && !hasExplicitBiasOrLod;"
    , "  return sampleTexDemandedCoordMaskEx("
    , "      isPixelStage, shaderMajor, hasAbiContract, declaredTexType, mayCompareZ,"
    , "      needsProjectW || needsInlineLodW);"
    , "}"
    , ""
    , "[[nodiscard]] inline constexpr std::uint8_t sampleTexDemandedDerivMaskEx("
    , "    bool isPixelStage, std::uint32_t shaderMajor, bool hasAbiContract,"
    , "    std::uint32_t declaredTexType) noexcept {"
    , "  return effectiveSampleTexIs3d(isPixelStage, shaderMajor, hasAbiContract, declaredTexType)"
    , "             ? 0x7u"
    , "             : 0x3u;"
    , "}"
    , ""
    , "// Proved WriteMaskMerge shadow table [innerMask][outerMask] (R-VERIF-28.1)."
    , "// Value is 1u iff (innerMask & ~outerMask) == 0."
    , "inline constexpr std::array<std::array<std::uint8_t, 16>, 16> kWriteMaskShadowTable = {{"
    ] ++ shadowRows ++
    [ "}};"
    , ""
    , "[[nodiscard]] inline constexpr bool writeMaskShadowsInner("
    , "    std::uint8_t innerMask, std::uint8_t outerMask) noexcept {"
    , "  return kWriteMaskShadowTable[innerMask & 0xfu][outerMask & 0xfu] != 0u;"
    , "}"
    , ""
    , "// Proved integer Pow(x, k) strength reduction kind for k in 0..16 (R-VERIF-28.3)."
    , "// Only sound on Metal when base x is proven >= 0.0f."
    , "enum class PowStrengthReduceKind : std::uint8_t {"
    , "  Keep = 0,"
    , "  Identity = 1,"
    , "  Square = 2,"
    , "  Cube = 3,"
    , "  Pow4 = 4,"
    , "  Pow8 = 5,"
    , "  Pow16 = 6,"
    , "};"
    , ""
    , "inline constexpr std::array<std::uint8_t, 17> kPowStrengthReduceKindTable = {{"
    , s!"    {powCols}"
    , "}};"
    , ""
    , "[[nodiscard]] inline constexpr PowStrengthReduceKind classifyPowStrengthReduce("
    , "    std::uint32_t expNat) noexcept {"
    , "  if (expNat >= kPowStrengthReduceKindTable.size()) {"
    , "    return PowStrengthReduceKind::Keep;"
    , "  }"
    , "  return static_cast<PowStrengthReduceKind>(kPowStrengthReduceKindTable[expNat]);"
    , "}"
    , ""
    , "}  // namespace dxmt9::ir::generated"
    ]

end Dxmt9Semantics.Codegen
