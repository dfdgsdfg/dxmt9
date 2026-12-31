import Dxmt9Semantics
import Dxmt9Semantics.Codegen.CppExtract

namespace Dxmt9Semantics.Codegen

-- ============================================================================
-- Target 7b: `src/dxmt9/shader/generated/dxmt9_pp_narrow_tables.generated.hpp`
-- ============================================================================

def emitPpNarrowTablesHeader : String :=
  dxmt9_cpp_header%
    namespace "dxmt9::ir::generated"
    source "formal/lean/Dxmt9Semantics/PpNarrowPolicySemantics.lean (R-VERIF-28, F-SHADER-4.1)"
    {
      export_struct Dxmt9Semantics.PpNarrowPolicy.PpTernaryBackpropMasks as "PpTernaryBackpropMasks"
        (aMask : "std::uint8_t", bMask : "std::uint8_t", cMask : "std::uint8_t")
      export_enum Dxmt9Semantics.PpNarrowPolicy.PpBoundaryAction as "PpBoundaryAction"
      export_fn Dxmt9Semantics.PpNarrowPolicy.ppIsFp16SafeUnaryOrd
        as "ppIsFp16SafeUnaryOrd" (op : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.PpNarrowPolicy.ppIsFp16SafeBinaryOrd
        as "ppIsFp16SafeBinaryOrd" (op : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.PpNarrowPolicy.ppIsFp16SafeTernaryOrd
        as "ppIsFp16SafeTernaryOrd" (op : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.PpNarrowPolicy.ppIsCmpBinaryOrd
        as "ppIsCmpBinaryOrd" (op : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.PpNarrowPolicy.ppIsPrecisionHazardUnaryOrd
        as "ppIsPrecisionHazardUnaryOrd" (op : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.PpNarrowPolicy.ppIsPrecisionHazardBinaryOrd
        as "ppIsPrecisionHazardBinaryOrd" (op : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.PpNarrowPolicy.ppIsUnboundedUnaryOrd
        as "ppIsUnboundedUnaryOrd" (op : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.PpNarrowPolicy.ppIsUnboundedBinaryOrd
        as "ppIsUnboundedBinaryOrd" (op : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.PpNarrowPolicy.ppIsRangeClampUnaryOrd
        as "ppIsRangeClampUnaryOrd" (op : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.PpNarrowPolicy.ppIsRangeClampBinaryOrd
        as "ppIsRangeClampBinaryOrd" (op : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.PpNarrowPolicy.ppUnaryBackpropMask
        as "ppUnaryBackpropMask" (op : "std::uint32_t", m : "std::uint8_t") -> "std::uint8_t"
      export_fn Dxmt9Semantics.PpNarrowPolicy.ppBinaryBackpropMask
        as "ppBinaryBackpropMask" (op : "std::uint32_t", m : "std::uint8_t") -> "std::uint8_t"
      export_fn Dxmt9Semantics.PpNarrowPolicy.ppTernaryBackpropMasks
        as "ppTernaryBackpropMasks"
        (op : "std::uint32_t", m : "std::uint8_t") -> "PpTernaryBackpropMasks"
      export_fn Dxmt9Semantics.PpNarrowPolicy.ppWriteMaskMergeBackpropBase
        as "ppWriteMaskMergeBackpropBase"
        (m : "std::uint8_t", wm : "std::uint8_t") -> "std::uint8_t"
      export_fn Dxmt9Semantics.PpNarrowPolicy.ppWriteMaskMergeBackpropVal
        as "ppWriteMaskMergeBackpropVal"
        (m : "std::uint8_t", wm : "std::uint8_t") -> "std::uint8_t"
      export_fn Dxmt9Semantics.PpNarrowPolicy.ppSwizzleBackpropMask
        as "ppSwizzleBackpropMask"
        (m : "std::uint8_t", l0 : "std::uint8_t", l1 : "std::uint8_t",
         l2 : "std::uint8_t", l3 : "std::uint8_t", outLanes : "std::uint8_t") -> "std::uint8_t"
      export_fn Dxmt9Semantics.PpNarrowPolicy.ppExtractLaneBackpropMask
        as "ppExtractLaneBackpropMask"
        (m : "std::uint8_t", lane : "std::uint8_t") -> "std::uint8_t"
      export_fn Dxmt9Semantics.PpNarrowPolicy.ppSampleHalfEligible
        as "ppSampleHalfEligible"
        (hasFusedTile : "bool", isHalfSafe : "bool", isDepth : "bool",
         isShadow : "bool", isFetch4TwoD : "bool") -> "bool"
      export_fn Dxmt9Semantics.PpNarrowPolicy.ppCanElidePreCastF32ToF16
        as "ppCanElidePreCastF32ToF16"
        (isCastF32ToF16 : "bool", srcNarrowed : "bool") -> "bool"
      export_fn Dxmt9Semantics.PpNarrowPolicy.ppResolveBoundaryAction
        as "ppResolveBoundaryAction"
        (haveIsF16 : "bool", wantIsF16 : "bool", isExactF16Const : "bool") -> "PpBoundaryAction"
      export_fn Dxmt9Semantics.PpNarrowPolicy.ppBoundaryActionInsertsCast
        as "ppBoundaryActionInsertsCast"
        (act : "PpBoundaryAction") -> "bool"
    }

end Dxmt9Semantics.Codegen
