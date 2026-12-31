import Dxmt9Semantics
import Dxmt9Semantics.Codegen.Common
import Dxmt9Semantics.Codegen.CppExtract

open Dxmt9Semantics.D3dbc

namespace Dxmt9Semantics.Codegen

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

end Dxmt9Semantics.Codegen
