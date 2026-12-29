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
open Dxmt9Semantics.PpNarrowPolicy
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
open Dxmt9Semantics.ShaderBankAbi
open Dxmt9Semantics.MeshPrimitive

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
    , "enum class ResolvedVaryingKind : std::uint8_t {"
    , "  SystemPosition = 0u,"
    , "  SystemPointSize = 1u,"
    , "  LocnFloat4 = 2u,"
    , "  LocnScalarF32 = 3u,"
    , "  FallbackOne = 4u,"
    , "  FallbackZero = 5u,"
    , "  FallbackTexDefault = 6u,"
    , "};"
    , ""
    , "struct ResolvedVaryingSlot {"
    , "  ResolvedVaryingKind kind = ResolvedVaryingKind::FallbackZero;"
    , "  std::uint32_t locn = 0u;"
    , "  int extraSlot = -1;"
    , ""
    , "  constexpr bool operator==(const ResolvedVaryingSlot&) const noexcept = default;"
    , "};"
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
    , dxmt9_cpp_fn% Dxmt9Semantics.Shader.texcoordLocn
        as "texcoordLocationIndex" (tcIdx : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Shader.extraVaryingLocn
        as "extraVaryingLocationIndex" (extraIdx : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Shader.classifySm3Varying
        as "classifySm3Varying"
        (usage : "std::uint32_t", usageIndex : "std::uint32_t") -> "Sm3VaryingKind"
        ctors (Dxmt9Semantics.Shader.Sm3VaryingKind.position0 => "Sm3VaryingKind::Position0",
               Dxmt9Semantics.Shader.Sm3VaryingKind.pointSize0 => "Sm3VaryingKind::PointSize0",
               Dxmt9Semantics.Shader.Sm3VaryingKind.color0 => "Sm3VaryingKind::Color0",
               Dxmt9Semantics.Shader.Sm3VaryingKind.color1 => "Sm3VaryingKind::Color1",
               Dxmt9Semantics.Shader.Sm3VaryingKind.texcoord => "Sm3VaryingKind::Texcoord",
               Dxmt9Semantics.Shader.Sm3VaryingKind.fog0 => "Sm3VaryingKind::Fog0",
               Dxmt9Semantics.Shader.Sm3VaryingKind.extra => "Sm3VaryingKind::Extra")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Shader.isSm3Interpolator
        as "isSm3Interpolator"
        (usage : "std::uint32_t", usageIndex : "std::uint32_t") -> "bool"
        using (Dxmt9Semantics.Shader.classifySm3Varying => "classifySm3Varying")
        ctors (Dxmt9Semantics.Shader.Sm3VaryingKind.position0 => "Sm3VaryingKind::Position0",
               Dxmt9Semantics.Shader.Sm3VaryingKind.pointSize0 => "Sm3VaryingKind::PointSize0",
               Dxmt9Semantics.Shader.Sm3VaryingKind.color0 => "Sm3VaryingKind::Color0",
               Dxmt9Semantics.Shader.Sm3VaryingKind.color1 => "Sm3VaryingKind::Color1",
               Dxmt9Semantics.Shader.Sm3VaryingKind.texcoord => "Sm3VaryingKind::Texcoord",
               Dxmt9Semantics.Shader.Sm3VaryingKind.fog0 => "Sm3VaryingKind::Fog0",
               Dxmt9Semantics.Shader.Sm3VaryingKind.extra => "Sm3VaryingKind::Extra")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Shader.resolveSm3VaryingSlotFlat
        as "resolveSm3VaryingSlotFlat"
        (hasColor : "bool", hasSecondary : "bool", hasFog : "bool",
         texcoordMask : "std::uint32_t", extraSlot : "int",
         usage : "std::uint32_t", usageIndex : "std::uint32_t") -> "ResolvedVaryingSlot"
        using (Dxmt9Semantics.Shader.classifySm3Varying => "classifySm3Varying",
               Dxmt9Semantics.Shader.texcoordLocn => "texcoordLocationIndex",
               Dxmt9Semantics.Shader.extraVaryingLocn => "extraVaryingLocationIndex")
        ctors (Dxmt9Semantics.Shader.Sm3VaryingKind.position0 => "Sm3VaryingKind::Position0",
               Dxmt9Semantics.Shader.Sm3VaryingKind.pointSize0 => "Sm3VaryingKind::PointSize0",
               Dxmt9Semantics.Shader.Sm3VaryingKind.color0 => "Sm3VaryingKind::Color0",
               Dxmt9Semantics.Shader.Sm3VaryingKind.color1 => "Sm3VaryingKind::Color1",
               Dxmt9Semantics.Shader.Sm3VaryingKind.texcoord => "Sm3VaryingKind::Texcoord",
               Dxmt9Semantics.Shader.Sm3VaryingKind.fog0 => "Sm3VaryingKind::Fog0",
               Dxmt9Semantics.Shader.Sm3VaryingKind.extra => "Sm3VaryingKind::Extra",
               Dxmt9Semantics.Shader.ResolvedVaryingKind.systemPosition => "ResolvedVaryingKind::SystemPosition",
               Dxmt9Semantics.Shader.ResolvedVaryingKind.systemPointSize => "ResolvedVaryingKind::SystemPointSize",
               Dxmt9Semantics.Shader.ResolvedVaryingKind.locnFloat4 => "ResolvedVaryingKind::LocnFloat4",
               Dxmt9Semantics.Shader.ResolvedVaryingKind.locnScalarF32 => "ResolvedVaryingKind::LocnScalarF32",
               Dxmt9Semantics.Shader.ResolvedVaryingKind.fallbackOne => "ResolvedVaryingKind::FallbackOne",
               Dxmt9Semantics.Shader.ResolvedVaryingKind.fallbackZero => "ResolvedVaryingKind::FallbackZero",
               Dxmt9Semantics.Shader.ResolvedVaryingKind.fallbackTexDefault => "ResolvedVaryingKind::FallbackTexDefault")
        structs (Dxmt9Semantics.Shader.ResolvedVaryingSlot.mk => "ResolvedVaryingSlot" ["ResolvedVaryingKind", "std::uint32_t", "int"])
        default "ResolvedVaryingSlot{ResolvedVaryingKind::FallbackZero, 0u, -1}"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Shader.resolveSm3VaryingAdtFlat
        as "resolveSm3VaryingAdtFlat"
        (hasColor : "bool", hasSecondary : "bool", hasFog : "bool",
         texcoordMask : "std::uint32_t", extraSlot : "int",
         usage : "std::uint32_t", usageIndex : "std::uint32_t") -> "Sm3ResolvedVarying"
        using (Dxmt9Semantics.Shader.resolveSm3VaryingSlotFlat => "resolveSm3VaryingSlotFlat")
        ctors (Dxmt9Semantics.Shader.ResolvedVaryingKind.systemPosition => "ResolvedVaryingKind::SystemPosition",
               Dxmt9Semantics.Shader.ResolvedVaryingKind.systemPointSize => "ResolvedVaryingKind::SystemPointSize",
               Dxmt9Semantics.Shader.ResolvedVaryingKind.locnFloat4 => "ResolvedVaryingKind::LocnFloat4",
               Dxmt9Semantics.Shader.ResolvedVaryingKind.locnScalarF32 => "ResolvedVaryingKind::LocnScalarF32",
               Dxmt9Semantics.Shader.ResolvedVaryingKind.fallbackOne => "ResolvedVaryingKind::FallbackOne",
               Dxmt9Semantics.Shader.ResolvedVaryingKind.fallbackZero => "ResolvedVaryingKind::FallbackZero",
               Dxmt9Semantics.Shader.ResolvedVaryingKind.fallbackTexDefault => "ResolvedVaryingKind::FallbackTexDefault",
               Dxmt9Semantics.Shader.Sm3ResolvedVarying.systemPosition => "Sm3SystemPosition{}",
               Dxmt9Semantics.Shader.Sm3ResolvedVarying.systemPointSize => "Sm3SystemPointSize{}",
               Dxmt9Semantics.Shader.Sm3ResolvedVarying.fallbackOne => "Sm3FallbackOne{}",
               Dxmt9Semantics.Shader.Sm3ResolvedVarying.fallbackZero => "Sm3FallbackZero{}",
               Dxmt9Semantics.Shader.Sm3ResolvedVarying.fallbackTexDefault => "Sm3FallbackTexDefault{}")
        structs (Dxmt9Semantics.Shader.Sm3ResolvedVarying.locnFloat4 => "Sm3LocnFloat4" ["std::uint32_t", "int"],
                 Dxmt9Semantics.Shader.Sm3ResolvedVarying.locnScalarF32 => "Sm3LocnScalarF32" ["std::uint32_t"])
        default "Sm3FallbackZero{}"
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
    , "#include <bit>"
    , "#include <cstddef>"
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
    , dxmt9_cpp_fn% Dxmt9Semantics.Vertex.streamIsPerVertexStepIdx
        as "streamIsPerVertexStep"
        (streamIndex : "std::uint32_t", rawFrequency : "std::uint32_t") -> "bool"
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
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbc.effectiveTexkillMask
        as "effectiveTexkillMask"
        (shaderMajor : "std::uint32_t", rawWriteMask : "std::uint32_t") -> "std::uint8_t"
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
    , dxmt9_cpp_fn% Dxmt9Semantics.FvfTopology.lookupFvfPosition
        as "lookupFvfPosition"
        (rawFvf : "std::uint32_t") -> "std::optional<FvfPositionInfo>"
        ctors (Dxmt9Semantics.FvfTopology.FvfPositionKind.xyz => "FvfPositionKind::Xyz",
               Dxmt9Semantics.FvfTopology.FvfPositionKind.xyzRhw => "FvfPositionKind::XyzRhw",
               Dxmt9Semantics.FvfTopology.FvfPositionKind.xyzw => "FvfPositionKind::Xyzw",
               Dxmt9Semantics.FvfTopology.FvfPositionKind.xyzB1 => "FvfPositionKind::XyzB1",
               Dxmt9Semantics.FvfTopology.FvfPositionKind.xyzB2 => "FvfPositionKind::XyzB2",
               Dxmt9Semantics.FvfTopology.FvfPositionKind.xyzB3 => "FvfPositionKind::XyzB3",
               Dxmt9Semantics.FvfTopology.FvfPositionKind.xyzB4 => "FvfPositionKind::XyzB4",
               Dxmt9Semantics.FvfTopology.FvfPositionKind.xyzB5 => "FvfPositionKind::XyzB5")
        structs (Dxmt9Semantics.FvfTopology.FvfPositionInfo.mk => "FvfPositionInfo"
                   ["FvfPositionKind", "std::uint8_t", "std::uint8_t", "std::uint8_t", "std::uint8_t", "bool", "bool"])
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
    , dxmt9_cpp_fn% Dxmt9Semantics.FvfTopology.lookupFvfTexcoordFormat
        as "lookupFvfTexcoordFormat"
        (rawFvf : "std::uint32_t", texStage : "std::uint32_t") -> "FvfTexcoordFormat"
        structs (Dxmt9Semantics.FvfTopology.FvfTexcoordFormat.mk => "FvfTexcoordFormat"
                   ["std::uint8_t", "std::uint8_t", "std::uint8_t"])
    , ""
    , "// Proved Direct AIR FP16 sample safety & cache-key non-interference helpers"
    , "// (AirCacheFp16Semantics.lean, R-VERIF-31)."
    , dxmt9_cpp_fn% Dxmt9Semantics.AirCacheFp16.normalizeHalfSampleSafeMask
        as "normalizeHalfSampleSafeMask"
        (rawHalf : "std::uint16_t", depthMask : "std::uint16_t", shadowMask : "std::uint16_t",
         fetch4Mask : "std::uint16_t", declaredMask : "std::uint16_t") -> "std::uint16_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.AirCacheFp16.normalizeSampledDepthMask
        as "normalizeSampledDepthMask"
        (depthMask : "std::uint16_t", shadowMask : "std::uint16_t",
         sampledMask : "std::uint16_t") -> "std::uint16_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.AirCacheFp16.maskFloatRtOneFill16
        as "maskFloatRtOneFill16"
        (packed : "std::uint32_t", sampledSamplers : "std::uint16_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.AirCacheFp16.encodePixelAirFlagBits
        as "encodePixelAirFlagBits"
        (useFunctionConstants : "bool", fcFogEligible : "bool", alphaTestActive : "bool",
         fogActive : "bool", stripAlphaTest : "bool", stripFog : "bool", samplerLodBias : "bool",
         psDirectBankedFloat : "bool", multisampleMaskActive : "bool", forceTextureWhite : "bool",
         forceSampledDepthWhite : "bool", pointSpriteEnable : "bool",
         flatShading : "bool" = "false") -> "std::uint64_t"
    , ""
    , "// Proved FFP lighting, clip-plane, and fog precedence Tier-2 ADTs"
    , "// (FfpLightingSemantics.lean, R-VERIF-32)."
    , "enum class MaterialSource : std::uint8_t {"
    , "  Material = 0u,"
    , "  VertexDiffuse = 1u,"
    , "  VertexSpecular = 2u,"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FfpLighting.resolveMaterialSource
        as "resolveMaterialSource"
        (colorVertexEnabled : "bool", rawSource : "std::uint32_t") -> "MaterialSource"
        ctors (Dxmt9Semantics.FfpLighting.MaterialSource.material => "MaterialSource::Material",
               Dxmt9Semantics.FfpLighting.MaterialSource.vertexDiffuse => "MaterialSource::VertexDiffuse",
               Dxmt9Semantics.FfpLighting.MaterialSource.vertexSpecular => "MaterialSource::VertexSpecular")
        default "MaterialSource::Material"
    , ""
    , "inline constexpr MaterialSource kResolveMaterialSourceForLayoutTable[2][2][2][4] = {"
    ] ++ matSrcLayoutRows ++
    [ "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FfpLighting.resolveMaterialSourceForLayout
        as "resolveMaterialSourceForLayout"
        (colorVertexEnabled : "bool", hasDiffuse : "bool", hasSpecular : "bool",
         rawSource : "std::uint32_t") -> "MaterialSource"
        using (Dxmt9Semantics.FfpLighting.resolveMaterialSource => "resolveMaterialSource")
        ctors (Dxmt9Semantics.FfpLighting.MaterialSource.material => "MaterialSource::Material",
               Dxmt9Semantics.FfpLighting.MaterialSource.vertexDiffuse => "MaterialSource::VertexDiffuse",
               Dxmt9Semantics.FfpLighting.MaterialSource.vertexSpecular => "MaterialSource::VertexSpecular")
        default "MaterialSource::Material"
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
    , dxmt9_cpp_fn% Dxmt9Semantics.FfpLighting.resolveFfpFogSelection
        as "resolveFfpFogSelection"
        (fogEnable : "bool", rawTableMode : "std::uint32_t",
         rawVertexMode : "std::uint32_t") -> "FfpFogSelection"
        ctors (Dxmt9Semantics.FfpLighting.FfpFogKind.none => "FfpFogKind::None",
               Dxmt9Semantics.FfpLighting.FfpFogKind.exp => "FfpFogKind::Exp",
               Dxmt9Semantics.FfpLighting.FfpFogKind.exp2 => "FfpFogKind::Exp2",
               Dxmt9Semantics.FfpLighting.FfpFogKind.linear => "FfpFogKind::Linear",
               Dxmt9Semantics.FfpLighting.FfpFogSelection.disabled => "FfpFogDisabled{}")
        structs (Dxmt9Semantics.FfpLighting.FfpFogSelection.tableFog => "FfpTableFog" ["FfpFogKind"],
                 Dxmt9Semantics.FfpLighting.FfpFogSelection.vertexFog => "FfpVertexFog" ["FfpFogKind"])
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FfpLighting.resolveFfpFogSourceWithProj
        as "resolveFfpFogSourceWithProj"
        (fogEnable : "bool", rawTableMode : "std::uint32_t",
         rawVertexMode : "std::uint32_t", preTransformed : "bool",
         projOrthoOrUnset : "bool") -> "std::uint32_t"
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
    , dxmt9_cpp_fn% Dxmt9Semantics.ShaderControlFlow.d3dCompareControlToLlvmFcmp
        as "d3dCompareControlToLlvmFcmp" (rawControl : "std::uint32_t") -> "std::uint32_t"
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
    , dxmt9_cpp_fn% Dxmt9Semantics.FfpSkinningPoint.resolveVertexBlendPlan
        as "resolveVertexBlendPlan"
        (rawVertexBlend : "std::uint32_t", indexedBlendEnable : "bool",
         hasBlendWeight : "bool", hasBlendIndices : "bool") -> "VertexBlendPlan"
        ctors (Dxmt9Semantics.FfpSkinningPoint.VertexBlendPlan.disabled => "VertexBlendDisabled{}",
               Dxmt9Semantics.FfpSkinningPoint.VertexBlendPlan.indexedRigid0Weight => "VertexBlendIndexedRigid{}")
        structs (Dxmt9Semantics.FfpSkinningPoint.VertexBlendPlan.weighted => "VertexBlendWeighted"
                   ["std::uint8_t", "bool"])
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FfpSkinningPoint.blendMatrixUploadCount
        as "blendMatrixUploadCount"
        (rawVertexBlend : "std::uint32_t", indexedBlendEnable : "bool") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.FfpSkinningPoint.ffpTweenActive
        as "ffpTweenActive"
        (rawVertexBlend : "std::uint32_t", preTransformed : "bool",
         hasPosition1 : "bool", hasNormal1 : "bool") -> "bool"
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
    , dxmt9_cpp_fn% Dxmt9Semantics.ShaderAluParity.shouldSaturateShaderOutputOrd
        as "shouldSaturateShaderOutput"
        (isVertex : "bool", shaderMajor : "std::uint32_t",
         outputSemanticOrd : "std::uint8_t") -> "bool"
    , ""
    , "// ============================================================================"
    , "// F-SHADER-2.2..2.3: Texture Sampling Projection, Controls & DSX/DSY Polarity"
    , "// ============================================================================"
    , ""
    , "inline constexpr int kDsxScreenPolarity = 1;"
    , "inline constexpr int kDsyScreenPolarity = 1;"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbcTexSample.shouldProjectTextureCoordFlat
        as "shouldProjectTextureCoord"
        (isProjectKind : "bool", projectedFlag : "bool", isCube : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbcTexSample.sampleCoordLaneCountOrd
        as "sampleCoordLaneCount" (coreTextureType : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbcTexSample.stageAllowsTexOpOrd
        as "stageAllowsTexOp" (isPixelStage : "bool", texOpOrdinal : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.D3dbcTexSample.resolveTexControlsOrdinal
        as "resolveTexControlsOrdinal"
        (shaderMajor : "std::uint32_t", controls : "std::uint32_t") -> "std::uint8_t"
    , ""
    , "// ============================================================================"
    , "// F-SHADER-4.2..4.3: Direct Constant Banks, Buffer Slots & ABI Sampler Masks"
    , "// ============================================================================"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ShaderBankAbi.vsDirectBankForReg
        as "vsDirectBankForReg" (reg : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ShaderBankAbi.vsDirectBankStartReg
        as "vsDirectBankStartReg" (bank : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ShaderBankAbi.vsDirectBankRegCount
        as "vsDirectBankRegCount" (bank : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ShaderBankAbi.vsDirectBankLocalOffset
        as "vsDirectBankLocalOffset" (reg : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ShaderBankAbi.vsDirectBankMetalSlot
        as "vsDirectBankMetalSlot" (bank : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ShaderBankAbi.vsDirectBankFullMask
        as "vsDirectBankFullMask" (bank : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ShaderBankAbi.psDirectBankMetalSlot
        as "psDirectBankMetalSlot" (bank : "std::uint32_t") -> "std::uint32_t"
    , ""
    , "struct VsBankUploadDecision {"
    , "  bool useDummy = true;"
    , "  bool needUpload = false;"
    , "  std::uint32_t floatCount = 0u;"
    , "  std::size_t uploadBytes = 0u;"
    , "};"
    , ""
    , "[[nodiscard]] inline constexpr std::uint32_t highestBitPos32(std::uint32_t mask) noexcept {"
    , "  return mask == 0u ? 0u : (32u - static_cast<std::uint32_t>(std::countl_zero(mask)));"
    , "}"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ShaderBankAbi.decideVsBankUpload
        as "decideVsBankUpload"
        (bankUsedMask : "std::uint32_t", bankStaleMask : "std::uint32_t",
         indexedOrUnknown : "bool", bankEverWritten : "bool",
         sliceValidInEpoch : "bool", uploadedBytes : "std::size_t") -> "VsBankUploadDecision"
        using (Dxmt9Semantics.ShaderBankAbi.highestBitPos32 => "highestBitPos32")
        structs (Dxmt9Semantics.ShaderBankAbi.VsBankUploadDecision.mk => "VsBankUploadDecision"
                   ["bool", "bool", "std::uint32_t", "std::size_t"])
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ShaderBankAbi.decideVsDirectBankUpload
        as "decideVsDirectBankUpload"
        (bank : "std::uint32_t", bankUsedMask : "std::uint32_t", bankStaleMask : "std::uint32_t",
         indexedOrUnknown : "bool", bankEverWritten : "bool",
         sliceValidInEpoch : "bool", uploadedBytes : "std::size_t") -> "VsBankUploadDecision"
        using (Dxmt9Semantics.ShaderBankAbi.vsDirectBankRegCount => "vsDirectBankRegCount",
               Dxmt9Semantics.ShaderBankAbi.highestBitPos32 => "highestBitPos32")
        structs (Dxmt9Semantics.ShaderBankAbi.VsBankUploadDecision.mk => "VsBankUploadDecision"
                   ["bool", "bool", "std::uint32_t", "std::size_t"])
    , ""
    , "enum class MslBufferRole : std::uint8_t {"
    , "  VsConsts = 0u,"
    , "  VsIntConsts = 1u,"
    , "  VsBank = 2u,"
    , "  RawStream = 3u,"
    , "  FfpVs = 4u,"
    , "  DrawVolatile = 5u,"
    , "  PsConsts = 6u,"
    , "  PsIntConsts = 7u,"
    , "  PsBank = 8u,"
    , "  FfpPs = 9u,"
    , "  SamplerLodBias = 10u,"
    , "  FsVolatile = 11u,"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ShaderBankAbi.mslVsStreamSlot
        as "mslVsStreamSlot" (stream : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ShaderBankAbi.canonicalBufferSlot
        as "canonicalBufferSlot"
        (isVs : "bool", role : "MslBufferRole", idx : "std::uint32_t") -> "std::optional<std::uint32_t>"
        using (Dxmt9Semantics.ShaderBankAbi.vsDirectBankMetalSlot => "vsDirectBankMetalSlot",
               Dxmt9Semantics.ShaderBankAbi.mslVsStreamSlot => "mslVsStreamSlot",
               Dxmt9Semantics.ShaderBankAbi.psDirectBankMetalSlot => "psDirectBankMetalSlot")
        ctors (Dxmt9Semantics.ShaderBankAbi.MslBufferRole.vsConsts => "MslBufferRole::VsConsts",
               Dxmt9Semantics.ShaderBankAbi.MslBufferRole.vsIntConsts => "MslBufferRole::VsIntConsts",
               Dxmt9Semantics.ShaderBankAbi.MslBufferRole.vsBank => "MslBufferRole::VsBank",
               Dxmt9Semantics.ShaderBankAbi.MslBufferRole.rawStream => "MslBufferRole::RawStream",
               Dxmt9Semantics.ShaderBankAbi.MslBufferRole.ffpVs => "MslBufferRole::FfpVs",
               Dxmt9Semantics.ShaderBankAbi.MslBufferRole.drawVolatile => "MslBufferRole::DrawVolatile",
               Dxmt9Semantics.ShaderBankAbi.MslBufferRole.psConsts => "MslBufferRole::PsConsts",
               Dxmt9Semantics.ShaderBankAbi.MslBufferRole.psIntConsts => "MslBufferRole::PsIntConsts",
               Dxmt9Semantics.ShaderBankAbi.MslBufferRole.psBank => "MslBufferRole::PsBank",
               Dxmt9Semantics.ShaderBankAbi.MslBufferRole.ffpPs => "MslBufferRole::FfpPs",
               Dxmt9Semantics.ShaderBankAbi.MslBufferRole.samplerLodBias => "MslBufferRole::SamplerLodBias",
               Dxmt9Semantics.ShaderBankAbi.MslBufferRole.fsVolatile => "MslBufferRole::FsVolatile")
    , ""
    , "struct RuntimeAbiSamplerMasks {"
    , "  std::uint16_t usedSamplerMask = 0u;"
    , "  std::uint16_t sampledDepthTextureMask = 0u;"
    , "  std::uint16_t sampledDepthUsedMask = 0u;"
    , "  std::uint16_t shadowCompareUsedMask = 0u;"
    , "  std::uint16_t halfSampleSafeMask = 0u;"
    , "  std::uint16_t fetch4SamplerMask = 0u;"
    , "  bool usesSamplerLodBias = false;"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ShaderBankAbi.computeRuntimeAbiSamplerMasks
        as "computeRuntimeAbiSamplerMasks"
        (isPixelStage : "bool", rawUsedMask : "std::uint16_t", rawHalfSafe : "std::uint16_t",
         rawDepth : "std::uint16_t", rawShadow : "std::uint16_t", rawFetch4 : "std::uint16_t",
         fusedTileMask : "std::uint16_t", ctxLodBias : "bool") -> "RuntimeAbiSamplerMasks"
        using (Dxmt9Semantics.AirCacheFp16.normalizeHalfSampleSafeMask => "normalizeHalfSampleSafeMask",
               Dxmt9Semantics.AirCacheFp16.normalizeSampledDepthMask => "normalizeSampledDepthMask")
        structs (Dxmt9Semantics.ShaderBankAbi.RuntimeAbiSamplerMasks.mk => "RuntimeAbiSamplerMasks"
                   ["std::uint16_t", "std::uint16_t", "std::uint16_t", "std::uint16_t",
                    "std::uint16_t", "std::uint16_t", "bool"])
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
    , ""
    , "// Proved Metal 4 mesh shader primitive emulation gate (MeshPrimitiveSemantics.lean)."
    , "enum class MeshEmulationMode : std::uint8_t {"
    , "  None = 0u,"
    , "  FillPoint = 1u,"
    , "  CylindricalWrapTri = 2u,"
    , "  CylindricalWrapLine = 3u,"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.MeshPrimitive.resolveMeshEmulationMode
        as "resolveMeshEmulationMode"
        (fillMode : "std::uint32_t", wrapActiveMask : "std::uint32_t",
         primType : "std::uint32_t") -> "MeshEmulationMode"
        ctors (Dxmt9Semantics.MeshPrimitive.MeshEmulationMode.none => "MeshEmulationMode::None",
               Dxmt9Semantics.MeshPrimitive.MeshEmulationMode.fillPoint => "MeshEmulationMode::FillPoint",
               Dxmt9Semantics.MeshPrimitive.MeshEmulationMode.cylindricalWrapTri => "MeshEmulationMode::CylindricalWrapTri",
               Dxmt9Semantics.MeshPrimitive.MeshEmulationMode.cylindricalWrapLine => "MeshEmulationMode::CylindricalWrapLine")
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
    , dxmt9_cpp_fn% Dxmt9Semantics.Opt.sampleTexDemandedCoordMask
        as "sampleTexDemandedCoordMask"
        (is3d : "bool", mayCompareZ : "bool", needsW : "bool") -> "std::uint8_t"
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
    , dxmt9_cpp_fn% Dxmt9Semantics.Opt.sampleTexDemandedCoordMaskEx
        as "sampleTexDemandedCoordMaskEx"
        (isPixelStage : "bool", shaderMajor : "std::uint32_t", hasAbiContract : "bool",
         declaredTexType : "std::uint32_t", mayCompareZ : "bool", needsW : "bool") -> "std::uint8_t"
        using (Dxmt9Semantics.Opt.effectiveSampleTexIs3d => "effectiveSampleTexIs3d",
               Dxmt9Semantics.Opt.sampleTexDemandedCoordMask => "sampleTexDemandedCoordMask")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Opt.sampleTexDemandedCoordMaskFull
        as "sampleTexDemandedCoordMaskFull"
        (isPixelStage : "bool", shaderMajor : "std::uint32_t", hasAbiContract : "bool",
         declaredTexType : "std::uint32_t", abiShadowCompareBit : "bool",
         preserveShadowCompareZ : "bool", sampleKind : "std::uint32_t",
         projected : "bool", hasExplicitBiasOrLod : "bool") -> "std::uint8_t"
        using (Dxmt9Semantics.Opt.sampleTexDemandedCoordMaskEx => "sampleTexDemandedCoordMaskEx")
    , ""
    , "enum class OptDemandPassKind : std::uint8_t {"
    , "  Splat = 0u,"
    , "  Dce = 1u,"
    , "  VaryingLiveness = 2u,"
    , "  AirOps = 3u,"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Opt.preserveShadowCompareZForPass
        as "preserveShadowCompareZForPass" (pass : "OptDemandPassKind") -> "bool"
        ctors (Dxmt9Semantics.Opt.OptDemandPassKind.splat => "OptDemandPassKind::Splat",
               Dxmt9Semantics.Opt.OptDemandPassKind.dce => "OptDemandPassKind::Dce",
               Dxmt9Semantics.Opt.OptDemandPassKind.varyingLiveness => "OptDemandPassKind::VaryingLiveness",
               Dxmt9Semantics.Opt.OptDemandPassKind.airOps => "OptDemandPassKind::AirOps")
        default "true"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Opt.sampleTexDemandedCoordMaskForPass
        as "sampleTexDemandedCoordMaskForPass"
        (pass : "OptDemandPassKind", isPixelStage : "bool", shaderMajor : "std::uint32_t",
         hasAbiContract : "bool", declaredTexType : "std::uint32_t",
         abiShadowCompareBit : "bool", sampleKind : "std::uint32_t",
         projected : "bool", hasExplicitBiasOrLod : "bool") -> "std::uint8_t"
        using (Dxmt9Semantics.Opt.sampleTexDemandedCoordMaskFull => "sampleTexDemandedCoordMaskFull",
               Dxmt9Semantics.Opt.preserveShadowCompareZForPass => "preserveShadowCompareZForPass")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Opt.sampleTexDemandedDerivMaskEx
        as "sampleTexDemandedDerivMaskEx"
        (isPixelStage : "bool", shaderMajor : "std::uint32_t",
         hasAbiContract : "bool", declaredTexType : "std::uint32_t") -> "std::uint8_t"
        using (Dxmt9Semantics.Opt.effectiveSampleTexIs3d => "effectiveSampleTexIs3d")
    , ""
    , "// Proved WriteMaskMerge shadow table [innerMask][outerMask] (R-VERIF-28.1)."
    , "// Value is 1u iff (innerMask & ~outerMask) == 0."
    , "inline constexpr std::array<std::array<std::uint8_t, 16>, 16> kWriteMaskShadowTable = {{"
    ] ++ shadowRows ++
    [ "}};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Opt.writeMaskShadowsInnerNat
        as "writeMaskShadowsInner"
        (innerMask : "std::uint8_t", outerMask : "std::uint8_t") -> "bool"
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
    , dxmt9_cpp_fn% Dxmt9Semantics.Opt.classifyPowStrengthReduceOrd
        as "classifyPowStrengthReduceOrd"
        (expNat : "std::uint32_t") -> "std::uint8_t"
    , ""
    , "[[nodiscard]] inline constexpr PowStrengthReduceKind classifyPowStrengthReduce("
    , "    std::uint32_t expNat) noexcept {"
    , "  return static_cast<PowStrengthReduceKind>(classifyPowStrengthReduceOrd(expNat));"
    , "}"
    , ""
    , "// ============================================================================"
    , "// Unified `Vlk` Interval Abstract Interpretation Kernel (R-VERIF-28.2 / SSOT)"
    , "// ============================================================================"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Opt.f32BitsGe1e6
        as "f32BitsGe1e6" (b : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Opt.f32BitsAbsGe1e3
        as "f32BitsAbsGe1e3" (b : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Opt.f32BitsGe0
        as "f32BitsGe0" (b : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Opt.f32BitsLe1
        as "f32BitsLe1" (b : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Opt.mkVlk
        as "mkVlk" (lb : "std::uint8_t", ubLe1 : "bool") -> "std::uint8_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Opt.vlkLb
        as "vlkLb" (v : "std::uint8_t") -> "std::uint8_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Opt.vlkUbLe1
        as "vlkUbLe1" (v : "std::uint8_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Opt.vlkFromConstF32Bits
        as "vlkFromConstF32Bits" (b : "std::uint32_t") -> "std::uint8_t"
        using (Dxmt9Semantics.Opt.f32BitsGe1e6 => "f32BitsGe1e6",
               Dxmt9Semantics.Opt.f32BitsGe0 => "f32BitsGe0",
               Dxmt9Semantics.Opt.f32BitsLe1 => "f32BitsLe1",
               Dxmt9Semantics.Opt.mkVlk => "mkVlk")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Opt.vlkJoin
        as "vlkJoin" (a : "std::uint8_t", b : "std::uint8_t") -> "std::uint8_t"
        using (Dxmt9Semantics.Opt.vlkLb => "vlkLb",
               Dxmt9Semantics.Opt.vlkUbLe1 => "vlkUbLe1",
               Dxmt9Semantics.Opt.mkVlk => "mkVlk")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Opt.vlkSatisfiesGe0
        as "vlkSatisfiesGe0" (v : "std::uint8_t") -> "bool"
        using (Dxmt9Semantics.Opt.vlkLb => "vlkLb")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Opt.vlkSatisfiesGe1e6
        as "vlkSatisfiesGe1e6" (v : "std::uint8_t") -> "bool"
        using (Dxmt9Semantics.Opt.vlkLb => "vlkLb")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Opt.vlkSatisfiesLe1
        as "vlkSatisfiesLe1" (v : "std::uint8_t") -> "bool"
        using (Dxmt9Semantics.Opt.vlkUbLe1 => "vlkUbLe1")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Opt.vlkSatisfiesUnit01
        as "vlkSatisfiesUnit01" (v : "std::uint8_t") -> "bool"
        using (Dxmt9Semantics.Opt.vlkLb => "vlkLb",
               Dxmt9Semantics.Opt.vlkUbLe1 => "vlkUbLe1")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Opt.vlkTransferUnary
        as "vlkTransferUnary"
        (unaryOpOrd : "std::uint32_t", srcVlk : "std::uint8_t") -> "std::uint8_t"
        using (Dxmt9Semantics.Opt.vlkLb => "vlkLb")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Opt.vlkTransferBinary
        as "vlkTransferBinary"
        (binOpOrd : "std::uint32_t", lhsVlk : "std::uint8_t", rhsVlk : "std::uint8_t",
         sameOperand : "bool", lhsIsConstOne : "bool") -> "std::uint8_t"
        using (Dxmt9Semantics.Opt.vlkLb => "vlkLb",
               Dxmt9Semantics.Opt.vlkUbLe1 => "vlkUbLe1",
               Dxmt9Semantics.Opt.mkVlk => "mkVlk")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Opt.vlkTransferTernary
        as "vlkTransferTernary"
        (ternOpOrd : "std::uint32_t", aVlk : "std::uint8_t", bVlk : "std::uint8_t",
         cVlk : "std::uint8_t", sameAB : "bool") -> "std::uint8_t"
        using (Dxmt9Semantics.Opt.vlkLb => "vlkLb",
               Dxmt9Semantics.Opt.vlkUbLe1 => "vlkUbLe1",
               Dxmt9Semantics.Opt.vlkJoin => "vlkJoin")
    , ""
    , "}  // namespace dxmt9::ir::generated"
    ]

-- ============================================================================
-- Target 7b: `src/dxmt9/shader/generated/dxmt9_pp_narrow_tables.generated.hpp`
-- ============================================================================

def emitPpNarrowTablesHeader : String :=
  joinLines <|
    banner "formal/lean/Dxmt9Semantics/PpNarrowPolicySemantics.lean (R-VERIF-28, F-SHADER-4.1)" ++
    [ ""
    , "#include <cstdint>"
    , ""
    , "namespace dxmt9::ir::generated {"
    , ""
    , "struct PpTernaryBackpropMasks {"
    , "  std::uint8_t aMask = 0u;"
    , "  std::uint8_t bMask = 0u;"
    , "  std::uint8_t cMask = 0u;"
    , "};"
    , ""
    , "enum class PpBoundaryAction : std::uint8_t {"
    , "  Keep = 0u,"
    , "  CloneExactF16Literal = 1u,"
    , "  InsertCastF32ToF16 = 2u,"
    , "  InsertCastF16ToF32 = 3u,"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PpNarrowPolicy.ppIsFp16SafeUnaryOrd
        as "ppIsFp16SafeUnaryOrd" (op : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PpNarrowPolicy.ppIsFp16SafeBinaryOrd
        as "ppIsFp16SafeBinaryOrd" (op : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PpNarrowPolicy.ppIsFp16SafeTernaryOrd
        as "ppIsFp16SafeTernaryOrd" (op : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PpNarrowPolicy.ppIsCmpBinaryOrd
        as "ppIsCmpBinaryOrd" (op : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PpNarrowPolicy.ppIsPrecisionHazardUnaryOrd
        as "ppIsPrecisionHazardUnaryOrd" (op : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PpNarrowPolicy.ppIsPrecisionHazardBinaryOrd
        as "ppIsPrecisionHazardBinaryOrd" (op : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PpNarrowPolicy.ppIsUnboundedUnaryOrd
        as "ppIsUnboundedUnaryOrd" (op : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PpNarrowPolicy.ppIsUnboundedBinaryOrd
        as "ppIsUnboundedBinaryOrd" (op : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PpNarrowPolicy.ppIsRangeClampUnaryOrd
        as "ppIsRangeClampUnaryOrd" (op : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PpNarrowPolicy.ppIsRangeClampBinaryOrd
        as "ppIsRangeClampBinaryOrd" (op : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PpNarrowPolicy.ppUnaryBackpropMask
        as "ppUnaryBackpropMask" (op : "std::uint32_t", m : "std::uint8_t") -> "std::uint8_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PpNarrowPolicy.ppBinaryBackpropMask
        as "ppBinaryBackpropMask" (op : "std::uint32_t", m : "std::uint8_t") -> "std::uint8_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PpNarrowPolicy.ppTernaryBackpropMasks
        as "ppTernaryBackpropMasks"
        (op : "std::uint32_t", m : "std::uint8_t") -> "PpTernaryBackpropMasks"
        structs (Dxmt9Semantics.PpNarrowPolicy.PpTernaryBackpropMasks.mk =>
                   "PpTernaryBackpropMasks" ["std::uint8_t", "std::uint8_t", "std::uint8_t"])
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PpNarrowPolicy.ppWriteMaskMergeBackpropBase
        as "ppWriteMaskMergeBackpropBase"
        (m : "std::uint8_t", wm : "std::uint8_t") -> "std::uint8_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PpNarrowPolicy.ppWriteMaskMergeBackpropVal
        as "ppWriteMaskMergeBackpropVal"
        (m : "std::uint8_t", wm : "std::uint8_t") -> "std::uint8_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PpNarrowPolicy.ppSwizzleBackpropMask
        as "ppSwizzleBackpropMask"
        (m : "std::uint8_t", l0 : "std::uint8_t", l1 : "std::uint8_t",
         l2 : "std::uint8_t", l3 : "std::uint8_t", outLanes : "std::uint8_t") -> "std::uint8_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PpNarrowPolicy.ppExtractLaneBackpropMask
        as "ppExtractLaneBackpropMask"
        (m : "std::uint8_t", lane : "std::uint8_t") -> "std::uint8_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PpNarrowPolicy.ppSampleHalfEligible
        as "ppSampleHalfEligible"
        (hasFusedTile : "bool", isHalfSafe : "bool", isDepth : "bool",
         isShadow : "bool", isFetch4TwoD : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PpNarrowPolicy.ppCanElidePreCastF32ToF16
        as "ppCanElidePreCastF32ToF16"
        (isCastF32ToF16 : "bool", srcNarrowed : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PpNarrowPolicy.ppResolveBoundaryAction
        as "ppResolveBoundaryAction"
        (haveIsF16 : "bool", wantIsF16 : "bool", isExactF16Const : "bool") -> "PpBoundaryAction"
        ctors (Dxmt9Semantics.PpNarrowPolicy.PpBoundaryAction.keep => "PpBoundaryAction::Keep",
               Dxmt9Semantics.PpNarrowPolicy.PpBoundaryAction.cloneExactF16Literal => "PpBoundaryAction::CloneExactF16Literal",
               Dxmt9Semantics.PpNarrowPolicy.PpBoundaryAction.insertCastF32ToF16 => "PpBoundaryAction::InsertCastF32ToF16",
               Dxmt9Semantics.PpNarrowPolicy.PpBoundaryAction.insertCastF16ToF32 => "PpBoundaryAction::InsertCastF16ToF32")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PpNarrowPolicy.ppBoundaryActionInsertsCast
        as "ppBoundaryActionInsertsCast"
        (act : "PpBoundaryAction") -> "bool"
        ctors (Dxmt9Semantics.PpNarrowPolicy.PpBoundaryAction.keep => "PpBoundaryAction::Keep",
               Dxmt9Semantics.PpNarrowPolicy.PpBoundaryAction.cloneExactF16Literal => "PpBoundaryAction::CloneExactF16Literal",
               Dxmt9Semantics.PpNarrowPolicy.PpBoundaryAction.insertCastF32ToF16 => "PpBoundaryAction::InsertCastF32ToF16",
               Dxmt9Semantics.PpNarrowPolicy.PpBoundaryAction.insertCastF16ToF32 => "PpBoundaryAction::InsertCastF16ToF32")
    , ""
    , "}  // namespace dxmt9::ir::generated"
    ]

end Dxmt9Semantics.Codegen
