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
  let vtxTableBlock : String :=
    joinLines <|
      [ ""
      , "inline constexpr std::array<VertexDeclFormatEntry, 17> kVertexDeclFormatTable = {{"
      ] ++ vtxRows ++
      [ "}};" ]
  let shiftVals : String :=
    String.intercalate ", " ((List.range 16).map ps1ShiftCpp)
  let texkillSm1Vals : String :=
    String.intercalate ", " ((List.range 16).map fun m => s!"{effectiveTexkillMask 1 m}u")
  let texkillSm2Vals : String :=
    String.intercalate ", " ((List.range 16).map fun m => s!"{effectiveTexkillMask 2 m}u")
  let ps1AndTexkillBlock : String :=
    joinLines
      [ ""
      , "// Proved ps_1_x 4-bit resultShift scale table (Fin 16, R-VERIF-26.2)."
      , "inline constexpr std::array<float, 16> kPs1ResultShiftScaleTable = {{"
      , s!"    {shiftVals}"
      , "}};"
      , ""
      , "// Proved TEXKILL version-aware component mask table [smMajor >= 2][rawMask] (R-VERIF-26.3)."
      , "inline constexpr std::array<std::array<std::uint8_t, 16>, 2> kTexkillMaskTable = {{"
      , s!"    \{\{{texkillSm1Vals}}},"
      , s!"    \{\{{texkillSm2Vals}}},"
      , "}};" ]
  let fvfTexcoordTableBlock : String :=
    joinLines <|
      [ ""
      , "inline constexpr std::array<FvfTexcoordFormat, 4> kFvfTexcoordFormatTable = {{"
      ] ++ ((List.finRange 4).map fun b =>
        let f := decodeFvfTexcoordFormat b
        s!"    \{{f.declType}u, {f.components}u, {f.byteSize}u},") ++
      [ "}};" ]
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
  let matSrcTableBlock : String :=
    joinLines <|
      [ ""
      , "inline constexpr MaterialSource kResolveMaterialSourceForLayoutTable[2][2][2][4] = {"
      ] ++ matSrcLayoutRows ++
      [ "};" ]
  dxmt9_cpp_header%
    namespace "dxmt9::shaders::generated"
    source "formal/lean/Dxmt9Semantics/{Vertex,D3dbc,Ffp}Semantics.lean (R-VERIF-23, R-VERIF-26, R-VERIF-27)"
    includes ("<array>", "<bit>", "<variant>")
    {
      verbatim "struct VertexDeclFormatEntry {\n  std::uint8_t metalFormatId;\n  std::uint8_t alignBytes;\n  std::uint8_t byteSize;\n  bool supported;\n  std::uint8_t airMtlDataType;\n  const char* mslType;\n  const char* mslConvertPrefix;\n  const char* mslConvertSuffix;\n};"
      raw_expr vtxTableBlock

      verbatim "// Proved SetStreamSourceFreq per-vertex vs per-instance predicate (R-VERIF-23.4)."
      export_fn Dxmt9Semantics.Vertex.streamIsPerVertexStepIdx
        as "streamIsPerVertexStep"
        (streamIndex : "std::uint32_t", rawFrequency : "std::uint32_t") -> "bool"

      verbatim "// Proved multi-stream FFP vertex declaration classification, buffer slot mapping,\n// and StageIn stream eligibility (VertexSemantics.lean, R-VERIF-23.5)."
      export_fn Dxmt9Semantics.Vertex.ffpStreamBufferSlot
        as "ffpStreamBufferSlot"
        (stream : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.Vertex.ffpDeclTypeComponents
        as "ffpDeclTypeComponents"
        (declType : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.Vertex.classifyFfpDeclAttribute
        as "classifyFfpDeclAttribute"
        (stream : "std::uint32_t", usage : "std::uint32_t",
         usageIndex : "std::uint32_t", declType : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.Vertex.ffpStageInStreamEligible
        as "ffpStageInStreamEligible"
        (stream : "std::uint32_t", nonNullMask : "std::uint32_t",
         validOffsetMask : "std::uint32_t", stride : "std::uint32_t",
         rawFreq : "std::uint32_t") -> "bool"

      raw_expr ps1AndTexkillBlock
      export_fn Dxmt9Semantics.D3dbc.effectiveTexkillMask
        as "effectiveTexkillMask"
        (shaderMajor : "std::uint32_t", rawWriteMask : "std::uint32_t") -> "std::uint8_t"

      verbatim "// Proved D3D9 FVF position & texcoord decoders (FvfTopologySemantics.lean, R-VERIF-30.1)."
      export_enum Dxmt9Semantics.FvfTopology.FvfPositionKind as "FvfPositionKind"
      export_struct Dxmt9Semantics.FvfTopology.FvfPositionInfo as "FvfPositionInfo"
        (declType : "std::uint8_t", usage : "std::uint8_t",
         byteSize : "std::uint8_t", betaCount : "std::uint8_t")
      export_fn Dxmt9Semantics.FvfTopology.lookupFvfPosition
        as "lookupFvfPosition"
        (rawFvf : "std::uint32_t") -> "std::optional<FvfPositionInfo>"
      export_struct Dxmt9Semantics.FvfTopology.FvfTexcoordFormat as "FvfTexcoordFormat"
        (declType : "std::uint8_t", components : "std::uint8_t", byteSize : "std::uint8_t")
      raw_expr fvfTexcoordTableBlock
      export_fn Dxmt9Semantics.FvfTopology.lookupFvfTexcoordFormat
        as "lookupFvfTexcoordFormat"
        (rawFvf : "std::uint32_t", texStage : "std::uint32_t") -> "FvfTexcoordFormat"

      verbatim "// Proved Direct AIR FP16 sample safety & cache-key non-interference helpers\n// (AirCacheFp16Semantics.lean, R-VERIF-31)."
      export_fn Dxmt9Semantics.AirCacheFp16.normalizeHalfSampleSafeMask
        as "normalizeHalfSampleSafeMask"
        (rawHalf : "std::uint16_t", depthMask : "std::uint16_t", shadowMask : "std::uint16_t",
         fetch4Mask : "std::uint16_t", declaredMask : "std::uint16_t") -> "std::uint16_t"
      export_fn Dxmt9Semantics.AirCacheFp16.normalizeSampledDepthMask
        as "normalizeSampledDepthMask"
        (depthMask : "std::uint16_t", shadowMask : "std::uint16_t",
         sampledMask : "std::uint16_t") -> "std::uint16_t"
      export_fn Dxmt9Semantics.AirCacheFp16.maskFloatRtOneFill16
        as "maskFloatRtOneFill16"
        (packed : "std::uint32_t", sampledSamplers : "std::uint16_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.AirCacheFp16.encodePixelAirFlagBits
        as "encodePixelAirFlagBits"
        (useFunctionConstants : "bool", fcFogEligible : "bool", alphaTestActive : "bool",
         fogActive : "bool", stripAlphaTest : "bool", stripFog : "bool", samplerLodBias : "bool",
         psDirectBankedFloat : "bool", multisampleMaskActive : "bool", forceTextureWhite : "bool",
         forceSampledDepthWhite : "bool", pointSpriteEnable : "bool",
         flatShading : "bool" = "false") -> "std::uint64_t"

      verbatim "// Proved FFP lighting, clip-plane, and fog precedence Tier-2 ADTs\n// (FfpLightingSemantics.lean, R-VERIF-32)."
      export_enum Dxmt9Semantics.FfpLighting.MaterialSource as "MaterialSource"
      export_fn Dxmt9Semantics.FfpLighting.resolveMaterialSource
        as "resolveMaterialSource"
        (colorVertexEnabled : "bool", rawSource : "std::uint32_t") -> "MaterialSource"
        default "MaterialSource::Material"
      raw_expr matSrcTableBlock
      export_fn Dxmt9Semantics.FfpLighting.resolveMaterialSourceForLayout
        as "resolveMaterialSourceForLayout"
        (colorVertexEnabled : "bool", hasDiffuse : "bool", hasSpecular : "bool",
         rawSource : "std::uint32_t") -> "MaterialSource"
        default "MaterialSource::Material"
      export_fn Dxmt9Semantics.FfpLighting.ffpLightingActive
        as "ffpLightingActive" (preTransformed : "bool", lightingEnabled : "bool") -> "bool"

      verbatim "// Proved D3D9 D3DLIGHTTYPE ordinals (FfpLightingSemantics.lean, R-VERIF-32.1).\nenum class FfpLightKind : std::uint8_t {\n  Point = 1u,\n  Spot = 2u,\n  Directional = 3u,\n};"
      export_fn Dxmt9Semantics.FfpLighting.ffpClipPlanesEnabled
        as "ffpClipPlanesEnabled"
        (keyClipMask : "std::uint32_t", ctxClipMask : "std::uint32_t") -> "bool"

      export_enum Dxmt9Semantics.FfpLighting.FfpFogKind as "FfpFogKind"
      verbatim "struct FfpFogDisabled {};\nstruct FfpTableFog {\n  FfpFogKind mode;\n};\nstruct FfpVertexFog {\n  FfpFogKind mode;\n};\nusing FfpFogSelection = std::variant<FfpFogDisabled, FfpTableFog, FfpVertexFog>;"
      export_fn Dxmt9Semantics.FfpLighting.resolveFfpFogSelection
        as "resolveFfpFogSelection"
        (fogEnable : "bool", rawTableMode : "std::uint32_t",
         rawVertexMode : "std::uint32_t") -> "FfpFogSelection"
        ctors (Dxmt9Semantics.FfpLighting.FfpFogSelection.disabled => "FfpFogDisabled{}")
        structs (Dxmt9Semantics.FfpLighting.FfpFogSelection.tableFog => "FfpTableFog" ["FfpFogKind"],
                 Dxmt9Semantics.FfpLighting.FfpFogSelection.vertexFog => "FfpVertexFog" ["FfpFogKind"])
      export_fn Dxmt9Semantics.FfpLighting.resolveFfpFogSourceWithProj
        as "resolveFfpFogSourceWithProj"
        (fogEnable : "bool", rawTableMode : "std::uint32_t",
         rawVertexMode : "std::uint32_t", preTransformed : "bool",
         projOrthoOrUnset : "bool") -> "std::uint32_t"

      verbatim "// Proved D3D9 shader loop-count clamp & IFC/BREAKC LLVM fcmp mapping\n// (ShaderControlFlowSemantics.lean, R-VERIF-36)."
      export_const Dxmt9Semantics.ShaderControlFlow.kMaxD3d9LoopIterations
        as "kMaxD3d9LoopIterations" : "std::int32_t"
      export_fn Dxmt9Semantics.ShaderControlFlow.clampD3d9LoopCount
        as "clampD3d9LoopCount" (rawCount : "std::int32_t") -> "std::int32_t"
      verbatim "// LLVM CmpInst::Predicate codes for D3D9 IFC/BREAKC controls 1..6 (0/other -> OEQ=1).\n// Note: BinaryKind::Ne (control 5) maps to FCMP_UNE (14), NOT FCMP_ONE (6),\n// matching IEEE-754/MSL `!=` semantics on NaN (R-VERIF-36.3).\ninline constexpr std::array<std::uint8_t, 16> kD3dCompareControlToLlvmFcmp = {{\n    1u, 2u, 1u, 3u, 4u, 14u, 5u, 1u, 1u, 1u, 1u, 1u, 1u, 1u, 1u, 1u\n}};"
      export_fn Dxmt9Semantics.ShaderControlFlow.d3dCompareControlToLlvmFcmp
        as "d3dCompareControlToLlvmFcmp" (rawControl : "std::uint32_t") -> "std::uint32_t"

      verbatim "// Proved FFP vertex skinning, point-sprite & point-scale Tier-2 ADTs\n// (FfpSkinningPointSemantics.lean, R-VERIF-37).\nstruct VertexBlendDisabled {};\nstruct VertexBlendIndexedRigid {};\nstruct VertexBlendWeighted {\n  std::uint8_t weightCount;\n  bool indexed;\n};\nusing VertexBlendPlan =\n    std::variant<VertexBlendDisabled, VertexBlendIndexedRigid, VertexBlendWeighted>;"
      export_fn Dxmt9Semantics.FfpSkinningPoint.resolveVertexBlendPlan
        as "resolveVertexBlendPlan"
        (rawVertexBlend : "std::uint32_t", indexedBlendEnable : "bool",
         hasBlendWeight : "bool", hasBlendIndices : "bool") -> "VertexBlendPlan"
        ctors (Dxmt9Semantics.FfpSkinningPoint.VertexBlendPlan.disabled => "VertexBlendDisabled{}",
               Dxmt9Semantics.FfpSkinningPoint.VertexBlendPlan.indexedRigid0Weight => "VertexBlendIndexedRigid{}")
        structs (Dxmt9Semantics.FfpSkinningPoint.VertexBlendPlan.weighted => "VertexBlendWeighted"
                   ["std::uint8_t", "bool"])
      export_fn Dxmt9Semantics.FfpSkinningPoint.blendMatrixUploadCount
        as "blendMatrixUploadCount"
        (rawVertexBlend : "std::uint32_t", indexedBlendEnable : "bool") -> "std::uint32_t"
      export_fn Dxmt9Semantics.FfpSkinningPoint.ffpTweenActive
        as "ffpTweenActive"
        (rawVertexBlend : "std::uint32_t", preTransformed : "bool",
         hasPosition1 : "bool", hasNormal1 : "bool") -> "bool"
      export_fn Dxmt9Semantics.FfpSkinningPoint.pointSpriteActive
        as "pointSpriteActive"
        (isPointPrimitive : "bool", pointSpriteEnable : "bool") -> "bool"
      export_fn Dxmt9Semantics.FfpSkinningPoint.pointScaleActive
        as "pointScaleActive"
        (preTransformed : "bool", pointScaleEnable : "bool") -> "bool"

      verbatim "// Proved FFP EMBM stage coupling, FFP sampler dimensionality, and PS projected\n// divisor lane (FfpSemantics.lean, R-VERIF-27.4)."
      export_enum Dxmt9Semantics.Ffp.FfpStageBumpMode as "FfpStageBumpMode"
      export_fn Dxmt9Semantics.Ffp.resolveFfpStageBumpMode
        as "resolveFfpStageBumpMode"
        (stage : "std::uint32_t", prevColorOp : "std::uint32_t") -> "FfpStageBumpMode"
      export_enum Dxmt9Semantics.Ffp.FfpSamplerKind as "FfpSamplerKind"
      export_fn Dxmt9Semantics.Ffp.resolveFfpSamplerKind
        as "resolveFfpSamplerKind"
        (rawTexType : "std::uint32_t") -> "FfpSamplerKind"
      export_fn Dxmt9Semantics.Ffp.ffpPsProjDivisorLane
        as "ffpPsProjDivisorLane"
        (rawFlags : "std::uint32_t", rawTexType : "std::uint32_t") -> "std::uint32_t"

      heading "F-SHADER-1.1..1.4: Shader ALU & Address-Rounding Dual-Backend Parity"
      export_enum Dxmt9Semantics.ShaderAluParity.AddressRoundMode as "AddressRoundMode"
      export_fn Dxmt9Semantics.ShaderAluParity.resolveAddressRoundMode
        as "resolveAddressRoundMode" (shaderMajor : "std::uint32_t") -> "AddressRoundMode"
      export_fn Dxmt9Semantics.ShaderAluParity.powExponentNeedsZeroGuard
        as "powExponentNeedsZeroGuard"
        (rhsIsHalf : "bool", rhsIsNonZeroConst : "bool") -> "bool"
      verbatim "// Proved SM-version-dependent EXPP lowering mode (ShaderAluParitySemantics.lean).\n// SM 1.x (major < 2): 4-component [2^floor(s), s - floor(s), 2^s, 1.0].\n// SM 2.0+ (major >= 2): partial-precision scalar exp2(s)."
      export_enum Dxmt9Semantics.ShaderAluParity.ExppLoweringMode as "ExppLoweringMode"
      export_fn Dxmt9Semantics.ShaderAluParity.resolveExppLoweringMode
        as "resolveExppLoweringMode" (shaderMajor : "std::uint32_t") -> "ExppLoweringMode"
      export_fn Dxmt9Semantics.ShaderAluParity.shouldSaturateShaderOutputOrd
        as "shouldSaturateShaderOutput"
        (isVertex : "bool", shaderMajor : "std::uint32_t",
         outputSemanticOrd : "std::uint8_t") -> "bool"

      heading "F-SHADER-2.2..2.3: Texture Sampling Projection, Controls & DSX/DSY Polarity"
      verbatim "inline constexpr int kDsxScreenPolarity = 1;\ninline constexpr int kDsyScreenPolarity = 1;"
      export_fn Dxmt9Semantics.D3dbcTexSample.shouldProjectTextureCoordFlat
        as "shouldProjectTextureCoord"
        (isProjectKind : "bool", projectedFlag : "bool", isCube : "bool") -> "bool"
      export_fn Dxmt9Semantics.D3dbcTexSample.sampleCoordLaneCountOrd
        as "sampleCoordLaneCount" (coreTextureType : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.D3dbcTexSample.stageAllowsTexOpOrd
        as "stageAllowsTexOp" (isPixelStage : "bool", texOpOrdinal : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.D3dbcTexSample.resolveTexControlsOrdinal
        as "resolveTexControlsOrdinal"
        (shaderMajor : "std::uint32_t", controls : "std::uint32_t") -> "std::uint8_t"

      heading "F-SHADER-4.2..4.3: Direct Constant Banks, Buffer Slots & ABI Sampler Masks"
      export_fn Dxmt9Semantics.ShaderBankAbi.vsDirectBankForReg
        as "vsDirectBankForReg" (reg : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.ShaderBankAbi.vsDirectBankStartReg
        as "vsDirectBankStartReg" (bank : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.ShaderBankAbi.vsDirectBankRegCount
        as "vsDirectBankRegCount" (bank : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.ShaderBankAbi.vsDirectBankLocalOffset
        as "vsDirectBankLocalOffset" (reg : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.ShaderBankAbi.vsDirectBankMetalSlot
        as "vsDirectBankMetalSlot" (bank : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.ShaderBankAbi.vsDirectBankFullMask
        as "vsDirectBankFullMask" (bank : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.ShaderBankAbi.psDirectBankMetalSlot
        as "psDirectBankMetalSlot" (bank : "std::uint32_t") -> "std::uint32_t"
      export_struct Dxmt9Semantics.ShaderBankAbi.VsBankUploadDecision as "VsBankUploadDecision"
        (useDummy : "bool" = "true", uploadBytes : "std::size_t" = "0u")
      verbatim "[[nodiscard]] inline constexpr std::uint32_t highestBitPos32(std::uint32_t mask) noexcept {\n  return mask == 0u ? 0u : (32u - static_cast<std::uint32_t>(std::countl_zero(mask)));\n}"
      export_fn Dxmt9Semantics.ShaderBankAbi.decideVsBankUpload
        as "decideVsBankUpload"
        (bankUsedMask : "std::uint32_t", bankStaleMask : "std::uint32_t",
         indexedOrUnknown : "bool", bankEverWritten : "bool",
         sliceValidInEpoch : "bool", uploadedBytes : "std::size_t") -> "VsBankUploadDecision"
        using (Dxmt9Semantics.ShaderBankAbi.highestBitPos32 => "highestBitPos32")
      export_fn Dxmt9Semantics.ShaderBankAbi.decideVsDirectBankUpload
        as "decideVsDirectBankUpload"
        (bank : "std::uint32_t", bankUsedMask : "std::uint32_t", bankStaleMask : "std::uint32_t",
         indexedOrUnknown : "bool", bankEverWritten : "bool",
         sliceValidInEpoch : "bool", uploadedBytes : "std::size_t") -> "VsBankUploadDecision"
        using (Dxmt9Semantics.ShaderBankAbi.highestBitPos32 => "highestBitPos32")
      export_enum Dxmt9Semantics.ShaderBankAbi.MslBufferRole as "MslBufferRole"
      export_fn Dxmt9Semantics.ShaderBankAbi.mslVsStreamSlot
        as "mslVsStreamSlot" (stream : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.ShaderBankAbi.canonicalBufferSlot
        as "canonicalBufferSlot"
        (isVs : "bool", role : "MslBufferRole", idx : "std::uint32_t") -> "std::optional<std::uint32_t>"
      export_struct Dxmt9Semantics.ShaderBankAbi.RuntimeAbiSamplerMasks as "RuntimeAbiSamplerMasks"
        (usedSamplerMask : "std::uint16_t", sampledDepthTextureMask : "std::uint16_t",
         sampledDepthUsedMask : "std::uint16_t", shadowCompareUsedMask : "std::uint16_t",
         halfSampleSafeMask : "std::uint16_t", fetch4SamplerMask : "std::uint16_t")
      export_fn Dxmt9Semantics.ShaderBankAbi.computeRuntimeAbiSamplerMasks
        as "computeRuntimeAbiSamplerMasks"
        (isPixelStage : "bool", rawUsedMask : "std::uint16_t", rawHalfSafe : "std::uint16_t",
         rawDepth : "std::uint16_t", rawShadow : "std::uint16_t", rawFetch4 : "std::uint16_t",
         fusedTileMask : "std::uint16_t", ctxLodBias : "bool") -> "RuntimeAbiSamplerMasks"

      heading "F-SHADER-5.1: Tight-Coupled D3DBC -> SSA IR Lowering SSOT"
      export_fn Dxmt9Semantics.D3dbc.d3dbcIsScalarBroadcastSwizzle
        as "d3dbcIsScalarBroadcastSwizzle" (tok : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.D3dbc.d3dbcSsaOpcodeWritesFirstOperand
        as "d3dbcSsaOpcodeWritesFirstOperand" (opcode : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.D3dbc.d3dbcMatrixDotLanes
        as "d3dbcMatrixDotLanes" (opcode : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.D3dbc.d3dbcCompareControlToBinOpOrd
        as "d3dbcCompareControlToBinOpOrd" (controls : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.D3dbc.d3dbcResolveEffectiveWriteMask
        as "d3dbcResolveEffectiveWriteMask"
        (rawMask : "std::uint32_t", regKindOrd : "std::uint32_t",
         regIndex : "std::uint32_t") -> "std::uint32_t"

      verbatim "// Proved Metal 4 mesh shader primitive emulation gate (MeshPrimitiveSemantics.lean)."
      export_enum Dxmt9Semantics.MeshPrimitive.MeshEmulationMode as "MeshEmulationMode"
      export_fn Dxmt9Semantics.MeshPrimitive.resolveMeshEmulationMode
        as "resolveMeshEmulationMode"
        (fillMode : "std::uint32_t", wrapActiveMask : "std::uint32_t",
         primType : "std::uint32_t") -> "MeshEmulationMode"
    }

end Dxmt9Semantics.Codegen
