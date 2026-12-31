import Dxmt9Semantics
import Dxmt9Semantics.Codegen.Common
import Dxmt9Semantics.Codegen.CppExtract

open Dxmt9Semantics.Vertex
open Dxmt9Semantics.D3dbc
open Dxmt9Semantics.FvfTopology
open Dxmt9Semantics.FfpLighting

namespace Dxmt9Semantics.Codegen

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

end Dxmt9Semantics.Codegen
