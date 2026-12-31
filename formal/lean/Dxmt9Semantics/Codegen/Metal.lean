import Dxmt9Semantics
import Dxmt9Lifetime.Lifetime
import Dxmt9Rings.BumpRingPolicy
import Dxmt9Rings.CommandRing
import Dxmt9Rings.RenameRing
import Dxmt9Query.ReplayReceipt
import Dxmt9Pass.PassAndBarrier
import Dxmt9State.BindingShadow
import Dxmt9State.PsoMemo
import Dxmt9Semantics.Codegen.Common
import Dxmt9Semantics.Codegen.CppExtract

open Dxmt9Semantics.Coord
open Dxmt9Semantics.Shader
open Dxmt9Semantics.StateFormat
open Dxmt9Semantics.Vertex
open Dxmt9Semantics.Sampler
open Dxmt9Semantics.ResourceCopy
open Dxmt9Semantics.D3dbc
open Dxmt9Semantics.Ffp
open Dxmt9Semantics.Opt
open Dxmt9Semantics.StateBlock
open Dxmt9Semantics.FvfTopology
open Dxmt9Semantics.AirCacheFp16
open Dxmt9Semantics.FfpLighting
open Dxmt9Semantics.DepthStencil
open Dxmt9Semantics.FormatLayout
open Dxmt9Semantics.FormatCaps
open Dxmt9Semantics.ShaderControlFlow
open Dxmt9Semantics.FfpSkinningPoint
open Dxmt9Semantics.RectBlitClear
open Dxmt9Semantics.PresentParams
open Dxmt9Semantics.TransformMatrix
open Dxmt9Semantics.ShaderAluParity
open Dxmt9Semantics.ResourceCreate
open Dxmt9Semantics.BlendMrtPso
open Dxmt9Semantics.DrawIndexedBounds
open Dxmt9Semantics.QueryApi
open Dxmt9Semantics.D3dbcTexSample
open Dxmt9Semantics.TexturePolicyPresent
open Dxmt9Semantics.WsiLifecycle
open Dxmt9Semantics.ConfigPrecedence
open Dxmt9Semantics.PsoCacheNonInterference
open Dxmt9Semantics.ComOwnershipVram
open Dxmt9Semantics.FlatOpcodeCodec
open Dxmt9Semantics.CrossPathRefinement
open Dxmt9Semantics.TracingHresult
open Dxmt9Semantics.TbdrPassKernel
open Dxmt9Semantics.ProgressLedger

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

def emitPolicyTablesHeader : String :=
  joinLines <|
    banner "formal/lean/Dxmt9{Lifetime/Lifetime,Rings/{RenameRing,CommandRing},Query/ReplayReceipt}.lean" ++
    [ ""
    , "#include <cstdint>"
    , "#include <span>"
    , ""
    , "namespace dxmt9::convert::generated {"
    , ""
    , "// W1.4: Unified resource retirement predicates (Dxmt9Lifetime.Lifetime)."
    , dxmt9_cpp_fn% Dxmt9Lifetime.isResourceRetired
        as "isResourceRetired"
        (lastUsedSeqId : "std::uint64_t", completedSeqId : "std::uint64_t",
         replayResident : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Lifetime.canReclaimRetiredRecord
        as "canReclaimRetiredRecord"
        (destroyPending : "bool", lastUsedSeqId : "std::uint64_t",
         completedSeqId : "std::uint64_t", replayResident : "bool") -> "bool"
        using (Dxmt9Lifetime.isResourceRetired => "isResourceRetired")
    , ""
    , "// Readback staging buffer pool & source residency policy (Dxmt9Lifetime.Lifetime)."
    , s!"inline constexpr std::uint64_t kReadbackStagingMinSlotBytes = {Dxmt9Lifetime.kReadbackStagingMinSlotBytes}ull;"
    , s!"inline constexpr std::uint64_t kReadbackStagingMaxPooledBytes = {Dxmt9Lifetime.kReadbackStagingMaxPooledBytes}ull;"
    , s!"inline constexpr std::uint64_t kReadbackStagingMaxTotalBytes = {Dxmt9Lifetime.kReadbackStagingMaxTotalBytes}ull;"
    , s!"inline constexpr std::uint32_t kReadbackStagingMaxSlots = {Dxmt9Lifetime.kReadbackStagingMaxSlots}u;"
    , ""
    , dxmt9_cpp_fn% Dxmt9Lifetime.readbackStagingBucketBytes
        as "readbackStagingBucketBytes"
        (requestedBytes : "std::uint64_t") -> "std::uint64_t"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Lifetime.readbackStagingSlotCanReuse
        as "readbackStagingSlotCanReuse"
        (stateCode : "std::uint32_t", slotCapacityBytes : "std::uint64_t",
         bucketBytes : "std::uint64_t", lastUsedSeq : "std::uint64_t",
         completedSeq : "std::uint64_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Lifetime.readbackStagingReleaseNextState
        as "readbackStagingReleaseNextState"
        (submittedSeq : "std::uint64_t", gpuCompleted : "bool") -> "std::uint8_t"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Lifetime.readbackStagingCanReclaimRetired
        as "readbackStagingCanReclaimRetired"
        (stateCode : "std::uint32_t", retireAfterSeq : "std::uint64_t",
         completedSeq : "std::uint64_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Lifetime.readbackStagingCanEvictSlot
        as "readbackStagingCanEvictSlot"
        (stateCode : "std::uint32_t", lastUsedSeq : "std::uint64_t",
         completedSeq : "std::uint64_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Lifetime.readbackStagingFitsBudget
        as "readbackStagingFitsBudget"
        (liveSlots : "std::uint32_t", totalPooledBytes : "std::uint64_t",
         bucketBytes : "std::uint64_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Lifetime.readbackSourceResidencyMode
        as "readbackSourceResidencyMode"
        (isAlias : "bool", hasResolve : "bool", aliasUsesParentTexture : "bool",
         parentIsHeapBacked : "bool", hasParentHeap : "bool") -> "std::uint8_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.RenameRing.canCoalesceStagedRangeFlat
        as "canCoalesceStagedRange"
        (prevObj : "std::uint64_t", prevGen : "std::uint32_t",
         prevDstOff : "std::uint32_t", prevSrcOff : "std::uint32_t",
         prevSize : "std::uint32_t",
         nextObj : "std::uint64_t", nextGen : "std::uint32_t",
         nextDstOff : "std::uint32_t", nextSrcOff : "std::uint32_t",
         nextFlags : "std::uint32_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.RenameRing.requiresChunkSealBeforeStagedLock
        as "requiresChunkSealBeforeStagedLock"
        (isDiscard : "bool", referencedInPendingChunk : "bool") -> "bool"
    , ""
    , "// Pilot 1: Kernel-derived RenameRing types & bounded scans (R-VERIF-22.5, 22.6)."
    , dxmt9_cpp_enum% Dxmt9Rings.RenameRing.BufferBackingSelection
        as "BufferBackingSelection"
    , ""
    , dxmt9_cpp_struct% Dxmt9Rings.RenameRing.RenameSlotMeta
        as "RenameSlotMeta"
        wide64
    , ""
    , dxmt9_cpp_struct% Dxmt9Rings.RenameRing.RenameSlotChoice
        as "RenameSlotChoice"
        (selection : "BufferBackingSelection" = "BufferBackingSelection::Fresh",
         slotIndex : "std::uint32_t" = "0u")
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.RenameRing.selectDiscardRenameSlotBounded
        as "selectDiscardRenameSlot"
        (slots : "std::span<const RenameSlotMeta>", activeIndex : "std::uint32_t",
         completedSeqId : "std::uint64_t") -> "RenameSlotChoice"
        auto_enums (Dxmt9Rings.RenameRing.BufferBackingSelection => "BufferBackingSelection")
        auto_structs (Dxmt9Rings.RenameRing.RenameSlotChoice => "RenameSlotChoice"
                        ["", "std::uint32_t"])
        wide64
        default "RenameSlotChoice{}"
    , ""
    , s!"inline constexpr std::uint32_t kPackedDirectRingSubAlign = {Dxmt9Rings.RenameRing.kPackedDirectRingSubAlign}u;"
    , s!"inline constexpr std::uint64_t kPackedDirectRingPageBytes = {Dxmt9Rings.RenameRing.kPackedDirectRingPageBytes}ull;"
    , s!"inline constexpr std::uint32_t kDirectRingMaxSlabs = {Dxmt9Rings.RenameRing.kDirectRingMaxSlabs}u;"
    , s!"inline constexpr std::uint64_t kDirectRingGlobalVaBudgetBytes = {Dxmt9Rings.RenameRing.kDirectRingGlobalVaBudgetBytes}ull;"
    , s!"inline constexpr std::uint64_t kDirectRingMaxSize = {Dxmt9Rings.RenameRing.kDirectRingMaxSize}ull;"
    , ""
    , dxmt9_cpp_struct% Dxmt9Rings.RenameRing.PackedDirectRingLayout
        as "PackedDirectRingLayout"
        (subStride : "std::uint32_t" = "0u")
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.RenameRing.computePackedDirectRingLayout
        as "computePackedDirectRingLayout"
        (descSize : "std::uint64_t", requestedSlabs : "std::uint32_t") -> "PackedDirectRingLayout"
        auto_structs (Dxmt9Rings.RenameRing.PackedDirectRingLayout => "PackedDirectRingLayout"
                        ["bool", "std::uint32_t", "std::uint64_t"])
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.RenameRing.preferredDirectRingSlabs
        as "preferredDirectRingSlabs"
        (size : "std::uint64_t") -> "std::uint32_t"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.RenameRing.directRingPlanBytes
        as "directRingPlanBytes"
        (size : "std::uint64_t", count : "std::uint32_t") -> "std::uint64_t"
        using (Dxmt9Rings.RenameRing.computePackedDirectRingLayout => "computePackedDirectRingLayout")
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.RenameRing.directRingBudgetSlabCapForBytes
        as "directRingBudgetSlabCapForBytes"
        (bytes32 : "std::uint64_t", bytes16 : "std::uint64_t", bytes8 : "std::uint64_t",
         usedBytes : "std::uint64_t", budgetBytes : "std::uint64_t") -> "std::uint32_t"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.RenameRing.directRingBudgetSlabCapForSize
        as "directRingBudgetSlabCapForSize"
        (size : "std::uint64_t", usedBytes : "std::uint64_t",
         budgetBytes : "std::uint64_t") -> "std::uint32_t"
        using (Dxmt9Rings.RenameRing.preferredDirectRingSlabs => "preferredDirectRingSlabs",
               Dxmt9Rings.RenameRing.directRingPlanBytes => "directRingPlanBytes",
               Dxmt9Rings.RenameRing.directRingBudgetSlabCapForBytes => "directRingBudgetSlabCapForBytes")
        wide64
    , ""
    , dxmt9_cpp_struct% Dxmt9Rings.RenameRing.DirectRingPlan
        as "DirectRingPlan"
        (slabs : "std::uint32_t" = "0u")
        types (Dxmt9Rings.RenameRing.PackedDirectRingLayout => "PackedDirectRingLayout")
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.RenameRing.planDirectRingWithBudgetExtracted
        as "planDirectRingWithBudget"
        (size : "std::uint64_t", usedBytes : "std::uint64_t",
         budgetBytes : "std::uint64_t" = "kDirectRingGlobalVaBudgetBytes") -> "DirectRingPlan"
        auto_structs (Dxmt9Rings.RenameRing.PackedDirectRingLayout => "PackedDirectRingLayout"
                        ["bool", "std::uint32_t", "std::uint64_t"],
                      Dxmt9Rings.RenameRing.DirectRingPlan => "DirectRingPlan"
                        ["std::uint32_t", "std::uint64_t", ""])
        using (Dxmt9Rings.RenameRing.computePackedDirectRingLayout => "computePackedDirectRingLayout",
               Dxmt9Rings.RenameRing.preferredDirectRingSlabs => "preferredDirectRingSlabs",
               Dxmt9Rings.RenameRing.directRingBudgetSlabCapForSize => "directRingBudgetSlabCapForSize")
        wide64
        default "DirectRingPlan{}"
    , s!"inline constexpr std::uint64_t kManagedPartialPatchOverlayMaxBytes = {Dxmt9Rings.RenameRing.kManagedPartialPatchOverlayMaxBytes}ull;"
    , s!"inline constexpr std::uint32_t kManagedPartialPatchOverlayMaxEntries = {Dxmt9Rings.RenameRing.kManagedPartialPatchOverlayMaxEntries}u;"
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.RenameRing.shouldUseManagedPartialGpuPatch
        as "shouldUseManagedPartialGpuPatch"
        (bufferSize : "std::uint64_t", lockSize : "std::uint64_t",
         activeBusy : "bool") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.RenameRing.planManagedUmaLockActionCode
        as "planManagedUmaLockActionCode"
        (bufferSize : "std::uint64_t", lockSize : "std::uint64_t",
         readOnly : "bool", activeBusy : "bool",
         pendingPatchCount : "std::uint32_t", pendingPatchBytes : "std::uint64_t",
         lockOverlapsPending : "bool") -> "std::uint8_t"
        using (Dxmt9Rings.RenameRing.shouldUseManagedPartialGpuPatch => "shouldUseManagedPartialGpuPatch")
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.RenameRing.canDeferManagedLockRingIngest
        as "canDeferManagedLockRingIngest"
        (allowDirectMapping : "bool", isManaged : "bool",
         notShared : "bool", noCpuStorage : "bool",
         isReadOnly : "bool", notDrawTimeUpload : "bool",
         bufferSize : "std::uint64_t", lockSize : "std::uint64_t") -> "bool"
        using (Dxmt9Rings.RenameRing.shouldUseManagedPartialGpuPatch => "shouldUseManagedPartialGpuPatch")
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.RenameRing.shouldFlushOrderedManagedPatchBeforeSlot
        as "shouldFlushOrderedManagedPatchBeforeSlot"
        (patchAfterProducerSeq : "std::uint64_t", nextSlotSeq : "std::uint64_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.CommandRing.deferredCbWaitTimeoutMs
        as "deferredCbWaitTimeoutMs"
        (hasDeferredChunk : "bool", hasOpenRenderPass : "bool") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.CommandRing.classifyDeferredCbPostChunkActionCode
        as "classifyDeferredCbPostChunkActionCode"
        (passOpen : "bool", passesInOpenCb : "std::uint32_t",
         inPassQueriesInOpenCb : "std::uint32_t", hasNextWireChunkReady : "bool",
         hasInFlightGpuPresents : "bool") -> "std::uint8_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.CommandRing.stepSpinMissStreak
        as "stepSpinMissStreak"
        (streak : "std::uint32_t", hit : "bool") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.CommandRing.sharedRingSpinWindowUs
        as "sharedRingSpinWindowUs"
        (streak : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Query.canElideZeroWorkTailCb
        as "canElideZeroWorkTailCb"
        (isTail : "bool", hasPresent : "bool", stagedPresentPending : "bool",
         renderPassOpen : "bool", activeCbHasEncodedWork : "bool",
         hasPendingCommitBatch : "bool", hasDeferredResources : "bool",
         hasPendingInitializerUploads : "bool", hasInFlightOrphanBlit : "bool",
         hasPendingRingSpans : "bool") -> "bool"
    , ""
    , "struct ZeroWorkWaterlineStep {"
    , "  bool canAdvanceNow = false;"
    , "  std::uint64_t nextCompletedSeq = 0u;"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Query.resolveZeroWorkWaterlineStep
        as "resolveZeroWorkWaterlineStep"
        (completedSeq : "std::uint64_t", depSeq : "std::uint64_t",
         targetSeq : "std::uint64_t", terminalFailed : "bool") -> "ZeroWorkWaterlineStep"
        structs (Dxmt9Query.ZeroWorkWaterlineStep.mk => "ZeroWorkWaterlineStep"
                   ["bool", "std::uint64_t"])
        wide64
    , ""
    , "}  // namespace dxmt9::convert::generated"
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

-- ============================================================================
-- Target 2b: `src/dxmt9/metal/generated/dxmt9_tbdr_pass_tables.generated.hpp`
-- ============================================================================

def emitTbdrPassTablesHeader : String :=
  joinLines <|
    banner "Dxmt9Semantics.{DrawIndexedBounds,CrossPathRefinement,TbdrPassKernel}Semantics" ++
    [ ""
    , "#include <cstdint>"
    , ""
    , "namespace dxmt9::direct_wire::generated {"
    , ""
    , "// ============================================================================"
    , "// F-BACK-2.1..2.4: Indexed Draw Bounds, BaseVertex, StageIn & Stream Frequency"
    , "// ============================================================================"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.DrawIndexedBounds.indexedTrianglesFit
        as "indexedTrianglesFit"
        (primitives : "std::uint32_t", first : "std::uint32_t",
         ibBytes : "std::uint64_t", wide : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.DrawIndexedBounds.resolveDrawInstanceCount
        as "resolveDrawInstanceCount"
        (indexed : "bool", stream0Freq : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.DrawIndexedBounds.stageInAllowedForDraw
        as "stageInAllowedForDraw"
        (indexed : "bool", baseVertex : "std::int32_t", stream0Freq : "std::uint32_t") -> "bool"
    , ""
    , "// ============================================================================"
    , "// F-BACK-5.2: Mid-Chunk Multi-CB Split Policy & Repeat-Indexed Gating"
    , "// ============================================================================"
    , ""
    , "// Policy ordinals match MidChunkCommitPolicy: 0=Off, 1=PerRenderPass, 2=PerNRecords."
    , dxmt9_cpp_fn% Dxmt9Semantics.CrossPathRefinement.shouldSplitSubCbOrd
        as "shouldSplitMidChunkSubCb"
        (policyOrd : "std::uint8_t", moreRecords : "bool", passBoundary : "bool",
         committedSubCbs : "std::uint32_t", recordsInWindow : "std::uint32_t",
         cap : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.CrossPathRefinement.repeatIndexedAllowedForPolicyOrd
        as "repeatIndexedAllowedForMidChunkPolicy"
        (policyOrd : "std::uint8_t") -> "bool"
    , ""
    , "// ============================================================================"
    , "// R-VERIF-12 / R-BACK-46: TBDR Pass-Coalescing, Store-Elision & Barrier Sync"
    , "// ============================================================================"
    , ""
    , "struct TbdrBarrierSyncDecision {"
    , "  bool waitNeeded = false;"
    , "  bool needsDeviceVisibility = false;"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.canCoalescePendingClear
        as "canCoalescePendingClear"
        (rectCount : "std::uint32_t", scissorEnabled : "bool",
         scissorCoversAttachment : "bool", viewportCoversAttachment : "bool",
         requestedAspects : "std::uint8_t", backingPresentAspects : "std::uint8_t",
         activePassOpen : "bool", preservesUnclearedAspects : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.computePassCloseDiscardAspects
        as "computePassCloseDiscardAspects"
        (sameNonNullDs : "bool", viewportCoversAttachment : "bool", scissorEnabled : "bool",
         scissorCoversAttachment : "bool", preservesUnclearedAspects : "bool",
         requestedAspects : "std::uint8_t", backingPresentAspects : "std::uint8_t",
         clearRectCount : "std::uint32_t") -> "std::uint8_t"
    , ""
    , dxmt9_cpp_enum% Dxmt9Semantics.TbdrPassKernel.ClearLoweringAction
        as "ClearLoweringAction"
    , ""
    , dxmt9_cpp_struct% Dxmt9Semantics.TbdrPassKernel.InPassClearGuardInput
        as "InPassClearGuardInput"
    , ""
    , dxmt9_cpp_struct% Dxmt9Semantics.TbdrPassKernel.ClearLoweringInput
        as "ClearLoweringInput"
        (requestedAspects : "std::uint8_t" = "0u",
         backingPresentAspects : "std::uint8_t" = "0u",
         openLiveAspects : "std::uint8_t" = "0u")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.clearCoversFullAttachment
        as "clearCoversFullAttachment"
        (rectCount : "std::uint32_t", anyRectCoversFull : "bool",
         viewportCovers : "bool", scissorEnabled : "bool", scissorCovers : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.canEmitInPassClearGuardTyped
        as "canEmitInPassClearGuard"
        (input : "const InPassClearGuardInput&") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.decideClearLoweringActionTyped
        as "decideClearLoweringAction"
        (input : "const ClearLoweringInput&") -> "ClearLoweringAction"
        auto_enums (Dxmt9Semantics.TbdrPassKernel.ClearLoweringAction => "ClearLoweringAction")
        default "ClearLoweringAction::CloseAndImmediateClear"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.lookaheadTailShouldFlushPendingClear
        as "lookaheadTailShouldFlushPendingClear"
        (pendingAspects : "std::uint8_t", lookaheadScanSucceeded : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.mustFlushPendingClearBeforeOrd
        as "mustFlushPendingClearBefore"
        (reasonCode : "std::uint8_t", hasPendingClear : "bool",
         preservedAttachment : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.decideTbdrBarrierSync
        as "decideTbdrBarrierSync"
        (hazardEpoch : "std::uint64_t", waitedEpoch : "std::uint64_t",
         isWriteHazard : "bool") -> "TbdrBarrierSyncDecision"
        structs (Dxmt9Semantics.TbdrPassKernel.TbdrBarrierDecision.mk => "TbdrBarrierSyncDecision")
    , ""
    , "// ============================================================================"
    , "// TBDR Stage 1: Deferred Hazard 5-Bitmask FSM, depthAliasGroupId,"
    , "// CbHazardTracker & D3D9-Discard-Only Cross-Frame Elision Kernels"
    , "// ============================================================================"
    , ""
    , "inline constexpr std::uint32_t kTbdrAllTexSlotsMask = 0xfffffu;"
    , "inline constexpr std::uint32_t kTbdrFragSlotsMask = 0x0000ffffu;"
    , "inline constexpr std::uint32_t kTbdrVertSlotsMask = 0x000f0000u;"
    , "inline constexpr std::uint64_t kTbdrAllSubresourcesMask = ~0ull;"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrShouldBindFragmentStage
        as "tbdrShouldBindFragmentStage"
        (fragmentlessDepthOnly : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrEffectiveSampledMask
        as "tbdrEffectiveSampledMask"
        (rawSampledMask : "std::uint32_t", activeFusedMask : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrActiveDrawSampledMask
        as "tbdrActiveDrawSampledMask"
        (rawSampledMask : "std::uint32_t", activeFusedMask : "std::uint32_t",
         fragmentlessDepthOnly : "bool") -> "std::uint32_t"
        using (Dxmt9Semantics.TbdrPassKernel.tbdrEffectiveSampledMask => "tbdrEffectiveSampledMask")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrActiveSampBindMask
        as "tbdrActiveSampBindMask"
        (pendingSampMask : "std::uint32_t", activeDrawSampledMask : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrDeferredSampBindMask
        as "tbdrDeferredSampBindMask"
        (pendingSampMask : "std::uint32_t", activeDrawSampledMask : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrActiveTexBindMask
        as "tbdrActiveTexBindMask"
        (effectiveTexDirtyMask : "std::uint32_t", deferredTexBindMask : "std::uint32_t",
         activeDrawSampledMask : "std::uint32_t", boundWritableMask : "std::uint32_t",
         activeWriteCount : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrDeferredTexBindMask
        as "tbdrDeferredTexBindMask"
        (effectiveTexDirtyMask : "std::uint32_t", deferredTexBindMask : "std::uint32_t",
         activeDrawSampledMask : "std::uint32_t", boundWritableMask : "std::uint32_t",
         activeWriteCount : "std::uint32_t") -> "std::uint32_t"
        using (Dxmt9Semantics.TbdrPassKernel.tbdrActiveTexBindMask => "tbdrActiveTexBindMask")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrEffectiveTexDirtyMask
        as "tbdrEffectiveTexDirtyMask"
        (texDirtyMask : "std::uint32_t", activeFusedMask : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrNeedSampledMask
        as "tbdrNeedSampledMask"
        (pendingTexMask : "std::uint32_t", pendingSampMask : "std::uint32_t",
         deferredHazardMask : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrSuppressUnusedAlias
        as "tbdrSuppressUnusedAlias"
        (isFusedSlot : "bool", isSampled : "bool", hasActiveWrites : "bool",
         hasRawHazard : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrShouldDeferTexHazard
        as "tbdrShouldDeferTexHazard"
        (isSampled : "bool", isWritable : "bool", hasUnwaitedWrite : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrRevalidateMaskOnPassTransition
        as "tbdrRevalidateMaskOnPassTransition"
        (curRevalidateMask : "std::uint32_t", suppressedAliasMask : "std::uint32_t",
         boundWritableMask : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrConsumeDeferredHazardSlots
        as "tbdrConsumeDeferredHazardSlots"
        (deferredHazardMask : "std::uint32_t", sampledMask : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrRemainingDeferredHazardMask
        as "tbdrRemainingDeferredHazardMask"
        (deferredHazardMask : "std::uint32_t", sampledMask : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.resolveSurfaceOwningTexId
        as "resolveSurfaceOwningTexId"
        (handle : "std::uint64_t", isNullRtNoTex : "bool",
         surfDepthAliasGroupId : "std::uint64_t", aliasTextureId : "std::uint64_t",
         aliasTexDepthGroupId : "std::uint64_t",
         selfTexDepthGroupId : "std::uint64_t") -> "std::uint64_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.resolveSampledTexOwningId
        as "resolveSampledTexOwningId"
        (texHandle : "std::uint64_t", selfTexDepthGroupId : "std::uint64_t") -> "std::uint64_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrSubresourceMask
        as "tbdrSubresourceMask"
        (mipLevel : "std::uint32_t", slice : "std::uint32_t") -> "std::uint64_t"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrNextWaitedExecEpoch
        as "tbdrNextWaitedExecEpoch"
        (curWaitedExec : "std::uint64_t", currentEpoch : "std::uint64_t",
         waitNeeded : "bool", consumerMatches : "bool",
         producerMatches : "bool") -> "std::uint64_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrNextWaitedDeviceVisEpoch
        as "tbdrNextWaitedDeviceVisEpoch"
        (curWaitedDevVis : "std::uint64_t", currentEpoch : "std::uint64_t",
         waitNeeded : "bool", consumerMatches : "bool", producerMatches : "bool",
         needsDeviceVis : "bool", deviceVisProdMatches : "bool") -> "std::uint64_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrFenceSlotForEpoch
        as "tbdrFenceSlotForEpoch" (epoch : "std::uint64_t") -> "std::uint8_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrCanUseSingleFenceForWrite
        as "tbdrCanUseSingleFenceForWrite"
        (fencePoolEnabled : "bool", writeMultiDisjoint : "bool",
         slotEpoch : "std::uint64_t", eventEpoch : "std::uint64_t",
         slotStages : "std::uint8_t", prodMask : "std::uint8_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.d3d9CrossFrameDiscardMask
        as "d3d9CrossFrameDiscardMask"
        (isTbdr : "bool", isDepthStencil : "bool", isDiscardable : "bool") -> "std::uint8_t"
    , ""
    , "// Tracks 1-5: Compute coalescing, DirectEncodeState, island/carried, geom/opaque, waterline."
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.computeEffectiveSubresourceMask
        as "computeEffectiveSubresourceMask"
        (subMask : "std::uint64_t") -> "std::uint64_t"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.computeSubresourceOverlaps
        as "computeSubresourceOverlaps"
        (entryId : "std::uint64_t", queryId : "std::uint64_t",
         entryMask : "std::uint64_t", queryMask : "std::uint64_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.computeIntraBarrierKind
        as "computeIntraBarrierKind"
        (rawOrWaw : "bool", warOverlap : "bool") -> "std::uint8_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.computeClearWrittenAfterBarrier
        as "computeClearWrittenAfterBarrier"
        (barrierKind : "std::uint8_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.computeClearReadAfterBarrier
        as "computeClearReadAfterBarrier"
        (barrierKind : "std::uint8_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.renderStateDirtyBits
        as "renderStateDirtyBits"
        (state : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.coldBlockNeedsCopy
        as "coldBlockNeedsCopy"
        (dstVer : "std::uint64_t", srcVer : "std::uint64_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.coldBlockNeedsUmaConstCopy
        as "coldBlockNeedsUmaConstCopy"
        (srcHasUma : "bool", dstVer : "std::uint64_t", srcVer : "std::uint64_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.constRangeIncludeMin
        as "constRangeIncludeMin"
        (curMin : "std::uint32_t", curMax : "std::uint32_t",
         start : "std::uint32_t", count : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.constRangeIncludeMax
        as "constRangeIncludeMax"
        (curMax : "std::uint32_t", start : "std::uint32_t",
         count : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.umaFlatOverlayBoundsValid
        as "umaFlatOverlayBoundsValid"
        (minReg : "std::uint32_t", maxReg : "std::uint32_t",
         slotBytes : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.pendingClearCanCoalesceTargets
        as "pendingClearCanCoalesceTargets"
        (curAspects : "std::uint8_t", targetsMatch : "bool", eligible : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.subpassReplayBlockerOrd
        as "subpassReplayBlockerOrd"
        (hasPrefixQuery : "bool", hasUmaBank : "bool", hasUmaRing : "bool") -> "std::uint8_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.carriedHintsCloseMask
        as "carriedHintsCloseMask"
        (passOpen : "bool", openedPasses : "std::uint32_t", hintsValid : "bool",
         explicitMask : "std::uint8_t", hintMask : "std::uint8_t",
         pendingMask : "std::uint8_t") -> "std::uint8_t"
    , ""
    , "enum class DeferredCloseReason : std::uint8_t {"
    , "  NormalFlush = 0u,"
    , "  OrphanCb = 1u,"
    , "  CertifyBoundary = 2u,"
    , "  Conservative = 3u,"
    , "};"
    , ""
    , "struct CarriedDiscardDelta {"
    , "  std::uint32_t colorCount = 0u;"
    , "  std::uint32_t depthCount = 0u;"
    , "  std::uint32_t stencilCount = 0u;"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.shouldPollDeferredCloseLookahead
        as "shouldPollDeferredCloseLookahead"
        (reason : "DeferredCloseReason", tbdr : "bool", passOpen : "bool",
         hasPendingStore : "bool", resetPending : "bool") -> "bool"
        ctors (Dxmt9Semantics.TbdrPassKernel.DeferredCloseReason.normalFlush => "DeferredCloseReason::NormalFlush",
               Dxmt9Semantics.TbdrPassKernel.DeferredCloseReason.orphanCb => "DeferredCloseReason::OrphanCb",
               Dxmt9Semantics.TbdrPassKernel.DeferredCloseReason.certifyBoundary => "DeferredCloseReason::CertifyBoundary",
               Dxmt9Semantics.TbdrPassKernel.DeferredCloseReason.conservative => "DeferredCloseReason::Conservative")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.canApplyDeferredCloseLookahead
        as "canApplyDeferredCloseLookahead"
        (reason : "DeferredCloseReason", tbdr : "bool", dagEnabled : "bool",
         passOpen : "bool", hasPendingStore : "bool", resetPending : "bool",
         hasFreshLookahead : "bool") -> "bool"
        using (Dxmt9Semantics.TbdrPassKernel.shouldPollDeferredCloseLookahead => "shouldPollDeferredCloseLookahead")
        ctors (Dxmt9Semantics.TbdrPassKernel.DeferredCloseReason.normalFlush => "DeferredCloseReason::NormalFlush",
               Dxmt9Semantics.TbdrPassKernel.DeferredCloseReason.orphanCb => "DeferredCloseReason::OrphanCb",
               Dxmt9Semantics.TbdrPassKernel.DeferredCloseReason.certifyBoundary => "DeferredCloseReason::CertifyBoundary",
               Dxmt9Semantics.TbdrPassKernel.DeferredCloseReason.conservative => "DeferredCloseReason::Conservative")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.countCarriedDiscardDelta
        as "countCarriedDiscardDelta"
        (passOpen : "bool", dsDiscardMask : "std::uint8_t", pendingDsMask : "std::uint8_t",
         colorDiscardMask : "std::uint8_t", pendingColorMask : "std::uint8_t") -> "CarriedDiscardDelta"
        structs (Dxmt9Semantics.TbdrPassKernel.CarriedDiscardDelta.mk =>
                   "CarriedDiscardDelta" ["std::uint32_t", "std::uint32_t", "std::uint32_t"])
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.mergedFusionDsDiscardMask
        as "mergedFusionDsDiscardMask"
        (hasInvertedTail : "bool", evDsDiscardMask : "std::uint8_t") -> "std::uint8_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.alphaTestIsAlwaysPass
        as "alphaTestIsAlwaysPass"
        (alphaTestEnable : "std::uint32_t", alphaFunc : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.blendIsOpaqueOverwrite
        as "blendIsOpaqueOverwrite"
        (blendEnable : "std::uint32_t", srcBlend : "std::uint32_t",
         dstBlend : "std::uint32_t", blendOp : "std::uint32_t",
         sepAlphaEnable : "std::uint32_t", srcBlendAlpha : "std::uint32_t",
         dstBlendAlpha : "std::uint32_t", blendOpAlpha : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.ffpStageTileInputTexcoordOrd
        as "ffpStageTileInputTexcoordOrd"
        (colorOp : "std::uint32_t", texCoordIndex : "std::uint32_t",
         texTransformFlags : "std::uint32_t", pointSpriteEnable : "bool",
         hasProgrammableVs : "bool", stage : "std::uint32_t") -> "std::uint8_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.cullModeAllowsSignedArea
        as "cullModeAllowsSignedArea"
        (cullMode : "std::uint32_t", areaPos : "bool", areaNeg : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.cbWaterlineCanRetireCommitted
        as "cbWaterlineCanRetireCommitted"
        (cbSeq : "std::uint64_t", completedMetal4Seq : "std::uint64_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.cbWaterlineAdvanceEpoch
        as "cbWaterlineAdvanceEpoch"
        (curEpoch : "std::uint64_t", cbEpoch : "std::uint64_t") -> "std::uint64_t"
        wide64
    , ""
    , "// Track 3a: Draw-Access & Fullscreen State Eligibility SSOT Kernels."
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrDrawColorWriteMask
        as "tbdrDrawColorWriteMask"
        (boundRtMask : "std::uint8_t", cwe0 : "std::uint32_t",
         cwe1 : "std::uint32_t", cwe2 : "std::uint32_t",
         cwe3 : "std::uint32_t") -> "std::uint8_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrDrawWritesDepth
        as "tbdrDrawWritesDepth"
        (hasDepth : "bool", zEnable : "bool", zWriteEnable : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrDrawReadsDepth
        as "tbdrDrawReadsDepth"
        (hasDepth : "bool", zEnable : "bool", zFunc : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrDrawReadsStencil
        as "tbdrDrawReadsStencil"
        (hasStencil : "bool", stencilEnable : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrDrawFullscreenStateEligible
        as "tbdrDrawFullscreenStateEligible"
        (alphaTestEnable : "std::uint32_t", alphaFunc : "std::uint32_t",
         stencilEnable : "std::uint32_t", stencilFunc : "std::uint32_t",
         twoSided : "std::uint32_t", stencilCcwFunc : "std::uint32_t",
         cullMode : "std::uint32_t", clipPlaneEnable : "std::uint32_t",
         fillMode : "std::uint32_t", zEnable : "std::uint32_t",
         zFunc : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrDrawFullscreenColorMask
        as "tbdrDrawFullscreenColorMask"
        (stateEligible : "bool", blendOpaque : "bool",
         boundRtMask : "std::uint8_t", cwe0 : "std::uint32_t",
         cwe1 : "std::uint32_t", cwe2 : "std::uint32_t",
         cwe3 : "std::uint32_t", psWrittenColorMask : "std::uint8_t") -> "std::uint8_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrDrawFullscreenDepthEligible
        as "tbdrDrawFullscreenDepthEligible"
        (stateEligible : "bool", hasDepth : "bool", zEnable : "std::uint32_t",
         zWriteEnable : "std::uint32_t", zFunc : "std::uint32_t") -> "bool"
    , ""
    , "// Wave 3 (W3.2): Unified regular/fused pass engine & state-transition kernels."
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrPassColorStripMask
        as "tbdrPassColorStripMask"
        (tbdr : "bool", hintsValid : "bool",
         presentColorMask : "std::uint8_t", writtenColorMask : "std::uint8_t",
         clearedColorMask : "std::uint8_t", hasDepthOrStencil : "bool") -> "std::uint8_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrCanElideUnwrittenStencil
        as "tbdrCanElideUnwrittenStencil"
        (tbdr : "bool", stencilUndefinedBefore : "bool", clearsStencil : "bool",
         hintsValid : "bool", passWritesStencil : "bool",
         openAtChunkEnd : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrCanElideDeferredUnwrittenStencil
        as "tbdrCanElideDeferredUnwrittenStencil"
        (tbdr : "bool", stencilUndefinedAtOpen : "bool",
         passEverWroteStencil : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrResolveColorLoadActionOrd
        as "tbdrResolveColorLoadActionOrd"
        (clearing : "bool", tbdr : "bool", undefinedBefore : "bool",
         fullscreenOverwrite : "bool", undefinedLegacy : "bool") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrResolveColorStoreActionOrd
        as "tbdrResolveColorStoreActionOrd"
        (deferColor : "bool", hasResolve : "bool", discardColor : "bool") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrResolveDsLoadActionOrd
        as "tbdrResolveDsLoadActionOrd"
        (clearing : "bool", tbdr : "bool", allowDontCare : "bool") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrResolveDsStoreActionOrd
        as "tbdrResolveDsStoreActionOrd"
        (deferStore : "bool", eagerDiscard : "bool") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrAttachmentNeedsPrivateBacking
        as "tbdrAttachmentNeedsPrivateBacking"
        (loadActOrd : "std::uint32_t", storeActOrd : "std::uint32_t",
         needPrivateForSrgb : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrDsWrittenInPass
        as "tbdrDsWrittenInPass"
        (hasDs : "bool", hasDepth : "bool", hasStencil : "bool", tbdr : "bool",
         clearDepth : "bool", clearStencil : "bool", hintsValid : "bool",
         passWritesDepth : "bool", passWritesStencil : "bool",
         depthStoreOrd : "std::uint32_t", stencilStoreOrd : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TbdrPassKernel.tbdrStateChangeDirtyBits
        as "tbdrStateChangeDirtyBits"
        (declOrFvfChanged : "bool", vsChanged : "bool", hasVs : "bool",
         psChanged : "bool", hasPs : "bool", fogTableActive : "bool") -> "std::uint8_t"
    , ""
    , "// ============================================================================"
    , "// R-VERIF-11.1 / 12: DirectBindingShadow & PassAndBarrier Extracted Kernels"
    , "// ============================================================================"
    , ""
    , "enum class TbdrHazardKind : std::uint8_t {"
    , "  Raw = 0u,"
    , "  War = 1u,"
    , "  Waw = 2u,"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Pass.needsDeviceVisibility
        as "tbdrHazardNeedsDeviceVisibility"
        (hk : "TbdrHazardKind") -> "bool"
        ctors (Dxmt9Pass.HazardKind.raw => "TbdrHazardKind::Raw",
               Dxmt9Pass.HazardKind.war => "TbdrHazardKind::War",
               Dxmt9Pass.HazardKind.waw => "TbdrHazardKind::Waw")
    , ""
    , dxmt9_cpp_fn% Dxmt9Pass.isSatisfiedScalar
        as "tbdrBarrierIsSatisfied"
        (waited : "std::uint64_t", hazardEpoch : "std::uint64_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Pass.islandRequiresUmaRing
        as "tbdrIslandRequiresUmaRing"
        (hasUmaConst : "bool", hasSharedUp : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Pass.allowIslandHoistEx
        as "tbdrAllowIslandHoistEx"
        (hasUmaConst : "bool", hasSharedUp : "bool", hasInOrderUpload : "bool") -> "bool"
    , ""
    , "struct TbdrGroupStoreHints {"
    , "  std::uint8_t colorDiscardMask = 0u;"
    , "  std::uint8_t dsDiscardMask = 0u;"
    , "  std::uint8_t deferColorStoreMask = 0u;"
    , "  bool deferDsStore = false;"
    , "  bool openAtChunkEnd = false;"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Pass.allowIslandSchedule
        as "tbdrAllowIslandSchedule"
        (hasUmaConst : "bool", hasSharedUp : "bool", hasInOrderUpload : "bool",
         hasUmaRing : "bool", atomicSingleCb : "bool") -> "bool"
        using (Dxmt9Pass.allowIslandHoistEx => "tbdrAllowIslandHoistEx")
    , ""
    , dxmt9_cpp_fn% Dxmt9Pass.canCoalesceScheduledPair
        as "tbdrCanCoalesceScheduledPair"
        (prevValid : "bool", curValid : "bool", sameTargets : "bool",
         sameSrgb : "bool", origOrderIncreasing : "bool", curHasClear : "bool",
         hasSelfRawHazard : "bool", curFeedsNextFusion : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Pass.finalizeGroupStoreHints
        as "tbdrFinalizeGroupStoreHints"
        (groupValid : "bool", hasInvertedTail : "bool",
         tailColorDiscard : "std::uint8_t", tailDsDiscard : "std::uint8_t",
         tailDeferColor : "std::uint8_t", tailDeferDs : "bool",
         tailOpenAtEnd : "bool") -> "TbdrGroupStoreHints"
        structs (Dxmt9Pass.GroupStoreHints.mk => "TbdrGroupStoreHints"
                   ["std::uint8_t", "std::uint8_t", "std::uint8_t", "bool", "bool"])
    , ""
    , dxmt9_cpp_fn% Dxmt9Pass.evalSubpassPairGateOrd
        as "tbdrSubpassPairGateOrd"
        (scanChunk : "bool", splitByPerN : "bool", hitQueryOrInPassClear : "bool",
         hasSharedUp : "bool", hasUmaRing : "bool", boundedContiguous : "bool",
         hasBlockingUpload : "bool") -> "std::uint8_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Pass.shouldClosePassBeforeIsland
        as "tbdrShouldClosePassBeforeIsland"
        (useHoist : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Pass.shouldCopyStateBeforeUnfusedPass
        as "tbdrShouldCopyStateBeforeUnfusedPass"
        (useHoist : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Pass.evalFusionPairPreFilterOrd
        as "tbdrFusionPairPreFilterOrd"
        (feedsRt : "bool", prodOpenAtEnd : "bool", anySrgb : "bool", dsConflict : "bool",
         surfacesCompatible : "bool", consumerShaderPreRejectOrd : "std::uint8_t") -> "std::uint8_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Pass.evalConsumerSlotPreRejectOrd
        as "tbdrConsumerSlotPreRejectOrd"
        (isVertexSlot : "bool", isProgrammablePs : "bool", psKnown : "bool",
         psSlotValid : "bool", psSlotVPos : "bool", vsKnown : "bool",
         vsValid : "bool") -> "std::uint8_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Pass.combineConsumerPreRejectOrd
        as "tbdrCombineConsumerPreRejectOrd"
        (passWholePreReject : "std::uint8_t", fedRejectPsCoord : "bool",
         fedRejectVs : "bool") -> "std::uint8_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Pass.isPureBufferUpload
        as "tbdrIsPureBufferUpload"
        (hasTextureUpload : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Pass.canBridgeUploadGapInOrder
        as "tbdrCanBridgeUploadGapInOrder"
        (prevFeedsCur : "bool", gapOnlyStateOrPureBufUpload : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Pass.evalPendingUploadRangeLookup
        as "tbdrEvalPendingUploadRangeLookup"
        (byteOffset : "std::uint64_t", copyDst : "std::uint64_t",
         copySize : "std::uint64_t", isDiscardFull : "bool") -> "std::uint8_t"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Pass.vsPosTransformIsValid
        as "tbdrVsPosTransformIsValid"
        (kind : "std::uint8_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Pass.vsPosTransformIsDirectNdc
        as "tbdrVsPosTransformIsDirectNdc"
        (kind : "std::uint8_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Pass.vsPosTransformIsMatrix
        as "tbdrVsPosTransformIsMatrix"
        (kind : "std::uint8_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Pass.vsPosTransformForcesWOne
        as "tbdrVsPosTransformForcesWOne"
        (kind : "std::uint8_t") -> "bool"
    , ""
    , "enum class ShadowBufferBindAction : std::uint8_t {"
    , "  Skip = 0u,"
    , "  SetBuffer = 1u,"
    , "  SetOffset = 2u,"
    , "};"
    , ""
    , "struct ShadowRasterizerDelta {"
    , "  bool initClipWinding = false;"
    , "  bool fillChanged = false;"
    , "  bool cullChanged = false;"
    , "  bool biasChanged = false;"
    , "  bool depthClipChanged = false;"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9State.BindingShadow.decidePsoBindScalar
        as "shadowDecidePsoBind"
        (lastPso : "std::uint64_t", psoHandle : "std::uint64_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9State.BindingShadow.decideConstSlotBindAction
        as "shadowDecideConstBind"
        (curHandle : "std::uint64_t", curOffset : "std::uint64_t",
         handle : "std::uint64_t", offset : "std::uint64_t") -> "ShadowBufferBindAction"
        ctors (Dxmt9State.BindingShadow.BufferBindAction.skip => "ShadowBufferBindAction::Skip",
               Dxmt9State.BindingShadow.BufferBindAction.setBuffer => "ShadowBufferBindAction::SetBuffer",
               Dxmt9State.BindingShadow.BufferBindAction.setOffset => "ShadowBufferBindAction::SetOffset")
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9State.BindingShadow.decideStreamSlotBindAction
        as "shadowDecideStreamBind"
        (valid : "bool", curHandle : "std::uint64_t", curOffset : "std::uint64_t",
         curStride : "std::uint32_t", handle : "std::uint64_t",
         offset : "std::uint64_t", stride : "std::uint32_t") -> "ShadowBufferBindAction"
        ctors (Dxmt9State.BindingShadow.BufferBindAction.skip => "ShadowBufferBindAction::Skip",
               Dxmt9State.BindingShadow.BufferBindAction.setBuffer => "ShadowBufferBindAction::SetBuffer",
               Dxmt9State.BindingShadow.BufferBindAction.setOffset => "ShadowBufferBindAction::SetOffset")
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9State.BindingShadow.decideSimpleHandleSlotBind
        as "shadowDecideSimpleHandleBind"
        (valid : "bool", curHandle : "std::uint64_t", handle : "std::uint64_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9State.BindingShadow.decideRasterizerDeltaScalar
        as "shadowDecideRasterizerDelta"
        (hasBound : "bool", lastFill : "std::uint32_t", lastCull : "std::uint32_t",
         lastDepth : "std::uint32_t", lastSlope : "std::uint32_t",
         lastDepthClip : "std::uint32_t",
         fill : "std::uint32_t", cull : "std::uint32_t",
         depth : "std::uint32_t", slope : "std::uint32_t",
         depthClip : "std::uint32_t") -> "ShadowRasterizerDelta"
        structs (Dxmt9State.BindingShadow.RasterizerBindDelta.mk => "ShadowRasterizerDelta"
                   ["bool", "bool", "bool", "bool", "bool"])
    , ""
    , "// ============================================================================"
    , "// Stage 1-B2: ProgressLedger Monotonic Watermark & Fail-Stop Rebase Kernels"
    , "// ============================================================================"
    , ""
    , "struct QueueFailStopRebaseDecision {"
    , "  std::uint64_t newCompletedSeq = 0u;"
    , "  std::uint64_t newPresentCompletedSeq = 0u;"
    , "  std::uint64_t newDirectEncodedSeq = 0u;"
    , "  std::uint64_t newCompletedPresentOrdinal = 0u;"
    , "  std::uint64_t newEncodedOrdinal = 0u;"
    , "  std::uint64_t newNextExecuteOrdinal = 0u;"
    , "  std::uint64_t newSpscHead = 0u;"
    , "  std::uint64_t newSpscTail = 0u;"
    , "};"
    , ""
    , "struct SharedRingRebaseDecision {"
    , "  std::uint64_t newConsumerSeq = 0u;"
    , "  std::uint64_t newCompletedProducerSeq = 0u;"
    , "  std::uint64_t newRequestedFlushSeq = 0u;"
    , "  std::uint64_t newCompletedPresentOrdinal = 0u;"
    , "  std::uint64_t newUploadConsumerCursor = 0u;"
    , "  std::uint64_t newConstGpuCompletedCursor = 0u;"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ProgressLedger.advanceWatermarkMonotonic
        as "advanceWatermarkMonotonic"
        (cur : "std::uint64_t", target : "std::uint64_t") -> "std::uint64_t"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ProgressLedger.computeQueueFailStopRebase
        as "computeQueueFailStopRebase"
        (curCompletedSeq : "std::uint64_t", curPresentCompletedSeq : "std::uint64_t",
         curDirectEncodedSeq : "std::uint64_t", curCompletedPresentOrd : "std::uint64_t",
         lastAdmittedSeq : "std::uint64_t", lastAdmittedOrd : "std::uint64_t",
         lastPresentOrd : "std::uint64_t") -> "QueueFailStopRebaseDecision"
        structs (Dxmt9Semantics.ProgressLedger.QueueFailStopRebaseResult.mk =>
                   "QueueFailStopRebaseDecision"
                   ["std::uint64_t", "std::uint64_t", "std::uint64_t", "std::uint64_t",
                    "std::uint64_t", "std::uint64_t", "std::uint64_t", "std::uint64_t"])
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ProgressLedger.computeSharedRingRebase
        as "computeSharedRingRebase"
        (cmdProducerSeq : "std::uint64_t", cmdProducerPresentOrd : "std::uint64_t",
         uploadProducerCursor : "std::uint64_t",
         constProducerCursor : "std::uint64_t") -> "SharedRingRebaseDecision"
        structs (Dxmt9Semantics.ProgressLedger.SharedRingRebaseResult.mk =>
                   "SharedRingRebaseDecision"
                   ["std::uint64_t", "std::uint64_t", "std::uint64_t",
                    "std::uint64_t", "std::uint64_t", "std::uint64_t"])
        wide64
    , ""
    , "}  // namespace dxmt9::direct_wire::generated"
    ]

-- ============================================================================
-- Target 2c: `src/dxmt9/metal_base/generated/dxmt9_pipeline_policy_tables.generated.hpp`
-- ============================================================================

def emitPipelinePolicyTablesHeader : String :=
  joinLines <|
    banner "Dxmt9Semantics.{TexturePolicyPresent,PsoCacheNonInterference}Semantics" ++
    [ ""
    , "#include <cstdint>"
    , ""
    , "namespace dxmt9::pipeline::generated {"
    , ""
    , "// ============================================================================"
    , "// F-BACK-3.1, 3.3, 3.4: Texture Usage Lattice, Present Pacing ADT & MTLHeap"
    , "// ============================================================================"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.promoteTextureUsageMask
        as "promoteTextureUsageMask"
        (curMask : "std::uint32_t", reqMask : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.isTextureFeedbackLoop
        as "isTextureFeedbackLoop"
        (rtTexId : "std::uint64_t", sampledTexId : "std::uint64_t",
         rtBound : "bool", sampledBound : "bool") -> "bool"
    , ""
    , "enum class PresentPacingModeKind : std::uint8_t {"
    , "  Headless = 0u,"
    , "  ImmediateUnlocked = 1u,"
    , "  DisplaySynced = 2u,"
    , "  PacedDuration = 3u,"
    , "};"
    , ""
    , "struct PresentPacingModeResult {"
    , "  PresentPacingModeKind kind = PresentPacingModeKind::ImmediateUnlocked;"
    , "  std::uint32_t effectiveInterval = 0u;"
    , "};"
    , ""
    , "// App interval ordinals match core::PresentInterval: 0=Immediate, 1=Default, 2=Two."
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.resolveEffectivePresentIntervalOrd
        as "resolveEffectivePresentInterval"
        (appIntervalOrd : "std::uint32_t", overrideInterval : "std::int32_t",
         disableVsync : "bool") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.resolvePresentPacingModeOrd
        as "resolvePresentPacingMode"
        (appIntervalOrd : "std::uint32_t", overrideInterval : "std::int32_t",
         disableVsync : "bool", layerDisplaySync : "bool",
         headless : "bool") -> "PresentPacingModeResult"
        using (Dxmt9Semantics.TexturePolicyPresent.resolveEffectivePresentIntervalOrd => "resolveEffectivePresentInterval")
        ctors (Dxmt9Semantics.TexturePolicyPresent.PresentPacingModeKind.headless => "PresentPacingModeKind::Headless",
               Dxmt9Semantics.TexturePolicyPresent.PresentPacingModeKind.immediateUnlocked => "PresentPacingModeKind::ImmediateUnlocked",
               Dxmt9Semantics.TexturePolicyPresent.PresentPacingModeKind.displaySynced => "PresentPacingModeKind::DisplaySynced",
               Dxmt9Semantics.TexturePolicyPresent.PresentPacingModeKind.pacedDuration => "PresentPacingModeKind::PacedDuration")
        structs (Dxmt9Semantics.TexturePolicyPresent.PresentPacingModeResult.mk => "PresentPacingModeResult")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.advanceClockTickNs
        as "advanceClockTickNs"
        (prevTickNs : "std::uint64_t", nowNs : "std::uint64_t",
         periodNs : "std::uint64_t", leadMarginNs : "std::uint64_t",
         maxBacklogFrames : "std::uint32_t") -> "std::uint64_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.asyncPresentEligible
        as "asyncPresentEligible"
        (asyncEnabled : "bool", isImmediate : "bool", hasFrameLimit : "bool",
         hasClockHz : "bool", isHeadless : "bool", hasCapture : "bool",
         hasMirror : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.stepJitPacerDelayNs
        as "stepJitPacerDelayNs"
        (curDelayNs : "std::uint64_t", observedBlockNs : "std::uint64_t",
         targetNs : "std::uint64_t", incThreshNs : "std::uint64_t",
         lowGuardNs : "std::uint64_t", maxStepUpNs : "std::uint64_t",
         maxDelayNs : "std::uint64_t", isFifo : "bool", dropped : "bool",
         resetFlag : "bool") -> "std::uint64_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.halfRefreshDisplayPeriodNs
        as "halfRefreshDisplayPeriodNs"
        (refreshHz : "std::uint32_t") -> "std::uint64_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.halfRefreshProducerPeriodNs
        as "halfRefreshProducerPeriodNs"
        (refreshHz : "std::uint32_t") -> "std::uint64_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.computeHalfRefreshPacerDelayNs
        as "computeHalfRefreshPacerDelayNs"
        (curJitDelayNs : "std::uint64_t", frameElapsedNs : "std::uint64_t",
         producerPeriodNs : "std::uint64_t", maxDelayNs : "std::uint64_t",
         dropped : "bool", resetFlag : "bool") -> "std::uint64_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.dualTickRealPresentNs
        as "dualTickRealPresentNs"
        (anchorReadyNs : "std::uint64_t", displayPeriodNs : "std::uint64_t",
         gpuFgEstNs : "std::uint64_t") -> "std::uint64_t"
    , ""
    , s!"inline constexpr std::uint64_t kHeapEligibilityMaxBytes = {kHeapEligibilityFootprintBytes}ull;"
    , s!"inline constexpr std::uint64_t kManagedHeapBufferMaxBytes = {kManagedHeapBufferMaxBytes}ull;"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.usageBlocksHeap
        as "usageBlocksHeapAllocation" (usage : "std::uint32_t") -> "bool"
    , ""
    , "// Returns HeapFamily ordinal (0=PrivateTexture, 1=SharedTextureUm), or 0xFFu for direct."
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.classifyTextureHeapWithSharedOrd
        as "classifyTextureHeapFamily"
        (footprintBytes : "std::uint64_t", poolOrd : "std::uint32_t",
         usage : "std::uint32_t", isShared : "bool" = "false") -> "std::uint8_t"
        using (Dxmt9Semantics.TexturePolicyPresent.usageBlocksHeap => "usageBlocksHeapAllocation")
    , ""
    , "// Track 3a: MTLHeap family storage-mode guard (aa52c991)."
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.heapStorageModeCompatible
        as "heapStorageModeCompatible"
        (familyStorageMode : "std::uint32_t", texStorageMode : "std::uint32_t") -> "bool"
    , ""
    , "// Track 3a: Core buffer versioned-backing / rename predicates (0823c701)."
    , dxmt9_cpp_fn% Dxmt9Semantics.ResourceCreate.coreBufferIsDynamicRename
        as "coreBufferIsDynamicRename"
        (corePool : "std::uint32_t", coreUsage : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ResourceCreate.coreBufferIsManagedVersioned
        as "coreBufferIsManagedVersioned"
        (corePool : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ResourceCreate.coreBufferHasVersionedBacking
        as "coreBufferHasVersionedBacking"
        (corePool : "std::uint32_t", coreUsage : "std::uint32_t") -> "bool"
        using (Dxmt9Semantics.ResourceCreate.coreBufferIsManagedVersioned => "coreBufferIsManagedVersioned",
               Dxmt9Semantics.ResourceCreate.coreBufferIsDynamicRename => "coreBufferIsDynamicRename")
    , ""
    , "// Returns HeapFamily ordinal (2=SharedBuffer), or 0xFFu for direct."
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.classifyBufferHeapOrd
        as "classifyBufferHeapFamily"
        (footprintBytes : "std::uint64_t", poolOrd : "std::uint32_t",
         usage : "std::uint32_t") -> "std::uint8_t"
        using (Dxmt9Semantics.TexturePolicyPresent.usageBlocksHeap => "usageBlocksHeapAllocation")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.heapEligibleForReclaim
        as "heapEligibleForReclaim"
        (liveMembers : "std::uint32_t", lastUsedSeq : "std::uint64_t",
         completedSeq : "std::uint64_t") -> "bool"
    , ""
    , "// ============================================================================"
    , "// F-BACK-4.1..4.2 & F-REC-1.1: Archive Admission & Snapshot Cache Non-Interference"
    , "// ============================================================================"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PsoCacheNonInterference.isProductionArchiveEligibleFlat
        as "isProductionArchiveEligible"
        (trimUnusedVaryings : "bool", forceFullscreenVertex : "bool",
         flipTranslatedVertexY : "bool", forceFragmentShaderColor : "bool",
         disableAlphaTest : "bool", disableFog : "bool",
         forceTextureWhite : "bool", forceSampledDepthWhite : "bool",
         hasFragmentMode : "bool", forcePixelVFlip : "bool",
         debugFfpUv : "bool", debugFfpTexture : "bool",
         debugFfpAlpha : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PsoCacheNonInterference.archiveBackendNamespace
        as "archiveBackendNamespace" (airBackend : "bool") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PsoCacheNonInterference.snapshotCacheEntryValid
        as "snapshotCacheEntryValid"
        (entryEpoch : "std::uint64_t", curEpoch : "std::uint64_t",
         entryHash : "std::uint64_t", curHash : "std::uint64_t",
         dirty : "bool") -> "bool"
    , ""
    , "// Wave 2 (W2.3): Archive compaction, milestone save, and remediation policies."
    , "enum class ArchiveRemediationAction : std::uint8_t {"
    , "  None = 0u,"
    , "  WriteAbiStamp = 1u,"
    , "  RenameOutdated = 2u,"
    , "  RenameCorrupt = 3u,"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PsoCacheNonInterference.shouldEnableSessionCompaction
        as "shouldEnableSessionCompaction"
        (explicitRequest : "bool", populatedDeltaSlots : "std::uint32_t",
         maxDeltaSlots : "std::uint32_t", totalDeltaBytes : "std::uint64_t",
         baseBytes : "std::uint64_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PsoCacheNonInterference.shouldCommitCompactedBase
        as "shouldCommitCompactedBase"
        (compactionSessionActive : "bool", capturedPipelines : "std::uint64_t",
         minCapturedForCommit : "std::uint64_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PsoCacheNonInterference.compactedBaseMinBytes
        as "compactedBaseMinBytes"
        (existingBaseBytes : "std::uint64_t", maxExistingDeltaBytes : "std::uint64_t",
         minRetentionPercent : "std::uint64_t") -> "std::uint64_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PsoCacheNonInterference.shouldPromoteCompactedBaseBytes
        as "shouldPromoteCompactedBaseBytes"
        (candidateBytes : "std::uint64_t", existingBaseBytes : "std::uint64_t",
         maxExistingDeltaBytes : "std::uint64_t",
         minRetentionPercent : "std::uint64_t") -> "bool"
        using (Dxmt9Semantics.PsoCacheNonInterference.compactedBaseMinBytes => "compactedBaseMinBytes")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PsoCacheNonInterference.compactionMinCapturedForCommit
        as "compactionMinCapturedForCommit"
        (minCapturedBase : "std::uint64_t", existingBasePsoCount : "std::uint64_t",
         maxExistingDeltaPsoCount : "std::uint64_t", existingBaseBytes : "std::uint64_t",
         maxExistingDeltaBytes : "std::uint64_t",
         minRetentionPercent : "std::uint64_t") -> "std::uint64_t"
        using (Dxmt9Semantics.PsoCacheNonInterference.compactedBaseMinBytes => "compactedBaseMinBytes")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PsoCacheNonInterference.shouldMilestoneSave
        as "shouldMilestoneSave"
        (savePoisoned : "bool", presentCount : "std::uint64_t",
         lastNewEntryPresent : "std::uint64_t", entriesAddedThisSession : "std::uint64_t",
         entriesAddedAtLastSave : "std::uint64_t", savesPerformed : "std::uint64_t",
         presentMilestone : "std::uint64_t", quiescencePresents : "std::uint64_t",
         reArmBatchEntries : "std::uint64_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PsoCacheNonInterference.classifyArchiveRemediation
        as "classifyArchiveRemediation"
        (fileExists : "bool", fileTooSmall : "bool", abiStampPresent : "bool",
         abiMatches : "bool", loadSucceeded : "bool",
         failureKind : "std::uint32_t") -> "ArchiveRemediationAction"
        ctors (Dxmt9Semantics.PsoCacheNonInterference.ArchiveRemediationAction.None => "ArchiveRemediationAction::None",
               Dxmt9Semantics.PsoCacheNonInterference.ArchiveRemediationAction.WriteAbiStamp => "ArchiveRemediationAction::WriteAbiStamp",
               Dxmt9Semantics.PsoCacheNonInterference.ArchiveRemediationAction.RenameOutdated => "ArchiveRemediationAction::RenameOutdated",
               Dxmt9Semantics.PsoCacheNonInterference.ArchiveRemediationAction.RenameCorrupt => "ArchiveRemediationAction::RenameCorrupt")
    , ""
    , "// Track 5: Memoryless -> Private promotion & MTLResidencySet constraints."
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.surfaceEligibleForMemoryless
        as "surfaceEligibleForMemoryless"
        (depthAliased : "bool", tbdrOpts : "bool", supportsApple3 : "bool",
         discardable : "bool", lockable : "bool", shared : "bool",
         isDepthStencil : "bool", sampleCountGt1 : "bool",
         isPrivateStorage : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.surfaceShouldRegisterInResidency
        as "surfaceShouldRegisterInResidency"
        (hasTexture : "bool", isMemoryless : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.surfaceShouldCreatePrivateSrgbView
        as "surfaceShouldCreatePrivateSrgbView"
        (supportsSrgbView : "bool", isMemoryless : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.surfaceUndefinedAspectMaskOnCreate
        as "surfaceUndefinedAspectMaskOnCreate"
        (tbdrOpts : "bool", shared : "bool", depthAliased : "bool") -> "std::uint8_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.surfacePromoteRetireSeq
        as "surfacePromoteRetireSeq"
        (retireSeqId : "std::uint64_t", lastUsedSeqId : "std::uint64_t") -> "std::uint64_t"
        wide64
    , ""
    , "// Track C (3.9): Present / Async Ring / HUD Policy SSOT."
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.resolvePresentHdrActive
        as "resolvePresentHdrActive"
        (hdrCfg : "bool", isOffscreen : "bool", supportsEdr : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.resolvePresentLayerPixelFormat
        as "resolvePresentLayerPixelFormat"
        (hdrActive : "bool") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.resolvePresentLayerFramebufferOnly
        as "resolvePresentLayerFramebufferOnly"
        (forceNonFbOnly : "bool", envFbOnly : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.clampPresentMaxDrawableCount
        as "clampPresentMaxDrawableCount"
        (requested : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.resolvePresentTargetDim
        as "resolvePresentTargetDim"
        (drawableDim : "std::uint64_t", fallbackDim : "std::uint64_t") -> "std::uint64_t"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.resolvePresentSdrPipelineIdx
        as "resolvePresentSdrPipelineIdx"
        (opaqueAlpha : "bool", applyGamma : "bool") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.resolvePresentHdrPipelineIdx
        as "resolvePresentHdrPipelineIdx"
        (opaqueAlpha : "bool", sourceIsFloat : "bool", applyGamma : "bool") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.presentBlitFastPathEligible
        as "presentBlitFastPathEligible"
        (allowBlit : "bool", hasOutput : "bool", useAsyncRing : "bool",
         hdrActive : "bool", fbOnly : "bool", applyGamma : "bool",
         opaqueAlpha : "bool", hasSrc : "bool", hasDst : "bool",
         srcW : "std::uint64_t", srcH : "std::uint64_t",
         dstW : "std::uint64_t", dstH : "std::uint64_t",
         srcFmt : "std::uint64_t", dstFmt : "std::uint64_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.shouldSplitPresentCommandBuffer
        as "shouldSplitPresentCommandBuffer"
        (hasActiveSceneWork : "bool", canCoalescePresent : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.workerGpuInFlightPresentTarget
        as "workerGpuInFlightPresentTarget"
        (presentOrdinal : "std::uint64_t", maxGpuInFlight : "std::uint32_t") -> "std::uint64_t"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.asyncPresentRingNeedsRealloc
        as "asyncPresentRingNeedsRealloc"
        (curW : "std::uint32_t", curH : "std::uint32_t", curFmt : "std::uint32_t",
         reqW : "std::uint32_t", reqH : "std::uint32_t", reqFmt : "std::uint32_t",
         hasSlot0 : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.asyncPresentSlotBlitCompatible
        as "asyncPresentSlotBlitCompatible"
        (hasSrc : "bool", hasDst : "bool", hasQueue : "bool",
         srcW : "std::uint64_t", srcH : "std::uint64_t", srcFmt : "std::uint64_t",
         dstW : "std::uint64_t", dstH : "std::uint64_t", dstFmt : "std::uint64_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.resolvePresentLayerDisplaySync
        as "resolvePresentLayerDisplaySync"
        (pacingDisplaySync : "bool", asyncEligible : "bool",
         isOffscreen : "bool", asyncDisplaySync : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.hudActualFpsCenti
        as "hudActualFpsCenti"
        (frames : "std::uint64_t", elapsedNs : "std::uint64_t") -> "std::uint64_t"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.computeAsyncPresentTargetVsyncNs
        as "computeAsyncPresentTargetVsyncNs"
        (nowNs : "std::uint64_t", lastPresentedNs : "std::uint64_t",
         lastScheduledVsyncNs : "std::uint64_t", periodNs : "std::uint64_t") -> "std::uint64_t"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.computeAsyncPresentSleepNs
        as "computeAsyncPresentSleepNs"
        (nowNs : "std::uint64_t", targetVsyncNs : "std::uint64_t",
         leadNs : "std::uint64_t", periodNs : "std::uint64_t") -> "std::uint64_t"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.stepAsyncPresentLeadNs
        as "stepAsyncPresentLeadNs"
        (curLeadNs : "std::uint64_t", emaBlitNs : "std::uint64_t",
         periodNs : "std::uint64_t", missedDeadline : "bool") -> "std::uint64_t"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.detectAsyncPresentDeadlineMiss
        as "detectAsyncPresentDeadlineMiss"
        (hadAnchor : "bool", presentedTimeNs : "std::uint64_t",
         targetVsyncNs : "std::uint64_t", presentedDeltaNs : "std::uint64_t",
         periodNs : "std::uint64_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.refineAsyncPresentPeriodNs
        as "refineAsyncPresentPeriodNs"
        (curPeriodNs : "std::uint64_t", nomPeriodNs : "std::uint64_t",
         observedDeltaNs : "std::uint64_t") -> "std::uint64_t"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.shouldRefreshHudNs
        as "shouldRefreshHudNs"
        (nowNs : "std::uint64_t", lastRefreshNs : "std::uint64_t",
         minIntervalNs : "std::uint64_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.hudSaturatingDelta
        as "hudSaturatingDelta"
        (curr : "std::uint64_t", prev : "std::uint64_t") -> "std::uint64_t"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.hudAvgDivisor
        as "hudAvgDivisor"
        (frames : "std::uint64_t") -> "std::uint64_t"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TexturePolicyPresent.hudShouldActivate
        as "hudShouldActivate"
        (hudEnabled : "bool", mtlHudEnv : "bool") -> "bool"
    , ""
    , "// ============================================================================"
    , "// R-VERIF-11.2: DirectPsoMemo Slot Lookup & Victim Selection Kernels"
    , "// ============================================================================"
    , ""
    , dxmt9_cpp_fn% Dxmt9State.PsoMemo.psoMemoLookupWay
        as "psoMemoLookupWay"
        (way0Handle : "std::uint64_t", way0Match : "bool",
         way1Handle : "std::uint64_t", way1Match : "bool") -> "std::uint8_t"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9State.PsoMemo.psoMemoInsertTargetWay
        as "psoMemoInsertTargetWay"
        (readyHandle : "std::uint64_t", nextBit : "bool") -> "std::uint8_t"
        wide64
    , ""
    , "}  // namespace dxmt9::pipeline::generated"
    ]


-- ============================================================================
-- Target 14: `src/dxmt9/tracing/generated/dxmt9_tracing_policy_tables.generated.hpp`
-- ============================================================================

def emitTracingPolicyTablesHeader : String :=
  joinLines <|
    banner "Dxmt9Semantics.TracingHresultSemantics (F-TRACE-1.2..1.3, F-TRACE-2.1)" ++
    [ ""
    , "#include <cstdint>"
    , ""
    , "namespace dxmt9::tracing::generated {"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TracingHresult.checkCausalBracket
        as "checkCausalBracket"
        (tsA : "std::int64_t", tsB : "std::int64_t",
         bracketUncertainty : "std::int64_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TracingHresult.canEvictTraceArtifact
        as "canEvictTraceArtifact"
        (refCount : "std::uint32_t", liveOwner : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TracingHresult.triggerRefreshBudgetNs
        as "triggerRefreshBudgetNs"
        (refreshHz : "std::uint32_t") -> "std::uint64_t"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TracingHresult.triggerCompareValue
        as "triggerCompareValue"
        (observed : "std::uint64_t", threshold : "std::uint64_t",
         modeCode : "std::uint8_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TracingHresult.triggerCanFireNow
        as "triggerCanFireNow"
        (fires : "std::uint32_t", maxFires : "std::uint32_t",
         nowNs : "std::uint64_t", lastFireNs : "std::uint64_t",
         cooldownMs : "std::uint32_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TracingHresult.triggerNextStreak
        as "triggerNextStreak"
        (matched : "bool", prevStreak : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TracingHresult.triggerShouldFireOnStreak
        as "triggerShouldFireOnStreak"
        (nextStreak : "std::uint32_t", consecutiveFrames : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TracingHresult.triggerCompareRefreshBudgetRatio
        as "triggerCompareRefreshBudgetRatio"
        (cbGpuPeakNs : "std::uint64_t", budgetNs : "std::uint64_t",
         thresholdPermille : "std::uint64_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TracingHresult.triggerNextHitchStreak
        as "triggerNextHitchStreak"
        (hasLastOrdinal : "bool", lastOrdinal : "std::uint64_t",
         curOrdinal : "std::uint64_t", prevStreak : "std::uint32_t") -> "std::uint32_t"
        wide64
    , ""
    , "}  // namespace dxmt9::tracing::generated"
    ]

end Dxmt9Semantics.Codegen
