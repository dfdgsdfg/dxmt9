import Dxmt9Semantics
import Dxmt9Semantics.Codegen.CppExtract

open Dxmt9Semantics.FvfTopology

namespace Dxmt9Semantics.Codegen

def emitFvfTopologyTablesHeader : String :=
  let tcRows : List String :=
    (List.finRange 4).map fun b =>
      let f := decodeFvfTexcoordFormat b
      s!"    \{{f.declType}u, {f.components}u, {f.byteSize}u},"
  let tcTableBlock : String :=
    String.intercalate "\n" <|
      [ ""
      , "// Proved D3D9 2-bit D3DFVF_TEXTUREFORMAT* table: 0->FLOAT2, 1->FLOAT3, 2->FLOAT4, 3->FLOAT1."
      , "inline constexpr std::array<FvfTexcoordFormat, 4> kFvfTexcoordFormatTable = {{"
      ] ++ tcRows ++
      [ "}};" ]
  dxmt9_cpp_header%
    namespace "dxmt9::d3d9::generated"
    source "formal/lean/Dxmt9Semantics/FvfTopologySemantics.lean (R-VERIF-30)"
    includes ("<array>")
    {
      verbatim "// Proved D3D9 FVF position classification using exact D3DFVF_POSITION_MASK = 0x400E\n// (R-VERIF-30.1). Distinguishes D3DFVF_XYZW (0x4002) from D3DFVF_XYZ (0x0002)."
      export_enum Dxmt9Semantics.FvfTopology.FvfPositionKind as "FvfPositionKind"

      export_struct Dxmt9Semantics.FvfTopology.FvfPositionInfo as "FvfPositionInfo"
        (declType : "std::uint8_t", usage : "std::uint8_t",
         byteSize : "std::uint8_t", betaCount : "std::uint8_t")

      export_fn Dxmt9Semantics.FvfTopology.lookupFvfPosition
        as "lookupFvfPosition" (rawFvf : "std::uint32_t") -> "std::optional<FvfPositionInfo>"

      export_struct Dxmt9Semantics.FvfTopology.FvfTexcoordFormat as "FvfTexcoordFormat"
        (declType : "std::uint8_t", components : "std::uint8_t", byteSize : "std::uint8_t")

      raw_expr tcTableBlock

      export_fn Dxmt9Semantics.FvfTopology.lookupFvfTexcoordFormat
        as "lookupFvfTexcoordFormat"
        (rawFvf : "std::uint32_t", texStage : "std::uint32_t") -> "FvfTexcoordFormat"

      verbatim "// Proved D3D9 primitive topology vertex/index count (R-VERIF-30.2).\n// Returns 0u for primitiveCount == 0 across all valid topologies, and\n// std::nullopt for invalid primitive types or 32-bit overflow."
      export_fn Dxmt9Semantics.FvfTopology.checkedPrimitiveVertexCount
        as "checkedPrimitiveVertexCount"
        (d3dPrimitiveType : "std::uint32_t", primitiveCount : "std::uint32_t")
        -> "std::optional<std::uint32_t>"
        wide64

      heading "F-BACK-5.1: Shared-Ring Flat Opcode Framing, OP_WRAP & Producer Identity"

      export_const Dxmt9Semantics.FlatOpcodeCodec.kMinOpcode as "kFlatCodecMinOpcode" : "std::uint32_t"
      export_const Dxmt9Semantics.FlatOpcodeCodec.kMaxOpcode as "kFlatCodecMaxOpcode" : "std::uint32_t"
      export_const Dxmt9Semantics.FlatOpcodeCodec.kOpWrap as "kFlatCodecOpWrap" : "std::uint32_t"

      export_fn Dxmt9Semantics.FlatOpcodeCodec.alignUp8
        as "alignUp8" (bytes : "std::uint64_t") -> "std::uint64_t"

      export_fn Dxmt9Semantics.FlatOpcodeCodec.totalFrameBytes
        as "flatPacketFrameBytes" (payloadBytes : "std::uint32_t") -> "std::uint64_t"

      export_fn Dxmt9Semantics.FlatOpcodeCodec.validateFlatRecordHeader
        as "validateFlatRecordHeader"
        (opcode : "std::uint32_t", payloadBytes : "std::uint32_t",
         remainingBytes : "std::uint64_t") -> "bool"

      export_fn Dxmt9Semantics.FlatOpcodeCodec.producerIdentityImportable
        as "producerIdentityImportable"
        (firstEvent : "std::uint64_t", lastEvent : "std::uint64_t",
         firstSource : "std::uint64_t", lastSource : "std::uint64_t") -> "bool"

      verbatim "// F-REC-1.2: Public vs. internal UP post-draw stream0/IB reset predicates (R-CORE-REC-7.72).\n// Kind ordinals: 0=PublicNonIndexed, 1=PublicIndexed, 2=InternalRegularLowering."
      export_fn Dxmt9Semantics.FlatOpcodeCodec.upPostDrawClearsStream0
        as "upPostDrawClearsStream0"
        (upKindOrd : "std::uint8_t", admitted : "bool") -> "bool"

      export_fn Dxmt9Semantics.FlatOpcodeCodec.upPostDrawClearsIndexBuffer
        as "upPostDrawClearsIndexBuffer"
        (upKindOrd : "std::uint8_t", admitted : "bool") -> "bool"
    }

end Dxmt9Semantics.Codegen
