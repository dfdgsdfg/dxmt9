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

end Dxmt9Semantics.Codegen
