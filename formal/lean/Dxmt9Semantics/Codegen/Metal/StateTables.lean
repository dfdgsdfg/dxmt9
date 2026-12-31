import Dxmt9Semantics
import Dxmt9Rings.BumpRingPolicy
import Dxmt9Semantics.Codegen.Common
import Dxmt9Semantics.Codegen.CppExtract

open Dxmt9Semantics.Coord
open Dxmt9Semantics.StateFormat
open Dxmt9Semantics.Sampler
open Dxmt9Semantics.ResourceCopy

namespace Dxmt9Semantics.Codegen

-- ============================================================================
-- Target 2: `src/dxmt9/metal_base/generated/dxmt9_state_tables.generated.hpp`
-- ============================================================================

private def cppCompare : MetalCompare → String
  | .never => "metal_base::CompareFunction::Never"
  | .less => "metal_base::CompareFunction::Less"
  | .equal => "metal_base::CompareFunction::Equal"
  | .lessEqual => "metal_base::CompareFunction::LessEqual"
  | .greater => "metal_base::CompareFunction::Greater"
  | .notEqual => "metal_base::CompareFunction::NotEqual"
  | .greaterEqual => "metal_base::CompareFunction::GreaterEqual"
  | .always => "metal_base::CompareFunction::Always"

private def d3dCompareOfNat? : Nat → Option D3dCompare
  | 1 => some .never
  | 2 => some .less
  | 3 => some .equal
  | 4 => some .lessEqual
  | 5 => some .greater
  | 6 => some .notEqual
  | 7 => some .greaterEqual
  | 8 => some .always
  | _ => none

private def cppBlendOp : MetalBlendOp → String
  | .add => "metal_base::BlendOperation::Add"
  | .subtract => "metal_base::BlendOperation::Subtract"
  | .reverseSubtract => "metal_base::BlendOperation::ReverseSubtract"
  | .min => "metal_base::BlendOperation::Min"
  | .max => "metal_base::BlendOperation::Max"

private def d3dBlendOpOfNat? : Nat → Option D3dBlendOp
  | 1 => some .add
  | 2 => some .subtract
  | 3 => some .revSubtract
  | 4 => some .min
  | 5 => some .max
  | _ => none

private def cppBlendFactor : MetalBlendFactor → String
  | .zero => "metal_base::BlendFactor::Zero"
  | .one => "metal_base::BlendFactor::One"
  | .sourceColor => "metal_base::BlendFactor::SourceColor"
  | .oneMinusSourceColor => "metal_base::BlendFactor::OneMinusSourceColor"
  | .sourceAlpha => "metal_base::BlendFactor::SourceAlpha"
  | .oneMinusSourceAlpha => "metal_base::BlendFactor::OneMinusSourceAlpha"
  | .destinationColor => "metal_base::BlendFactor::DestinationColor"
  | .oneMinusDestinationColor => "metal_base::BlendFactor::OneMinusDestinationColor"
  | .destinationAlpha => "metal_base::BlendFactor::DestinationAlpha"
  | .oneMinusDestinationAlpha => "metal_base::BlendFactor::OneMinusDestinationAlpha"
  | .sourceAlphaSaturated => "metal_base::BlendFactor::SourceAlphaSaturated"
  | .blendColor => "metal_base::BlendFactor::BlendColor"
  | .oneMinusBlendColor => "metal_base::BlendFactor::OneMinusBlendColor"
  | .blendAlpha => "metal_base::BlendFactor::BlendAlpha"
  | .oneMinusBlendAlpha => "metal_base::BlendFactor::OneMinusBlendAlpha"

private def d3dBlendFactorOfNat? : Nat → Option D3dBlendFactor
  | 1 => some .zero
  | 2 => some .one
  | 3 => some .srcColor
  | 4 => some .invSrcColor
  | 5 => some .srcAlpha
  | 6 => some .invSrcAlpha
  | 7 => some .destAlpha
  | 8 => some .invDestAlpha
  | 9 => some .destColor
  | 10 => some .invDestColor
  | 11 => some .srcAlphaSat
  | 12 => some .bothSrcAlpha
  | 13 => some .bothInvSrcAlpha
  | 14 => some .blendFactor
  | 15 => some .invBlendFactor
  | _ => none

private def d3dBlendFactorNat : D3dBlendFactor → Nat
  | .zero => 1
  | .one => 2
  | .srcColor => 3
  | .invSrcColor => 4
  | .srcAlpha => 5
  | .invSrcAlpha => 6
  | .destAlpha => 7
  | .invDestAlpha => 8
  | .destColor => 9
  | .invDestColor => 10
  | .srcAlphaSat => 11
  | .bothSrcAlpha => 12
  | .bothInvSrcAlpha => 13
  | .blendFactor => 14
  | .invBlendFactor => 15

private def cppCull : MetalCullMode → String
  | .none => "metal_base::CullMode::None"
  | .front => "metal_base::CullMode::Front"
  | .back => "metal_base::CullMode::Back"

private def d3dCullOfNat? : Nat → Option D3dCullMode
  | 1 => some .none
  | 2 => some .cw
  | 3 => some .ccw
  | _ => none

private def cppStencilOp : MetalStencilOp → String
  | .keep => "metal_base::StencilOperation::Keep"
  | .zero => "metal_base::StencilOperation::Zero"
  | .replace => "metal_base::StencilOperation::Replace"
  | .incrementClamp => "metal_base::StencilOperation::IncrementClamp"
  | .decrementClamp => "metal_base::StencilOperation::DecrementClamp"
  | .invert => "metal_base::StencilOperation::Invert"
  | .incrementWrap => "metal_base::StencilOperation::IncrementWrap"
  | .decrementWrap => "metal_base::StencilOperation::DecrementWrap"

private def d3dStencilOpOfNat? : Nat → Option D3dStencilOp
  | 1 => some .keep
  | 2 => some .zero
  | 3 => some .replace
  | 4 => some .incrSat
  | 5 => some .decrSat
  | 6 => some .invert
  | 7 => some .incr
  | 8 => some .decr
  | _ => none

private def cppSwizzle : MetalSwizzle → String
  | .zero => "metal_base::TextureSwizzle::Zero"
  | .one => "metal_base::TextureSwizzle::One"
  | .red => "metal_base::TextureSwizzle::Red"
  | .green => "metal_base::TextureSwizzle::Green"
  | .blue => "metal_base::TextureSwizzle::Blue"
  | .alpha => "metal_base::TextureSwizzle::Alpha"

private def cppPixelFormat : MetalPixelFormat → String
  | .bgra8Unorm => "metal_base::PixelFormat::BGRA8Unorm"
  | .bgra8UnormSrgb => "metal_base::PixelFormat::BGRA8Unorm_sRGB"
  | .bgrx8Unorm => "metal_base::PixelFormat::BGRX8Unorm"
  | .bgrx8UnormSrgb => "metal_base::PixelFormat::BGRX8Unorm_sRGB"
  | .rgba8Unorm => "metal_base::PixelFormat::RGBA8Unorm"
  | .rgba8UnormSrgb => "metal_base::PixelFormat::RGBA8Unorm_sRGB"
  | .b5g6r5Unorm => "metal_base::PixelFormat::B5G6R5Unorm"
  | .bgr5a1Unorm => "metal_base::PixelFormat::BGR5A1Unorm"
  | .abgr4Unorm => "metal_base::PixelFormat::ABGR4Unorm"
  | .a8Unorm => "metal_base::PixelFormat::A8Unorm"
  | .r8Unorm => "metal_base::PixelFormat::R8Unorm"
  | .r8UnormSrgb => "metal_base::PixelFormat::R8Unorm_sRGB"
  | .r16Unorm => "metal_base::PixelFormat::R16Unorm"
  | .r16Float => "metal_base::PixelFormat::R16Float"
  | .r32Float => "metal_base::PixelFormat::R32Float"
  | .rg8Unorm => "metal_base::PixelFormat::RG8Unorm"
  | .rg8UnormSrgb => "metal_base::PixelFormat::RG8Unorm_sRGB"
  | .rg8Snorm => "metal_base::PixelFormat::RG8Snorm"
  | .rg16Unorm => "metal_base::PixelFormat::RG16Unorm"
  | .rg16Snorm => "metal_base::PixelFormat::RG16Snorm"
  | .rg16Float => "metal_base::PixelFormat::RG16Float"
  | .rg32Float => "metal_base::PixelFormat::RG32Float"
  | .rgba8Snorm => "metal_base::PixelFormat::RGBA8Snorm"
  | .rgba16Unorm => "metal_base::PixelFormat::RGBA16Unorm"
  | .rgba16Snorm => "metal_base::PixelFormat::RGBA16Snorm"
  | .rgba16Float => "metal_base::PixelFormat::RGBA16Float"
  | .rgba32Float => "metal_base::PixelFormat::RGBA32Float"
  | .rgb10a2Unorm => "metal_base::PixelFormat::RGB10A2Unorm"
  | .bgr10a2Unorm => "metal_base::PixelFormat::BGR10A2Unorm"
  | .bc1Rgba => "metal_base::PixelFormat::BC1_RGBA"
  | .bc1RgbaSrgb => "metal_base::PixelFormat::BC1_RGBA_sRGB"
  | .bc2Rgba => "metal_base::PixelFormat::BC2_RGBA"
  | .bc2RgbaSrgb => "metal_base::PixelFormat::BC2_RGBA_sRGB"
  | .bc3Rgba => "metal_base::PixelFormat::BC3_RGBA"
  | .bc3RgbaSrgb => "metal_base::PixelFormat::BC3_RGBA_sRGB"
  | .bc4RUnorm => "metal_base::PixelFormat::BC4_RUnorm"
  | .bc5RgUnorm => "metal_base::PixelFormat::BC5_RGUnorm"
  | .depth16Unorm => "metal_base::PixelFormat::Depth16Unorm"
  | .depth24UnormStencil8 => "metal_base::PixelFormat::Depth24Unorm_Stencil8"
  | .depth32Float => "metal_base::PixelFormat::Depth32Float"
  | .depth32FloatStencil8 => "metal_base::PixelFormat::Depth32Float_Stencil8"

private def allMetalPixelFormats : List MetalPixelFormat :=
  [ .bgra8Unorm, .bgra8UnormSrgb, .bgrx8Unorm, .bgrx8UnormSrgb
  , .rgba8Unorm, .rgba8UnormSrgb
  , .b5g6r5Unorm, .bgr5a1Unorm, .abgr4Unorm, .a8Unorm
  , .r8Unorm, .r8UnormSrgb, .r16Unorm, .r16Float, .r32Float
  , .rg8Unorm, .rg8UnormSrgb, .rg8Snorm, .rg16Unorm, .rg16Snorm, .rg16Float, .rg32Float
  , .rgba8Snorm, .rgba16Unorm, .rgba16Snorm, .rgba16Float, .rgba32Float
  , .rgb10a2Unorm, .bgr10a2Unorm
  , .bc1Rgba, .bc1RgbaSrgb, .bc2Rgba, .bc2RgbaSrgb, .bc3Rgba, .bc3RgbaSrgb
  , .bc4RUnorm, .bc5RgUnorm
  , .depth16Unorm, .depth24UnormStencil8, .depth32Float, .depth32FloatStencil8
  ]

/-- Every supported `core::Format` enumerator bound to its proved Lean `D3dFormat`
    (including exact aliases `DXT2=dxt3`, `DXT4=dxt5`, `BC4=ati1`, `BC5=ati2`,
    `D16_LOCKABLE=d16`, `D32_LOCKABLE=d32`). -/
private def cppCoreFormats : List (String × D3dFormat) :=
  [ ("A8R8G8B8", .a8r8g8b8)
  , ("X8R8G8B8", .x8r8g8b8)
  , ("A8B8G8R8", .a8b8g8r8)
  , ("X8B8G8R8", .x8b8g8r8)
  , ("R5G6B5", .r5g6b5)
  , ("A1R5G5B5", .a1r5g5b5)
  , ("X1R5G5B5", .x1r5g5b5)
  , ("A4R4G4B4", .a4r4g4b4)
  , ("X4R4G4B4", .x4r4g4b4)
  , ("A8", .a8)
  , ("A16B16G16R16F", .a16b16g16r16f)
  , ("A32B32G32R32F", .a32b32g32r32f)
  , ("G16R16F", .g16r16f)
  , ("R16F", .r16f)
  , ("G32R32F", .g32r32f)
  , ("R32F", .r32f)
  , ("A16B16G16R16", .a16b16g16r16)
  , ("Q16W16V16U16", .q16w16v16u16)
  , ("G16R16", .g16r16)
  , ("A2R10G10B10", .a2r10g10b10)
  , ("A2B10G10R10", .a2b10g10r10)
  , ("L8", .l8)
  , ("L16", .l16)
  , ("A8L8", .a8l8)
  , ("A4L4", .a4l4)
  , ("V8U8", .v8u8)
  , ("Q8W8V8U8", .q8w8v8u8)
  , ("V16U16", .v16u16)
  , ("L6V5U5", .l6v5u5)
  , ("X8L8V8U8", .x8l8v8u8)
  , ("CxV8U8", .cxv8u8)
  , ("DXT1", .dxt1)
  , ("DXT2", .dxt3)
  , ("DXT3", .dxt3)
  , ("DXT4", .dxt5)
  , ("DXT5", .dxt5)
  , ("ATI1", .ati1)
  , ("BC4", .ati1)
  , ("ATI2", .ati2)
  , ("BC5", .ati2)
  , ("D24S8", .d24s8)
  , ("D24X8", .d24x8)
  , ("D16", .d16)
  , ("D16_LOCKABLE", .d16)
  , ("DF16", .df16)
  , ("D32", .d32)
  , ("D32F_LOCKABLE", .d32f)
  , ("D32_LOCKABLE", .d32)
  , ("INTZ", .intz)
  , ("DF24", .df24)
  , ("D24FS8", .d24fs8)
  ]

private def emitPixelFormatCase (name : String) (f : D3dFormat) : List String :=
  let pfTT := toMetalPixelFormat true true f
  let pfTF := toMetalPixelFormat true false f
  let pfFT := toMetalPixelFormat false true f
  let pfFF := toMetalPixelFormat false false f
  if pfTT == pfTF && pfTT == pfFT && pfTT == pfFF then
    [ s!"    case core::Format::{name}:"
    , s!"      return {cppPixelFormat pfTT};"
    ]
  else if pfTT == pfTF && pfFT == pfFF then
    [ s!"    case core::Format::{name}:"
    , s!"      return supportsDepth24Stencil8 ? {cppPixelFormat pfTT}"
    , s!"                                     : {cppPixelFormat pfFT};"
    ]
  else
    [ s!"    case core::Format::{name}:"
    , s!"      if (supportsDepth24Stencil8) return {cppPixelFormat pfTT};"
    , s!"      return supportsDepth32FloatStencil8 ? {cppPixelFormat pfFT}"
    , s!"                                          : {cppPixelFormat pfFF};"
    ]

def emitStateTablesHeader : String :=
  let compareRows : List String :=
    (List.range 9).map fun i =>
      let v := match d3dCompareOfNat? i with
        | some c => toMetalCompare c
        | none => .always
      s!"    {cppCompare v},"
  let blendOpRows : List String :=
    (List.range 6).map fun i =>
      let v := match d3dBlendOpOfNat? i with
        | some op => toMetalBlendOp op
        | none => .add
      s!"    {cppBlendOp v},"
  let blendFactorRows : List String :=
    (List.range 16).map fun i =>
      let (rgb, alpha) := match d3dBlendFactorOfNat? i with
        | some f => (toMetalBlendFactor f false, toMetalBlendFactor f true)
        | none => (.one, .one)
      s!"    \{\{{cppBlendFactor rgb}, {cppBlendFactor alpha}}},"
  let legacyBothRows : List String :=
    (List.range 16).map fun i =>
      match d3dBlendFactorOfNat? i with
      | some f =>
        let (s0, d0) := resolveLegacyBothBlendPair f .zero
        let (_, d1) := resolveLegacyBothBlendPair f .one
        if d0 == d1 then
          s!"    \{{d3dBlendFactorNat s0}u, {d3dBlendFactorNat d0}u, true},"
        else
          s!"    \{{i}u, 0u, false},"
      | none =>
        s!"    \{{i}u, 0u, false},"
  let cullRows : List String :=
    (List.range 4).map fun i =>
      let v := match d3dCullOfNat? i with
        | some c => toMetalCullMode c
        | none => .none
      s!"    {cppCull v},"
  let stencilRows : List String :=
    (List.range 9).map fun i =>
      let v := match d3dStencilOpOfNat? i with
        | some op => toMetalStencilOp op
        | none => .keep
      s!"    {cppStencilOp v},"
  let writeMaskRows : List String :=
    (List.range 16).map fun i =>
      s!"    {toMetalColorWriteMask i}u,"
  let pixelFmtCases : List String :=
    (cppCoreFormats.map fun (n, f) => emitPixelFormatCase n f).flatten
  let srgbCases : List String :=
    (allMetalPixelFormats.filterMap fun pf =>
      let srgb := toSrgbPixelFormat pf
      if srgb != pf then
        some [ s!"    case {cppPixelFormat pf}:"
             , s!"      return {cppPixelFormat srgb};" ]
      else none).flatten
  let swizzleCases : List String :=
    (cppCoreFormats.filterMap fun (n, f) =>
      if formatNeedsSwizzle f then
        let sw := toShaderReadSwizzle f
        some [ s!"    case core::Format::{n}:"
             , s!"      return metal_base::TextureSwizzleChannels\{{cppSwizzle sw.r}, {cppSwizzle sw.g},"
             , s!"                                                {cppSwizzle sw.b}, {cppSwizzle sw.a}};" ]
      else none).flatten
  let depthCases : List String :=
    cppCoreFormats.filterMap fun (n, f) =>
      if formatHasDepthAspect f then some s!"    case core::Format::{n}:" else none
  let stencilCases : List String :=
    cppCoreFormats.filterMap fun (n, f) =>
      if formatHasStencilAspect f then some s!"    case core::Format::{n}:" else none
  joinLines <|
    banner "formal/lean/Dxmt9Semantics/{CoordSemantics,StateFormatSemantics}.lean (R-VERIF-18.3, R-VERIF-20.1..20.3)" ++
    [ ""
    , "#include \"dxmt9/core_constants.hpp\""
    , "#include \"metal_base/dxmt9_metal_types.hpp\""
    , "#include \"metal_base/generated/dxmt9_policy_tables.generated.hpp\""
    , ""
    , "#include <algorithm>"
    , "#include <array>"
    , "#include <cstdint>"
    , "#include <optional>"
    , ""
    , "namespace dxmt9::convert::generated {"
    , ""
    , "inline constexpr std::array<metal_base::CompareFunction, 9> kCompareFunctionTable = {{"
    ] ++ compareRows ++
    [ "}};"
    , ""
    , "inline constexpr std::array<metal_base::BlendOperation, 6> kBlendOperationTable = {{"
    ] ++ blendOpRows ++
    [ "}};"
    , ""
    , "inline constexpr std::array<std::array<metal_base::BlendFactor, 2>, 16> kBlendFactorTable = {{"
    ] ++ blendFactorRows ++
    [ "}};"
    , ""
    , "struct LegacyBothBlendPair {"
    , "  std::uint32_t src;"
    , "  std::uint32_t dst;"
    , "};"
    , ""
    , "struct LegacyBothBlendPairEntry {"
    , "  std::uint32_t src;"
    , "  std::uint32_t dst;"
    , "  bool overridesDst;"
    , "};"
    , ""
    , "inline constexpr std::array<LegacyBothBlendPairEntry, 16> kLegacyBothBlendPairTable = {{"
    ] ++ legacyBothRows ++
    [ "}};"
    , ""
    , "// Tier-2 ADT lookup over the compact Tier-1 LUT: returns std::nullopt unless"
    , "// `src` is D3DBLEND_BOTHSRCALPHA or D3DBLEND_BOTHINVSRCALPHA."
    , "[[nodiscard]] inline constexpr std::optional<LegacyBothBlendPair> lookupLegacyBothBlendPair("
    , "    std::uint32_t src) noexcept {"
    , "  if (src >= kLegacyBothBlendPairTable.size()) return std::nullopt;"
    , "  const auto& entry = kLegacyBothBlendPairTable[src];"
    , "  if (!entry.overridesDst) return std::nullopt;"
    , "  return LegacyBothBlendPair{entry.src, entry.dst};"
    , "}"
    , ""
    , "inline constexpr std::array<metal_base::CullMode, 4> kCullModeTable = {{"
    ] ++ cullRows ++
    [ "}};"
    , ""
    , "inline constexpr std::array<metal_base::StencilOperation, 9> kStencilOperationTable = {{"
    ] ++ stencilRows ++
    [ "}};"
    , ""
    , "inline constexpr std::array<std::uint8_t, 16> kColorWriteMaskTable = {{"
    ] ++ writeMaskRows ++
    [ "}};"
    , ""
    , "[[nodiscard]] inline constexpr metal_base::PixelFormat lookupMetalPixelFormat("
    , "    core::Format format, bool supportsDepth24Stencil8,"
    , "    bool supportsDepth32FloatStencil8) noexcept {"
    , "  switch (format) {"
    ] ++ pixelFmtCases ++
    [ "    default:"
    , "      return metal_base::PixelFormat::BGRA8Unorm;"
    , "  }"
    , "}"
    , ""
    , "[[nodiscard]] inline constexpr metal_base::PixelFormat lookupSrgbPixelFormat("
    , "    metal_base::PixelFormat format) noexcept {"
    , "  switch (format) {"
    ] ++ srgbCases ++
    [ "    default:"
    , "      return format;"
    , "  }"
    , "}"
    , ""
    , "// Tier-2 ADT lookup: returns std::nullopt when format requires identity swizzle."
    , "[[nodiscard]] inline constexpr std::optional<metal_base::TextureSwizzleChannels>"
    , "lookupShaderReadSwizzle(core::Format format) noexcept {"
    , "  switch (format) {"
    ] ++ swizzleCases ++
    [ "    default:"
    , "      return std::nullopt;"
    , "  }"
    , "}"
    , ""
    , "[[nodiscard]] inline constexpr bool lookupFormatHasDepthAspect(core::Format format) noexcept {"
    , "  switch (format) {"
    ] ++ depthCases ++
    [ "      return true;"
    , "    default:"
    , "      return false;"
    , "  }"
    , "}"
    , ""
    , "[[nodiscard]] inline constexpr bool lookupFormatHasStencilAspect(core::Format format) noexcept {"
    , "  switch (format) {"
    ] ++ stencilCases ++
    [ "      return true;"
    , "    default:"
    , "      return false;"
    , "  }"
    , "}"
    , ""
    , "// Sampler state tables reflected from SamplerSemantics.lean (R-VERIF-24)."
    , "inline constexpr std::array<metal_base::SamplerAddressMode, 6> kSamplerAddressModeTable = {{"
    ] ++ ((List.range 6).map fun i =>
      let m := toMetalSamplerAddressNat i
      let s := match m with
        | .clampToEdge => "metal_base::SamplerAddressMode::ClampToEdge"
        | .mirrorClampToEdge => "metal_base::SamplerAddressMode::MirrorClampToEdge"
        | .repeat => "metal_base::SamplerAddressMode::Repeat"
        | .mirrorRepeat => "metal_base::SamplerAddressMode::MirrorRepeat"
        | .clampToBorderColor => "metal_base::SamplerAddressMode::ClampToBorderColor"
      s!"    {s},") ++
    [ "}};"
    , ""
    , "inline constexpr std::array<metal_base::SamplerMinMagFilter, 8> kSamplerMinMagFilterTable = {{"
    ] ++ ((List.range 8).map fun i =>
      let s := match toMetalMinMagFilter i with
        | .nearest => "metal_base::SamplerMinMagFilter::Nearest"
        | .linear => "metal_base::SamplerMinMagFilter::Linear"
      s!"    {s},") ++
    [ "}};"
    , ""
    , "inline constexpr std::array<metal_base::SamplerMipFilter, 8> kSamplerMipFilterTable = {{"
    ] ++ ((List.range 8).map fun i =>
      let s := match toMetalMipFilter i with
        | .notMipmapped => "metal_base::SamplerMipFilter::NotMipmapped"
        | .nearest => "metal_base::SamplerMipFilter::Nearest"
        | .linear => "metal_base::SamplerMipFilter::Linear"
      s!"    {s},") ++
    [ "}};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Sampler.toMetalBorderColor
        as "lookupSamplerBorderColor"
        (argb : "std::uint32_t") -> "metal_base::SamplerBorderColor"
        ctors (Dxmt9Semantics.Sampler.MetalBorderColor.transparentBlack => "metal_base::SamplerBorderColor::TransparentBlack",
               Dxmt9Semantics.Sampler.MetalBorderColor.opaqueBlack => "metal_base::SamplerBorderColor::OpaqueBlack",
               Dxmt9Semantics.Sampler.MetalBorderColor.opaqueWhite => "metal_base::SamplerBorderColor::OpaqueWhite")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Sampler.resolveEffectiveAnisotropy
        as "lookupEffectiveAnisotropy"
        (minFilter : "std::uint32_t", magFilter : "std::uint32_t",
         rawMaxAniso : "std::uint32_t", depthCompare : "bool") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Sampler.isFetch4Sentinel
        as "isFetch4Sentinel" (rawBias : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Sampler.resolveEffectiveAnisotropyWithOverride
        as "resolveEffectiveAnisotropyWithOverride"
        (minFilter : "std::uint32_t", magFilter : "std::uint32_t", rawMaxAniso : "std::uint32_t",
         depthCompare : "bool", isFetch4 : "bool", hasOverride : "bool",
         overrideLevel : "std::uint32_t") -> "std::uint32_t"
    , ""
    , "// Proved 16-bit render target ordered 4x4 Bayer dither classifier (StateFormatSemantics.lean)."
    , dxmt9_cpp_fn% Dxmt9Semantics.StateFormat.ditherTargetKindFromMetalFormat
        as "ditherTargetKindRaw"
        (metalFmtRaw : "std::uint32_t") -> "std::uint8_t"
    , ""
    , "// W1.2: Unified view & shader-read one-fill suppression policy (StateFormatSemantics.lean)."
    , "enum class SuppressedSwizzleKind : std::uint8_t {"
    , "  None = 0u,"
    , "  X8AlphaOne = 1u,"
    , "  FloatR1 = 2u,"
    , "  FloatRG1 = 3u,"
    , "};"
    , ""
    , "struct TextureViewPolicyResult {"
    , "  bool needsShaderReadView = false;"
    , "  bool supportsSrgbView = false;"
    , "  SuppressedSwizzleKind suppressedSwizzle = SuppressedSwizzleKind::None;"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.StateFormat.resolveSuppressedSwizzleKindOrd
        as "resolveSuppressedSwizzleKindOrd"
        (rawFmt : "std::uint32_t", isRt : "bool",
         suppressFloatRt : "bool", suppressX8Rt : "bool") -> "SuppressedSwizzleKind"
        ctors (Dxmt9Semantics.StateFormat.SuppressedSwizzleKind.none => "SuppressedSwizzleKind::None",
               Dxmt9Semantics.StateFormat.SuppressedSwizzleKind.x8AlphaOne => "SuppressedSwizzleKind::X8AlphaOne",
               Dxmt9Semantics.StateFormat.SuppressedSwizzleKind.floatR1 => "SuppressedSwizzleKind::FloatR1",
               Dxmt9Semantics.StateFormat.SuppressedSwizzleKind.floatRG1 => "SuppressedSwizzleKind::FloatRG1")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.StateFormat.resolveTextureViewPolicyFromFlags
        as "resolveTextureViewPolicy"
        (needsSwizzle : "bool", hasSrgb : "bool", isRt : "bool",
         suppressFloatRt : "bool", suppressX8Rt : "bool",
         rawFmt : "std::uint32_t") -> "TextureViewPolicyResult"
        using (Dxmt9Semantics.StateFormat.resolveSuppressedSwizzleKindOrd => "resolveSuppressedSwizzleKindOrd")
        ctors (Dxmt9Semantics.StateFormat.SuppressedSwizzleKind.none => "SuppressedSwizzleKind::None",
               Dxmt9Semantics.StateFormat.SuppressedSwizzleKind.x8AlphaOne => "SuppressedSwizzleKind::X8AlphaOne",
               Dxmt9Semantics.StateFormat.SuppressedSwizzleKind.floatR1 => "SuppressedSwizzleKind::FloatR1",
               Dxmt9Semantics.StateFormat.SuppressedSwizzleKind.floatRG1 => "SuppressedSwizzleKind::FloatRG1")
        structs (Dxmt9Semantics.StateFormat.TextureViewPolicyResult.mk => "TextureViewPolicyResult" ["bool", "bool", "SuppressedSwizzleKind"])
    , ""
    , "// W1.2: Proved depth-bias scale factor (CoordSemantics.lean, R-VERIF-18.4)."
    , dxmt9_cpp_fn% Dxmt9Semantics.Coord.depthBiasScale
        as "lookupDepthBiasScale"
        (logical : "core::Format", metal : "metal_base::PixelFormat") -> "std::uint32_t"
        ctors (Dxmt9Semantics.Coord.LogicalDepthFmt.d16 => "core::Format::D16",
               Dxmt9Semantics.Coord.LogicalDepthFmt.df16 => "core::Format::DF16",
               Dxmt9Semantics.Coord.LogicalDepthFmt.df24 => "core::Format::DF24",
               Dxmt9Semantics.Coord.LogicalDepthFmt.d24x8 => "core::Format::D24X8",
               Dxmt9Semantics.Coord.LogicalDepthFmt.d24s8 => "core::Format::D24S8",
               Dxmt9Semantics.Coord.LogicalDepthFmt.d32 => "core::Format::D32",
               Dxmt9Semantics.Coord.LogicalDepthFmt.d32f => "core::Format::D32F_LOCKABLE",
               Dxmt9Semantics.Coord.LogicalDepthFmt.intz => "core::Format::INTZ",
               Dxmt9Semantics.Coord.MetalDepthFmt.depth16Unorm => "metal_base::PixelFormat::Depth16Unorm",
               Dxmt9Semantics.Coord.MetalDepthFmt.depth24UnormStencil8 => "metal_base::PixelFormat::Depth24Unorm_Stencil8",
               Dxmt9Semantics.Coord.MetalDepthFmt.depth32Float => "metal_base::PixelFormat::Depth32Float",
               Dxmt9Semantics.Coord.MetalDepthFmt.depth32FloatStencil8 => "metal_base::PixelFormat::Depth32Float_Stencil8")
        default "0u"
    , ""
    , "// UMA pool/usage -> Metal storage mode table (ResourceCopySemantics.lean, R-VERIF-25.1)."
    , "inline constexpr std::array<std::array<metal_base::ResourceOptions, 2>, 4>"
    , "    kPoolStorageModeTable = {{"
    ] ++ ((List.range 4).map fun pIdx =>
      let p := (d3dPoolOfNat? pIdx).getD .default
      let f0 := match toMetalStorageMode p false with
        | .shared => "metal_base::ResourceOptions::StorageModeShared"
        | .gpuPrivate => "metal_base::ResourceOptions::StorageModePrivate"
      let f1 := match toMetalStorageMode p true with
        | .shared => "metal_base::ResourceOptions::StorageModeShared"
        | .gpuPrivate => "metal_base::ResourceOptions::StorageModePrivate"
      s!"    \{\{{f0}, {f1}}},") ++
    [ "}};"
    , ""
    , "// Proved Depth/Stencil, Two-Sided Stencil & Write-Predicate helpers"
    , "// (DepthStencilSemantics.lean, R-VERIF-33)."
    , dxmt9_cpp_fn% Dxmt9Semantics.DepthStencil.effectiveTwoSidedStencil
        as "effectiveTwoSidedStencil"
        (twoSided : "bool", cullMode : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.DepthStencil.stencilOpIsMutating
        as "stencilOpIsMutating" (rawOp : "std::uint32_t") -> "bool"
        ctors (Dxmt9Semantics.StateFormat.D3dStencilOp.keep => "0u",
               Dxmt9Semantics.StateFormat.D3dStencilOp.zero => "1u",
               Dxmt9Semantics.StateFormat.D3dStencilOp.replace => "2u",
               Dxmt9Semantics.StateFormat.D3dStencilOp.incrSat => "3u",
               Dxmt9Semantics.StateFormat.D3dStencilOp.decrSat => "4u",
               Dxmt9Semantics.StateFormat.D3dStencilOp.invert => "5u",
               Dxmt9Semantics.StateFormat.D3dStencilOp.incr => "6u",
               Dxmt9Semantics.StateFormat.D3dStencilOp.decr => "7u")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.DepthStencil.drawWritesStencilState
        as "drawWritesStencilState"
        (stencilEnable : "bool", stencilWriteMask : "std::uint32_t",
         failOp : "std::uint32_t", zFailOp : "std::uint32_t", passOp : "std::uint32_t",
         twoSided : "bool", cullMode : "std::uint32_t",
         ccwFailOp : "std::uint32_t", ccwZFailOp : "std::uint32_t",
         ccwPassOp : "std::uint32_t") -> "bool"
        using (Dxmt9Semantics.DepthStencil.stencilOpIsMutating => "stencilOpIsMutating",
               Dxmt9Semantics.DepthStencil.effectiveTwoSidedStencil => "effectiveTwoSidedStencil")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.DepthStencil.stencilTestIsAlwaysPass
        as "stencilTestIsAlwaysPass"
        (stencilEnable : "bool", stencilFunc : "std::uint32_t",
         twoSided : "bool", cullMode : "std::uint32_t",
         ccwFunc : "std::uint32_t") -> "bool"
        using (Dxmt9Semantics.DepthStencil.effectiveTwoSidedStencil => "effectiveTwoSidedStencil")
        ctors (Dxmt9Semantics.StateFormat.D3dCompare.never => "0u",
               Dxmt9Semantics.StateFormat.D3dCompare.less => "1u",
               Dxmt9Semantics.StateFormat.D3dCompare.equal => "2u",
               Dxmt9Semantics.StateFormat.D3dCompare.lessEqual => "3u",
               Dxmt9Semantics.StateFormat.D3dCompare.greater => "4u",
               Dxmt9Semantics.StateFormat.D3dCompare.notEqual => "5u",
               Dxmt9Semantics.StateFormat.D3dCompare.greaterEqual => "6u",
               Dxmt9Semantics.StateFormat.D3dCompare.always => "7u")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.DepthStencil.depthCanWrite
        as "depthCanWrite"
        (hasDepth : "bool", zEnable : "bool", zWriteEnable : "bool") -> "bool"
    , ""
    , "// Proved Metal Scissor/Clear rect clamping & StretchRect path classifier"
    , "// (RectBlitClearSemantics.lean, R-VERIF-38)."
    , "struct MetalScissorRect {"
    , "  std::uint64_t x;"
    , "  std::uint64_t y;"
    , "  std::uint64_t width;"
    , "  std::uint64_t height;"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.RectBlitClear.clampScissorRectFlat
        as "clampMetalScissorRect"
        (scissorEnabled : "bool", left : "std::int64_t", top : "std::int64_t",
         right : "std::int64_t", bottom : "std::int64_t",
         rtW : "std::uint32_t", rtH : "std::uint32_t") -> "MetalScissorRect"
        structs (Dxmt9Semantics.RectBlitClear.MetalScissor.mk => "MetalScissorRect"
                   ["std::uint64_t", "std::uint64_t", "std::uint64_t", "std::uint64_t"])
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.RectBlitClear.computeClearClipRectFlat
        as "computeClearClipRect"
        (vpLeft : "std::int64_t", vpTop : "std::int64_t",
         vpRight : "std::int64_t", vpBottom : "std::int64_t",
         hasClearRect : "bool", crLeft : "std::int64_t", crTop : "std::int64_t",
         crRight : "std::int64_t", crBottom : "std::int64_t",
         scissorEnabled : "bool", scLeft : "std::int64_t", scTop : "std::int64_t",
         scRight : "std::int64_t", scBottom : "std::int64_t",
         rtW : "std::uint32_t", rtH : "std::uint32_t") -> "std::optional<MetalScissorRect>"
        structs (Dxmt9Semantics.RectBlitClear.MetalScissor.mk => "MetalScissorRect"
                   ["std::uint64_t", "std::uint64_t", "std::uint64_t", "std::uint64_t"])
    , ""
    , "enum class StretchRectPath : std::uint8_t {"
    , "  BlitFastPath = 0u,"
    , "  RenderPassFallback = 1u,"
    , "  Invalid = 2u,"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.RectBlitClear.classifyStretchRectPath
        as "classifyStretchRectPath"
        (srcDepth : "bool", dstDepth : "bool", formatBlitCompat : "bool",
         srcW : "std::uint32_t", srcH : "std::uint32_t",
         dstW : "std::uint32_t", dstH : "std::uint32_t",
         srcHasResolve : "bool", dstHasResolve : "bool",
         srcSamples : "std::uint32_t", dstSamples : "std::uint32_t") -> "StretchRectPath"
        ctors (Dxmt9Semantics.RectBlitClear.StretchRectPath.blitFastPath => "StretchRectPath::BlitFastPath",
               Dxmt9Semantics.RectBlitClear.StretchRectPath.renderPassFallback => "StretchRectPath::RenderPassFallback",
               Dxmt9Semantics.RectBlitClear.StretchRectPath.invalid => "StretchRectPath::Invalid")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.RectBlitClear.isSurfaceRectFullExtent
        as "isSurfaceRectFullExtent"
        (hasRect : "bool", left : "std::int64_t", top : "std::int64_t",
         right : "std::int64_t", bottom : "std::int64_t",
         w : "std::uint32_t", h : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.RectBlitClear.surfaceClearUndefinedAspectMask
        as "surfaceClearUndefinedAspectMask"
        (isDepthStencil : "bool", hasDepth : "bool", hasStencil : "bool") -> "std::uint8_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.RectBlitClear.colorFillUsesLoadClear
        as "colorFillUsesLoadClear"
        (fullRectFill : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.RectBlitClear.colorFillStoreAction
        as "colorFillStoreAction"
        (hasResolve : "bool") -> "std::uint32_t"
    , ""
    , "// ============================================================================"
    , "// F-BACK-1.1..1.3: MRT Blend, MULTISAMPLEMASK & AlphaToCoverage Canonicalization"
    , "// ============================================================================"
    , ""
    , "struct CanonicalBlendKey {"
    , "  std::uint32_t pixelFormat = 0u;"
    , "  bool blendingEnabled = false;"
    , "  std::uint32_t rgbBlendOperation = 1u;"
    , "  std::uint32_t alphaBlendOperation = 1u;"
    , "  std::uint32_t sourceRGBBlendFactor = 2u;"
    , "  std::uint32_t destinationRGBBlendFactor = 1u;"
    , "  std::uint32_t sourceAlphaBlendFactor = 2u;"
    , "  std::uint32_t destinationAlphaBlendFactor = 1u;"
    , "  std::uint32_t colorWriteMask = 0xfu;"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.BlendMrtPso.metalPixelFormatIsBlendable
        as "metalPixelFormatIsBlendable" (pixelFormat : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.BlendMrtPso.canonicalizeBlendKeyFlat
        as "canonicalizeBlendKeyFlat"
        (pixelFormat : "std::uint32_t", blendEnabled : "bool",
         rgbOp : "std::uint32_t", alphaOp : "std::uint32_t",
         srcRgb : "std::uint32_t", dstRgb : "std::uint32_t",
         srcAlpha : "std::uint32_t", dstAlpha : "std::uint32_t",
         colorWriteMask : "std::uint32_t") -> "CanonicalBlendKey"
        using (Dxmt9Semantics.BlendMrtPso.metalPixelFormatIsBlendable => "metalPixelFormatIsBlendable")
        structs (Dxmt9Semantics.BlendMrtPso.BlendKey.mk => "CanonicalBlendKey"
                   ["std::uint32_t", "bool", "std::uint32_t", "std::uint32_t",
                    "std::uint32_t", "std::uint32_t", "std::uint32_t", "std::uint32_t",
                    "std::uint32_t"])
    , ""
    , "[[nodiscard]] inline constexpr CanonicalBlendKey canonicalizeBlendKey("
    , "    CanonicalBlendKey key) noexcept {"
    , "  return canonicalizeBlendKeyFlat(key.pixelFormat, key.blendingEnabled,"
    , "                                  key.rgbBlendOperation, key.alphaBlendOperation,"
    , "                                  key.sourceRGBBlendFactor, key.destinationRGBBlendFactor,"
    , "                                  key.sourceAlphaBlendFactor, key.destinationAlphaBlendFactor,"
    , "                                  key.colorWriteMask);"
    , "}"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.BlendMrtPso.resolveLegacyBothPair
        as "resolveLegacyBothPair"
        (rawSrc : "std::uint32_t", rawDst : "std::uint32_t") -> "LegacyBothBlendPair"
        structs (Dxmt9Semantics.BlendMrtPso.LegacyBothBlendPair.mk => "LegacyBothBlendPair"
                   ["std::uint32_t", "std::uint32_t"])
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.BlendMrtPso.resolveBlendKeyStruct
        as "resolveBlendKey"
        (pixelFormat : "std::uint32_t", blendEnabled : "bool", separateAlpha : "bool",
         rawRgbOp : "std::uint32_t", rawAlphaOp : "std::uint32_t",
         rawSrcRgb : "std::uint32_t", rawDstRgb : "std::uint32_t",
         rawSrcAlpha : "std::uint32_t", rawDstAlpha : "std::uint32_t",
         rawWriteMask : "std::uint32_t") -> "CanonicalBlendKey"
        using (Dxmt9Semantics.BlendMrtPso.metalPixelFormatIsBlendable => "metalPixelFormatIsBlendable",
               Dxmt9Semantics.BlendMrtPso.resolveLegacyBothPair => "resolveLegacyBothPair")
        structs (Dxmt9Semantics.BlendMrtPso.BlendKey.mk => "CanonicalBlendKey"
                   ["std::uint32_t", "bool", "std::uint32_t", "std::uint32_t",
                    "std::uint32_t", "std::uint32_t", "std::uint32_t", "std::uint32_t",
                    "std::uint32_t"])
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PsoCacheNonInterference.msMaskActive
        as "multisampleMaskActive" (sampleCount : "std::uint32_t", rawMask : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PsoCacheNonInterference.a2cActive
        as "alphaToCoverageEnabled" (adaptiveTessY : "std::uint32_t", pointSize : "std::uint32_t") -> "bool"
    , ""
    , "// ============================================================================"
    , "// R-VERIF-10.6..10.7: BumpRingPolicy & RenameRing Direct-Extracted Kernels"
    , "// ============================================================================"
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.BumpRingPolicy.alignUpPow2Checked
        as "bumpRingAlignUpPow2Checked"
        (value : "std::uint64_t", align : "std::uint64_t") -> "std::optional<std::uint64_t>"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.BumpRingPolicy.spanOverlapsFlat
        as "bumpRingSpanOverlaps"
        (cand : "std::uint64_t", payloadBytes : "std::uint64_t",
         lo : "std::uint64_t", hi : "std::uint64_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.BumpRingPolicy.computeNextRingSegmentCapacityFlat
        as "computeNextRingSegmentCapacity"
        (currentCapacity : "std::uint64_t", initialCapacity : "std::uint64_t",
         maxSegmentCapacity : "std::uint64_t", requiredTail : "std::uint64_t") -> "std::uint64_t"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.BumpRingPolicy.shouldPoolCompletedRingSegment
        as "shouldPoolCompletedRingSegment"
        (segmentCapacity : "std::uint64_t", activeCapacity : "std::uint64_t",
         initialCapacity : "std::uint64_t", maxSegmentCapacity : "std::uint64_t",
         currentPoolSize : "std::uint64_t", maxPoolSize : "std::uint64_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.BumpRingPolicy.isPooledSegmentExpired
        as "isPooledSegmentExpired"
        (completedSeq : "std::uint64_t", retiredSeq : "std::uint64_t",
         idleTtlSeqs : "std::uint64_t") -> "bool"
        wide64
    , ""
    , "}  // namespace dxmt9::convert::generated"
    ]

end Dxmt9Semantics.Codegen
