import Dxmt9Semantics
import Dxmt9Semantics.Codegen.Common
import Dxmt9Semantics.Codegen.CppExtract

open Dxmt9Semantics.Opt

namespace Dxmt9Semantics.Codegen

def emitOptTablesHeader : String :=
  let sampleRow (is3d : Bool) : String :=
    let r00 := sampleTexDemandedCoordMask is3d false false
    let r01 := sampleTexDemandedCoordMask is3d false true
    let r10 := sampleTexDemandedCoordMask is3d true false
    let r11 := sampleTexDemandedCoordMask is3d true true
    s!"    \{\{\{\{{r00}u, {r01}u}}, \{\{{r10}u, {r11}u}}}},"
  let sampleTableBlock : String :=
    joinLines
      [ "// Proved SampleTex demanded coordinate lane mask [is3d][mayCompareZ][needsW] (R-VERIF-28.1)."
      , "inline constexpr std::array<std::array<std::array<std::uint8_t, 2>, 2>, 2>"
      , "    kSampleTexCoordMaskTable = {{"
      , sampleRow false
      , sampleRow true
      , "}};" ]
  let shadowRows : List String :=
    (List.finRange 16).map fun m1 =>
      let cols := (List.finRange 16).map fun m2 =>
        match classifyWriteMaskShadow m1 m2 with
        | .shadowInner => "1u"
        | .keep => "0u"
      s!"    \{\{{String.intercalate ", " cols}}},"
  let shadowTableBlock : String :=
    joinLines <|
      [ ""
      , "// Proved WriteMaskMerge shadow table [innerMask][outerMask] (R-VERIF-28.1)."
      , "// Value is 1u iff (innerMask & ~outerMask) == 0."
      , "inline constexpr std::array<std::array<std::uint8_t, 16>, 16> kWriteMaskShadowTable = {{"
      ] ++ shadowRows ++
      [ "}};" ]
  let powCols : String :=
    String.intercalate ", " ((List.range 17).map fun k => s!"{powStrengthReduceKind k}u")
  let powTableBlock : String :=
    joinLines
      [ ""
      , "inline constexpr std::array<std::uint8_t, 17> kPowStrengthReduceKindTable = {{"
      , s!"    {powCols}"
      , "}};" ]
  dxmt9_cpp_header%
    namespace "dxmt9::ir::generated"
    source "formal/lean/Dxmt9Semantics/OptSemantics.lean (R-VERIF-28)"
    includes ("<array>")
    {
      raw_expr sampleTableBlock
      export_fn Dxmt9Semantics.Opt.sampleTexDemandedCoordMask
        as "sampleTexDemandedCoordMask"
        (is3d : "bool", mayCompareZ : "bool", needsW : "bool") -> "std::uint8_t"

      verbatim "// Proved SM 1.x pre-ABI unresolved-sampler-aware coordinate/derivative demand masks\n// (OptSemantics.lean, R-VERIF-28.1). declaredTexType uses core::TextureType ordinals\n// (0=TwoD, 1=Cube, 2=Volume, 3=Array2D)."
      export_fn Dxmt9Semantics.Opt.isSm1UnresolvedSampler
        as "isSm1UnresolvedSampler"
        (isPixelStage : "bool", shaderMajor : "std::uint32_t", hasAbiContract : "bool") -> "bool"
      export_fn Dxmt9Semantics.Opt.effectiveSampleTexIs3d
        as "effectiveSampleTexIs3d"
        (isPixelStage : "bool", shaderMajor : "std::uint32_t",
         hasAbiContract : "bool", declaredTexType : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.Opt.sampleTexDemandedCoordMaskEx
        as "sampleTexDemandedCoordMaskEx"
        (isPixelStage : "bool", shaderMajor : "std::uint32_t", hasAbiContract : "bool",
         declaredTexType : "std::uint32_t", mayCompareZ : "bool", needsW : "bool") -> "std::uint8_t"
      export_fn Dxmt9Semantics.Opt.sampleTexDemandedCoordMaskFull
        as "sampleTexDemandedCoordMaskFull"
        (isPixelStage : "bool", shaderMajor : "std::uint32_t", hasAbiContract : "bool",
         declaredTexType : "std::uint32_t", abiShadowCompareBit : "bool",
         preserveShadowCompareZ : "bool", sampleKind : "std::uint32_t",
         projected : "bool", hasExplicitBiasOrLod : "bool") -> "std::uint8_t"
      export_enum Dxmt9Semantics.Opt.OptDemandPassKind as "OptDemandPassKind"
      export_fn Dxmt9Semantics.Opt.preserveShadowCompareZForPass
        as "preserveShadowCompareZForPass" (pass : "OptDemandPassKind") -> "bool"
        default "true"
      export_fn Dxmt9Semantics.Opt.sampleTexDemandedCoordMaskForPass
        as "sampleTexDemandedCoordMaskForPass"
        (pass : "OptDemandPassKind", isPixelStage : "bool", shaderMajor : "std::uint32_t",
         hasAbiContract : "bool", declaredTexType : "std::uint32_t",
         abiShadowCompareBit : "bool", sampleKind : "std::uint32_t",
         projected : "bool", hasExplicitBiasOrLod : "bool") -> "std::uint8_t"
      export_fn Dxmt9Semantics.Opt.sampleTexDemandedDerivMaskEx
        as "sampleTexDemandedDerivMaskEx"
        (isPixelStage : "bool", shaderMajor : "std::uint32_t",
         hasAbiContract : "bool", declaredTexType : "std::uint32_t") -> "std::uint8_t"

      raw_expr shadowTableBlock
      export_fn Dxmt9Semantics.Opt.writeMaskShadowsInnerNat
        as "writeMaskShadowsInner"
        (innerMask : "std::uint8_t", outerMask : "std::uint8_t") -> "bool"

      verbatim "// Proved integer Pow(x, k) strength reduction kind for k in 0..16 (R-VERIF-28.3).\n// Only sound on Metal when base x is proven >= 0.0f.\nenum class PowStrengthReduceKind : std::uint8_t {\n  Keep = 0,\n  Identity = 1,\n  Square = 2,\n  Cube = 3,\n  Pow4 = 4,\n  Pow8 = 5,\n  Pow16 = 6,\n};"
      raw_expr powTableBlock
      export_fn Dxmt9Semantics.Opt.classifyPowStrengthReduceOrd
        as "classifyPowStrengthReduceOrd"
        (expNat : "std::uint32_t") -> "std::uint8_t"
      verbatim "[[nodiscard]] inline constexpr PowStrengthReduceKind classifyPowStrengthReduce(\n    std::uint32_t expNat) noexcept {\n  return static_cast<PowStrengthReduceKind>(classifyPowStrengthReduceOrd(expNat));\n}"

      heading "Unified `Vlk` Interval Abstract Interpretation Kernel (R-VERIF-28.2 / SSOT)"
      export_fn Dxmt9Semantics.Opt.f32BitsGe1e6
        as "f32BitsGe1e6" (b : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.Opt.f32BitsAbsGe1e3
        as "f32BitsAbsGe1e3" (b : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.Opt.f32BitsGe0
        as "f32BitsGe0" (b : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.Opt.f32BitsLe1
        as "f32BitsLe1" (b : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.Opt.mkVlk
        as "mkVlk" (lb : "std::uint8_t", ubLe1 : "bool") -> "std::uint8_t"
      export_fn Dxmt9Semantics.Opt.vlkLb
        as "vlkLb" (v : "std::uint8_t") -> "std::uint8_t"
      export_fn Dxmt9Semantics.Opt.vlkUbLe1
        as "vlkUbLe1" (v : "std::uint8_t") -> "bool"
      export_fn Dxmt9Semantics.Opt.vlkFromConstF32Bits
        as "vlkFromConstF32Bits" (b : "std::uint32_t") -> "std::uint8_t"
      export_fn Dxmt9Semantics.Opt.vlkJoin
        as "vlkJoin" (a : "std::uint8_t", b : "std::uint8_t") -> "std::uint8_t"
      export_fn Dxmt9Semantics.Opt.vlkSatisfiesGe0
        as "vlkSatisfiesGe0" (v : "std::uint8_t") -> "bool"
      export_fn Dxmt9Semantics.Opt.vlkSatisfiesGe1e6
        as "vlkSatisfiesGe1e6" (v : "std::uint8_t") -> "bool"
      export_fn Dxmt9Semantics.Opt.vlkSatisfiesLe1
        as "vlkSatisfiesLe1" (v : "std::uint8_t") -> "bool"
      export_fn Dxmt9Semantics.Opt.vlkSatisfiesUnit01
        as "vlkSatisfiesUnit01" (v : "std::uint8_t") -> "bool"
      export_fn Dxmt9Semantics.Opt.vlkTransferUnary
        as "vlkTransferUnary"
        (unaryOpOrd : "std::uint32_t", srcVlk : "std::uint8_t") -> "std::uint8_t"
      export_fn Dxmt9Semantics.Opt.vlkTransferBinary
        as "vlkTransferBinary"
        (binOpOrd : "std::uint32_t", lhsVlk : "std::uint8_t", rhsVlk : "std::uint8_t",
         sameOperand : "bool", lhsIsConstOne : "bool") -> "std::uint8_t"
      export_fn Dxmt9Semantics.Opt.vlkTransferTernary
        as "vlkTransferTernary"
        (ternOpOrd : "std::uint32_t", aVlk : "std::uint8_t", bVlk : "std::uint8_t",
         cVlk : "std::uint8_t", sameAB : "bool") -> "std::uint8_t"
    }

end Dxmt9Semantics.Codegen
