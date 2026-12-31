import Dxmt9Semantics
import Dxmt9Semantics.Codegen.Common
import Dxmt9Semantics.Codegen.CppExtract

open Dxmt9Semantics.FormatLayout

namespace Dxmt9Semantics.Codegen

-- ============================================================================
-- Target 9: `src/d3d9/wire/generated/d3d9_format_layout_tables.generated.hpp`
-- ============================================================================

def emitFormatLayoutTablesHeader : String :=
  let allD3dFmts : List Nat :=
    [ 20, 21, 22, 23, 24, 25, 26, 27, 28, 30, 31, 32, 33, 34, 35, 36, 40, 41
    , 50, 51, 52, 60, 63, 64, 70, 71, 73, 75, 77, 79, 80, 81, 82, 83, 84, 85
    , 101, 102, 110, 111, 112, 113, 114, 115, 116
    , 826889281, 827611204, 842094158, 842094169, 843666497, 844388420, 844715353
    , 861165636, 875710020, 877942852, 894720068, 909198916, 1280070990, 1498831189
    , 1515474505
    ]
  let switchCases : List String :=
    allD3dFmts.filterMap fun f =>
      match lookupD3d9FormatLayout f with
      | some info =>
        some s!"    case {f}u:\n      return FormatLayoutInfo\{{info.blockWidth}u, {info.blockHeight}u, {info.blockBytes}u, {boolCpp info.compressed}, {boolCpp info.umaDirectUpload}, {boolCpp info.needsX8AlphaFill}};"
      | none => none
  let lookupFormatLayoutFn : String :=
    String.intercalate "\n" <|
      [ ""
      , "[[nodiscard]] inline constexpr std::optional<FormatLayoutInfo> lookupD3d9FormatLayout("
      , "    std::uint32_t d3dFmt) noexcept {"
      , "  switch (d3dFmt) {"
      ] ++ switchCases ++
      [ "    default:"
      , "      return std::nullopt;"
      , "  }"
      , "}" ]
  dxmt9_cpp_header%
    namespace "dxmt9::d3d9::generated"
    source "formal/lean/Dxmt9Semantics/{FormatLayout,FormatCaps}Semantics.lean (R-VERIF-34, R-VERIF-35)"
    {
      export_struct Dxmt9Semantics.FormatLayout.FormatLayoutInfo as "FormatLayoutInfo"
        (blockWidth : "std::uint8_t", blockHeight : "std::uint8_t", blockBytes : "std::uint8_t")

      raw_expr lookupFormatLayoutFn

      export_fn Dxmt9Semantics.FormatLayout.mipDimensionU32
        as "mipDimension"
        (dim : "std::uint32_t", level : "std::uint32_t") -> "std::uint32_t"

      export_fn Dxmt9Semantics.FormatLayout.formatRowPitch
        as "formatRowPitch64"
        (info : "const FormatLayoutInfo&", width : "std::uint32_t") -> "std::uint64_t"

      export_fn Dxmt9Semantics.FormatLayout.formatRowCount
        as "formatRowCount64"
        (info : "const FormatLayoutInfo&", height : "std::uint32_t") -> "std::uint64_t"

      export_fn Dxmt9Semantics.FormatLayout.lockSubrectByteOffsetFlat
        as "computeLockSubrectOffset"
        (blockWidth : "std::uint32_t", blockHeight : "std::uint32_t",
         blockBytes : "std::uint32_t", width : "std::uint32_t",
         height : "std::uint32_t", pitch : "std::uint32_t",
         left : "std::uint32_t", top : "std::uint32_t") -> "std::uint64_t"

      export_struct Dxmt9Semantics.FormatLayout.UmaUploadLayout as "UmaUploadLayout"

      export_fn Dxmt9Semantics.FormatLayout.computeDirectUmaUploadLayout
        as "computeDirectUmaUploadLayout"
        (d3dFmt : "std::uint32_t", width : "std::uint32_t",
         height : "std::uint32_t") -> "std::optional<UmaUploadLayout>"
        wide64
        using (Dxmt9Semantics.FormatLayout.lookupD3d9FormatLayout => "lookupD3d9FormatLayout")

      verbatim "// Proved raw D3DFORMAT depth-stencil & stencil-aspect classifiers (R-VERIF-34.3)."
      export_fn Dxmt9Semantics.FormatLayout.isDepthStencilD3dFormat
        as "isDepthStencilD3dFormat" (d3dFmt : "std::uint32_t") -> "bool"

      export_fn Dxmt9Semantics.FormatLayout.hasStencilD3dFormat
        as "hasStencilD3dFormat" (d3dFmt : "std::uint32_t") -> "bool"

      verbatim "// Proved PE CheckDeviceFormat capability gates (FormatCapsSemantics.lean, R-VERIF-35.3)."
      export_fn Dxmt9Semantics.FormatCaps.isDepthAsTextureAllowed
        as "isDepthAsTextureAllowed" (d3dFmt : "std::uint32_t") -> "bool"

      export_fn Dxmt9Semantics.FormatCaps.isAutogenQueryAllowed
        as "isAutogenQueryAllowed"
        (usageDynamic : "bool", d3dRtype : "std::uint32_t") -> "bool"

      heading "F-CAPS-1.1..1.3: Factory Validation & Capability Cross-Consistency Algebra"

      export_enum Dxmt9Semantics.FactoryCapsAlgebra.FactoryCheckOutcome as "FactoryCheckOutcome"

      export_struct Dxmt9Semantics.FactoryCapsAlgebra.ShaderModelCaps as "ShaderModelCaps"
        (vsVersion : "std::uint32_t" = "0xfffe0300u",
         psVersion : "std::uint32_t" = "0xffff0300u",
         supportsVs20 : "bool" = "true",
         supportsPs20 : "bool" = "true",
         maxVsConst : "std::uint32_t" = "256u")

      export_fn Dxmt9Semantics.FactoryCapsAlgebra.isKnownDeviceType
        as "isKnownFactoryDeviceType" (rawDevType : "std::uint32_t") -> "bool"

      export_fn Dxmt9Semantics.FactoryCapsAlgebra.validateFactoryAdapterAndDevType
        as "validateFactoryAdapterAndDevType"
        (adapter : "std::uint32_t", adapterCount : "std::uint32_t",
         rawDevType : "std::uint32_t") -> "FactoryCheckOutcome"

      export_fn Dxmt9Semantics.FactoryCapsAlgebra.isDisplayModeFormat
        as "isFactoryDisplayModeFormat" (rawFmt : "std::uint32_t") -> "bool"

      export_fn Dxmt9Semantics.FactoryCapsAlgebra.checkDeviceTypePair
        as "checkDeviceTypePair"
        (adapter : "std::uint32_t", adapterCount : "std::uint32_t",
         rawDevType : "std::uint32_t", adapterFmt : "std::uint32_t",
         backBufFmt : "std::uint32_t", windowed : "bool") -> "FactoryCheckOutcome"
        default "FactoryCheckOutcome::NotAvailable"

      export_fn Dxmt9Semantics.FactoryCapsAlgebra.dsBitDepth
        as "factoryDsBitDepth" (dsFmt : "std::uint32_t") -> "std::uint32_t"

      export_fn Dxmt9Semantics.FactoryCapsAlgebra.isDepthStencilFormatCompatible
        as "isDepthStencilFormatCompatible"
        (rtFmt : "std::uint32_t", dsFmt : "std::uint32_t") -> "bool"

      export_fn Dxmt9Semantics.FactoryCapsAlgebra.checkDepthStencilMatch
        as "checkDepthStencilMatch"
        (adapter : "std::uint32_t", adapterCount : "std::uint32_t",
         rawDevType : "std::uint32_t", rtFmt : "std::uint32_t",
         dsFmt : "std::uint32_t") -> "FactoryCheckOutcome"
        default "FactoryCheckOutcome::NotAvailable"

      export_fn Dxmt9Semantics.FactoryCapsAlgebra.isYuvFourcc
        as "isYuvFourcc" (fmt : "std::uint32_t") -> "bool"

      export_fn Dxmt9Semantics.FactoryCapsAlgebra.isStretchRgbTarget
        as "isStretchRgbTarget" (fmt : "std::uint32_t") -> "bool"

      export_fn Dxmt9Semantics.FactoryCapsAlgebra.canConvertFormatPair
        as "canConvertFormatPair"
        (srcFmt : "std::uint32_t", dstFmt : "std::uint32_t") -> "bool"

      export_fn Dxmt9Semantics.FactoryCapsAlgebra.checkFormatConversion
        as "checkFormatConversion"
        (adapter : "std::uint32_t", adapterCount : "std::uint32_t",
         rawDevType : "std::uint32_t", srcFmt : "std::uint32_t",
         dstFmt : "std::uint32_t") -> "FactoryCheckOutcome"
        default "FactoryCheckOutcome::NotAvailable"

      export_fn Dxmt9Semantics.FactoryCapsAlgebra.resolveShaderModelCaps
        as "resolveShaderModelCaps" (rawSetting : "std::uint32_t") -> "ShaderModelCaps"
    }

end Dxmt9Semantics.Codegen
