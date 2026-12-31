import Dxmt9Semantics
import Dxmt9Semantics.Codegen.Common
import Dxmt9Semantics.Codegen.CppExtract

namespace Dxmt9Semantics.Codegen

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
