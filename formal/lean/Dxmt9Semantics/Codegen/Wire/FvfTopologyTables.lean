import Dxmt9Semantics
import Dxmt9Semantics.Codegen.Common
import Dxmt9Semantics.Codegen.CppExtract

open Dxmt9Semantics.FvfTopology

namespace Dxmt9Semantics.Codegen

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

end Dxmt9Semantics.Codegen
