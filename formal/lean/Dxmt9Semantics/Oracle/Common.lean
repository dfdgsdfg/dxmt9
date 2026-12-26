import Dxmt9Semantics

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
open Dxmt9Semantics.DeviceLifecycle
open Dxmt9Semantics.QueryApi
open Dxmt9Semantics.FactoryCapsAlgebra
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

namespace Dxmt9Semantics.Oracle

def bool01 (b : Bool) : String := if b then "1" else "0"

def swizzleId : MetalSwizzle → Nat
  | .zero => 0
  | .one => 1
  | .red => 2
  | .green => 3
  | .blue => 4
  | .alpha => 5

def metalPixelFormatId : MetalPixelFormat → Nat
  | .a8Unorm => 1
  | .r8Unorm => 10
  | .r8UnormSrgb => 11
  | .r16Unorm => 20
  | .r16Float => 25
  | .rg8Unorm => 30
  | .rg8UnormSrgb => 31
  | .rg8Snorm => 32
  | .b5g6r5Unorm => 40
  | .abgr4Unorm => 42
  | .bgr5a1Unorm => 43
  | .r32Float => 55
  | .rg16Unorm => 60
  | .rg16Snorm => 62
  | .rg16Float => 65
  | .rgba8Unorm => 70
  | .rgba8UnormSrgb => 71
  | .rgba8Snorm => 72
  | .bgra8Unorm => 80
  | .bgra8UnormSrgb => 81
  | .bgrx8Unorm => 8388688
  | .bgrx8UnormSrgb => 8388689
  | .rgb10a2Unorm => 90
  | .bgr10a2Unorm => 94
  | .rg32Float => 105
  | .rgba16Unorm => 110
  | .rgba16Snorm => 112
  | .rgba16Float => 115
  | .rgba32Float => 125
  | .bc1Rgba => 130
  | .bc1RgbaSrgb => 131
  | .bc2Rgba => 132
  | .bc2RgbaSrgb => 133
  | .bc3Rgba => 134
  | .bc3RgbaSrgb => 135
  | .bc4RUnorm => 140
  | .bc5RgUnorm => 142
  | .depth16Unorm => 250
  | .depth32Float => 252
  | .depth24UnormStencil8 => 255
  | .depth32FloatStencil8 => 260

def parseD3dFormat? : String → Option D3dFormat
  | "A8R8G8B8" => some .a8r8g8b8
  | "X8R8G8B8" => some .x8r8g8b8
  | "A8B8G8R8" => some .a8b8g8r8
  | "X8B8G8R8" => some .x8b8g8r8
  | "R5G6B5" => some .r5g6b5
  | "A1R5G5B5" => some .a1r5g5b5
  | "X1R5G5B5" => some .x1r5g5b5
  | "A4R4G4B4" => some .a4r4g4b4
  | "X4R4G4B4" => some .x4r4g4b4
  | "A8" => some .a8
  | "R16F" => some .r16f
  | "R32F" => some .r32f
  | "G16R16F" => some .g16r16f
  | "G32R32F" => some .g32r32f
  | "G16R16" => some .g16r16
  | "A16B16G16R16F" => some .a16b16g16r16f
  | "A32B32G32R32F" => some .a32b32g32r32f
  | "A16B16G16R16" => some .a16b16g16r16
  | "Q16W16V16U16" => some .q16w16v16u16
  | "A2R10G10B10" => some .a2r10g10b10
  | "A2B10G10R10" => some .a2b10g10r10
  | "L8" => some .l8
  | "L16" => some .l16
  | "A8L8" => some .a8l8
  | "A4L4" => some .a4l4
  | "V8U8" => some .v8u8
  | "Q8W8V8U8" => some .q8w8v8u8
  | "V16U16" => some .v16u16
  | "L6V5U5" => some .l6v5u5
  | "X8L8V8U8" => some .x8l8v8u8
  | "CxV8U8" => some .cxv8u8
  | "DXT1" => some .dxt1
  | "DXT3" => some .dxt3
  | "DXT5" => some .dxt5
  | "ATI1" => some .ati1
  | "ATI2" => some .ati2
  | "D24S8" => some .d24s8
  | "D24X8" => some .d24x8
  | "D16" => some .d16
  | "D32" => some .d32
  | "D32F" => some .d32f
  | "INTZ" => some .intz
  | "DF16" => some .df16
  | "DF24" => some .df24
  | "D24FS8" => some .d24fs8
  | _ => none

def parseLogicalDepth? : String → Option LogicalDepthFmt
  | "D16" => some .d16
  | "D24S8" => some .d24s8
  | "D24X8" => some .d24x8
  | "DF16" => some .df16
  | "DF24" => some .df24
  | "D32" => some .d32
  | "D32F" => some .d32f
  | "INTZ" => some .intz
  | _ => none

def parseMetalDepth? : String → Option MetalDepthFmt
  | "D16U" => some .depth16Unorm
  | "D24S8" => some .depth24UnormStencil8
  | "D32F" => some .depth32Float
  | "D32FS8" => some .depth32FloatStencil8
  | _ => none

def parseD3dCompare? : Nat → Option D3dCompare
  | 1 => some .never
  | 2 => some .less
  | 3 => some .equal
  | 4 => some .lessEqual
  | 5 => some .greater
  | 6 => some .notEqual
  | 7 => some .greaterEqual
  | 8 => some .always
  | _ => none

def metalCompareId : MetalCompare → Nat
  | .never => 0
  | .less => 1
  | .equal => 2
  | .lessEqual => 3
  | .greater => 4
  | .notEqual => 5
  | .greaterEqual => 6
  | .always => 7

def parseD3dBlendOp? : Nat → Option D3dBlendOp
  | 1 => some .add
  | 2 => some .subtract
  | 3 => some .revSubtract
  | 4 => some .min
  | 5 => some .max
  | _ => none

def metalBlendOpId : MetalBlendOp → Nat
  | .add => 0
  | .subtract => 1
  | .reverseSubtract => 2
  | .min => 3
  | .max => 4

def parseD3dBlendFactor? : Nat → Option D3dBlendFactor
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

def d3dBlendFactorId : D3dBlendFactor → Nat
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

def metalBlendFactorId : MetalBlendFactor → Nat
  | .zero => 0
  | .one => 1
  | .sourceColor => 2
  | .oneMinusSourceColor => 3
  | .sourceAlpha => 4
  | .oneMinusSourceAlpha => 5
  | .destinationColor => 6
  | .oneMinusDestinationColor => 7
  | .destinationAlpha => 8
  | .oneMinusDestinationAlpha => 9
  | .sourceAlphaSaturated => 10
  | .blendColor => 11
  | .oneMinusBlendColor => 12
  | .blendAlpha => 13
  | .oneMinusBlendAlpha => 14

def parseD3dStencilOp? : Nat → Option D3dStencilOp
  | 1 => some .keep
  | 2 => some .zero
  | 3 => some .replace
  | 4 => some .incrSat
  | 5 => some .decrSat
  | 6 => some .invert
  | 7 => some .incr
  | 8 => some .decr
  | _ => none

def metalStencilOpId : MetalStencilOp → Nat
  | .keep => 0
  | .zero => 1
  | .replace => 2
  | .incrementClamp => 3
  | .decrementClamp => 4
  | .invert => 5
  | .incrementWrap => 6
  | .decrementWrap => 7

def parseD3dCull? : Nat → Option D3dCullMode
  | 1 => some .none
  | 2 => some .cw
  | 3 => some .ccw
  | _ => none

def metalCullId : MetalCullMode → Nat
  | .none => 0
  | .front => 1
  | .back => 2

def bufferLockIntentId : BufferLockIntent → Nat
  | .readOnly => 0
  | .noOverwrite => 1
  | .discard => 2
  | .syncWrite => 3

def resolvedVaryingKindId : ResolvedVaryingKind → Nat
  | .systemPosition => 0
  | .systemPointSize => 1
  | .locnFloat4 => 2
  | .locnScalarF32 => 3
  | .fallbackOne => 4
  | .fallbackZero => 5
  | .fallbackTexDefault => 6

def parseExtraSemPairs (toks : Array String) (idx : Nat) : List ExtraSem :=
  if _ : idx + 1 < toks.size then
    match toks[idx]!.toNat?, toks[idx + 1]!.toNat? with
    | some u, some i => ⟨u, i⟩ :: parseExtraSemPairs toks (idx + 2)
    | _, _ => []
  else []
termination_by toks.size - idx

def parseDefPairs (toks : Array String) (idx : Nat) : List (Nat × Int) :=
  if _ : idx + 1 < toks.size then
    match toks[idx]!.toNat?, toks[idx + 1]!.toInt? with
    | some k, some v => (k, v) :: parseDefPairs toks (idx + 2)
    | _, _ => []
  else []
termination_by toks.size - idx

def samplerAddrId : MetalSamplerAddress → Nat
  | .clampToEdge => 0
  | .mirrorClampToEdge => 1
  | .repeat => 2
  | .mirrorRepeat => 3
  | .clampToBorderColor => 5

def samplerMinMagId : MetalMinMagFilter → Nat
  | .nearest => 0
  | .linear => 1

def samplerMipId : MetalMipFilter → Nat
  | .notMipmapped => 0
  | .nearest => 1
  | .linear => 2

def samplerBorderId : MetalBorderColor → Nat
  | .transparentBlack => 0
  | .opaqueBlack => 1
  | .opaqueWhite => 2

def storageModeId : MetalStorageMode → Nat
  | .shared => 0
  | .gpuPrivate => 32

def copyOpOfNat? : Nat → Option CopyOp
  | 0 => some .updateTexture
  | 1 => some .updateSurface
  | 2 => some .stretchRect
  | 3 => some .getRenderTargetData
  | _ => none

def sbScopeId : StateBlockScope → Nat
  | .none => 0
  | .pixelOnly => 1
  | .vertexOnly => 2
  | .pixelAndVertex => 3

end Dxmt9Semantics.Oracle
