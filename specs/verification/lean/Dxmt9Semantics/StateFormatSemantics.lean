/-!
# Priority 3: State, Format, Swizzle & Color-Channel Translation Soundness (`R-VERIF-20`)

Independent D3D9 (`Sem_D3D9`) and Metal (`Sem_Metal`) semantic models proving:
- Format + shader-read swizzle RGBA channel reconstruction (`X8*`, `L8`/`L16`,
  `A8L8`, `A8`, `R16F`/`R32F`, `G16R16*`, BGRA/RGBA, BC1..5, depth formats)
- Depth & stencil aspect preservation
- CompareFunction, BlendOperation, BlendFactor (RGB & Alpha lanes),
  StencilOperation, and ColorWriteMask semantic preservation
- sRGB view & `TextureUsage::PixelFormatView` policy soundness
-/

namespace Dxmt9Semantics.StateFormat

-- ============================================================================
-- Pixel Format & Swizzle Channel Reconstruction (`R-VERIF-20.1`)
-- ============================================================================

inductive ChanVal where
  | r | g | b | a | zero | one
  deriving DecidableEq, Repr

structure RgbaSem where
  r : ChanVal
  g : ChanVal
  b : ChanVal
  a : ChanVal
  deriving DecidableEq, Repr

inductive D3dFormat where
  | a8r8g8b8 | x8r8g8b8 | a8b8g8r8 | x8b8g8r8
  | r5g6b5 | a1r5g5b5 | x1r5g5b5 | a4r4g4b4
  | a8 | r16f | r32f | g16r16f | g32r32f | g16r16
  | a16b16g16r16f | a32b32g32r32f | a16b16g16r16 | q16w16v16u16
  | a2r10g10b10 | a2b10g10r10
  | l8 | l16 | a8l8
  | v8u8 | q8w8v8u8 | v16u16
  | dxt1 | dxt3 | dxt5 | ati1 | ati2
  | d24s8 | d24x8 | d16 | d32 | d32f | intz | df16 | df24 | d24fs8
  deriving DecidableEq, Repr

inductive MetalPixelFormat where
  | bgra8Unorm | bgra8UnormSrgb
  | rgba8Unorm | rgba8UnormSrgb
  | b5g6r5Unorm | bgr5a1Unorm | abgr4Unorm
  | a8Unorm
  | r8Unorm | r8UnormSrgb | r16Unorm | r16Float | r32Float
  | rg8Unorm | rg8UnormSrgb | rg8Snorm | rg16Unorm | rg16Snorm | rg16Float | rg32Float
  | rgba8Snorm | rgba16Unorm | rgba16Snorm | rgba16Float | rgba32Float
  | rgb10a2Unorm | bgr10a2Unorm
  | bc1Rgba | bc1RgbaSrgb | bc2Rgba | bc2RgbaSrgb | bc3Rgba | bc3RgbaSrgb
  | bc4RUnorm | bc5RgUnorm
  | depth16Unorm | depth24UnormStencil8 | depth32Float | depth32FloatStencil8
  deriving DecidableEq, Repr

inductive MetalSwizzle where
  | zero | one | red | green | blue | alpha
  deriving DecidableEq, Repr

structure SwizzleChannels where
  r : MetalSwizzle
  g : MetalSwizzle
  b : MetalSwizzle
  a : MetalSwizzle
  deriving DecidableEq, Repr

def idSwizzle : SwizzleChannels :=
  { r := .red, g := .green, b := .blue, a := .alpha }

/-- Independent D3D9 shader-read logical RGBA channel semantics (`Sem_D3D9`).
    Note: D3D9 defines missing G/B/A channels on R/RG float/unorm formats as 1,
    `L8`/`L16` as `(L, L, L, 1)`, `A8L8` as `(L, L, L, A)`, `A8` as `(0, 0, 0, A)`,
    and `X8*` as `(R, G, B, 1)`. -/
def semD3d9FormatRgba : D3dFormat → RgbaSem
  | .a8r8g8b8 | .a8b8g8r8 | .a1r5g5b5 | .a4r4g4b4
  | .a16b16g16r16f | .a32b32g32r32f | .a16b16g16r16 | .q16w16v16u16
  | .a2r10g10b10 | .a2b10g10r10 | .q8w8v8u8
  | .dxt1 | .dxt3 | .dxt5 =>
    { r := .r, g := .g, b := .b, a := .a }
  | .x8r8g8b8 | .x8b8g8r8 | .x1r5g5b5 | .r5g6b5 =>
    { r := .r, g := .g, b := .b, a := .one }
  | .a8 =>
    { r := .zero, g := .zero, b := .zero, a := .a }
  | .r16f | .r32f =>
    { r := .r, g := .one, b := .one, a := .one }
  | .g16r16f | .g32r32f | .g16r16 =>
    { r := .r, g := .g, b := .one, a := .one }
  | .l8 | .l16 =>
    { r := .r, g := .r, b := .r, a := .one }
  | .a8l8 =>
    { r := .r, g := .r, b := .r, a := .g }
  | .v8u8 | .v16u16 | .ati2 =>
    { r := .r, g := .g, b := .zero, a := .one }
  | .ati1 =>
    { r := .r, g := .zero, b := .zero, a := .one }
  | .d24s8 | .d24x8 | .d16 | .d32 | .d32f | .intz | .df16 | .df24 | .d24fs8 =>
    { r := .r, g := .zero, b := .zero, a := .one }

def semD3d9HasDepth : D3dFormat → Bool
  | .d24s8 | .d24x8 | .d16 | .d32 | .d32f | .intz | .df16 | .df24 | .d24fs8 => true
  | _ => false

def semD3d9HasStencil : D3dFormat → Bool
  | .d24s8 | .d24fs8 => true
  | _ => false

/-- Independent Metal pixel-format raw shader-read channels (before swizzle).
    Metal's specification guarantees:
    - BGRA8 / RGBA8 / BGR5A1 / ABGR4 / RGB10A2 / BGR10A2 / BC1-3 read `(R, G, B, A)`
    - B5G6R5 reads `(R, G, B, 1)`
    - A8Unorm reads `(0, 0, 0, A)`
    - R* / BC4 / Depth* read `(R, 0, 0, 1)`
    - RG* / BC5 read `(R, G, 0, 1)` -/
def semMetalRawRgba : MetalPixelFormat → RgbaSem
  | .bgra8Unorm | .bgra8UnormSrgb | .rgba8Unorm | .rgba8UnormSrgb
  | .bgr5a1Unorm | .abgr4Unorm
  | .rgba8Snorm | .rgba16Unorm | .rgba16Snorm | .rgba16Float | .rgba32Float
  | .rgb10a2Unorm | .bgr10a2Unorm
  | .bc1Rgba | .bc1RgbaSrgb | .bc2Rgba | .bc2RgbaSrgb | .bc3Rgba | .bc3RgbaSrgb =>
    { r := .r, g := .g, b := .b, a := .a }
  | .b5g6r5Unorm =>
    { r := .r, g := .g, b := .b, a := .one }
  | .a8Unorm =>
    { r := .zero, g := .zero, b := .zero, a := .a }
  | .r8Unorm | .r8UnormSrgb | .r16Unorm | .r16Float | .r32Float | .bc4RUnorm
  | .depth16Unorm | .depth24UnormStencil8 | .depth32Float | .depth32FloatStencil8 =>
    { r := .r, g := .zero, b := .zero, a := .one }
  | .rg8Unorm | .rg8UnormSrgb | .rg8Snorm | .rg16Unorm | .rg16Snorm
  | .rg16Float | .rg32Float | .bc5RgUnorm =>
    { r := .r, g := .g, b := .zero, a := .one }

def applySwizzleChan (raw : RgbaSem) : MetalSwizzle → ChanVal
  | .zero => .zero
  | .one => .one
  | .red => raw.r
  | .green => raw.g
  | .blue => raw.b
  | .alpha => raw.a

def semMetalSampleRgba (fmt : MetalPixelFormat) (sw : SwizzleChannels) : RgbaSem :=
  let raw := semMetalRawRgba fmt
  { r := applySwizzleChan raw sw.r
    g := applySwizzleChan raw sw.g
    b := applySwizzleChan raw sw.b
    a := applySwizzleChan raw sw.a }

-- ============================================================================
-- Production Translation Models (`dxmt9_format_convert.cpp`)
-- ============================================================================

def toMetalPixelFormat (supportsD24S8 supportsD32FS8 : Bool) : D3dFormat → MetalPixelFormat
  | .a8r8g8b8 | .x8r8g8b8 => .bgra8Unorm
  | .a8b8g8r8 | .x8b8g8r8 => .rgba8Unorm
  | .r5g6b5 => .b5g6r5Unorm
  | .a1r5g5b5 | .x1r5g5b5 => .bgr5a1Unorm
  | .a4r4g4b4 => .abgr4Unorm
  | .a8 => .a8Unorm
  | .r16f => .r16Float
  | .r32f => .r32Float
  | .g16r16f => .rg16Float
  | .g32r32f => .rg32Float
  | .g16r16 => .rg16Unorm
  | .a16b16g16r16f => .rgba16Float
  | .a32b32g32r32f => .rgba32Float
  | .a16b16g16r16 => .rgba16Unorm
  | .q16w16v16u16 => .rgba16Snorm
  | .a2r10g10b10 => .rgb10a2Unorm
  | .a2b10g10r10 => .bgr10a2Unorm
  | .l8 => .r8Unorm
  | .l16 => .r16Unorm
  | .a8l8 => .rg8Unorm
  | .v8u8 => .rg8Snorm
  | .q8w8v8u8 => .rgba8Snorm
  | .v16u16 => .rg16Snorm
  | .dxt1 => .bc1Rgba
  | .dxt3 => .bc2Rgba
  | .dxt5 => .bc3Rgba
  | .ati1 => .bc4RUnorm
  | .ati2 => .bc5RgUnorm
  | .d24s8 =>
    if supportsD24S8 then .depth24UnormStencil8
    else if supportsD32FS8 then .depth32FloatStencil8
    else .depth32Float
  | .d24x8 =>
    if supportsD24S8 then .depth24UnormStencil8 else .depth32Float
  | .d16 | .df16 => .depth16Unorm
  | .d32 | .d32f | .intz | .df24 => .depth32Float
  | .d24fs8 => .depth32FloatStencil8

def toShaderReadSwizzle : D3dFormat → SwizzleChannels
  | .x8r8g8b8 | .x8b8g8r8 | .x1r5g5b5 => { r := .red, g := .green, b := .blue, a := .one }
  | .r16f | .r32f => { r := .red, g := .one, b := .one, a := .one }
  | .g16r16f | .g32r32f | .g16r16 => { r := .red, g := .green, b := .one, a := .one }
  | .l8 | .l16 => { r := .red, g := .red, b := .red, a := .one }
  | .a8l8 => { r := .red, g := .red, b := .red, a := .green }
  | _ => idSwizzle

def formatNeedsSwizzle (f : D3dFormat) : Bool :=
  toShaderReadSwizzle f != idSwizzle

def formatHasDepthAspect (f : D3dFormat) : Bool :=
  match f with
  | .d24s8 | .d24x8 | .d16 | .d32 | .d32f | .intz | .df16 | .df24 | .d24fs8 => true
  | _ => false

def formatHasStencilAspect (f : D3dFormat) : Bool :=
  match f with
  | .d24s8 | .d24fs8 => true
  | _ => false

/-- **R-VERIF-20.1 (1)**: Composed `(toMetalPixelFormat, toShaderReadSwizzle)`
    reconstructs exact D3D9 shader-read RGBA channels for ALL 40 formats under
    ALL depth-support device limits. -/
theorem format_swizzle_preserves_d3d9_rgba (f : D3dFormat)
    (d24 d32s8 : Bool) :
    semMetalSampleRgba (toMetalPixelFormat d24 d32s8 f) (toShaderReadSwizzle f) =
      semD3d9FormatRgba f := by
  cases f <;> cases d24 <;> cases d32s8 <;> rfl

theorem x8_formats_force_alpha_one (d24 d32s8 : Bool) :
    (semMetalSampleRgba (toMetalPixelFormat d24 d32s8 .x8r8g8b8)
                        (toShaderReadSwizzle .x8r8g8b8)).a = .one ∧
    (semMetalSampleRgba (toMetalPixelFormat d24 d32s8 .x8b8g8r8)
                        (toShaderReadSwizzle .x8b8g8r8)).a = .one := by
  cases d24 <;> cases d32s8 <;> decide

theorem x1r5g5b5_forces_alpha_one (d24 d32s8 : Bool) :
    (semMetalSampleRgba (toMetalPixelFormat d24 d32s8 .x1r5g5b5)
                        (toShaderReadSwizzle .x1r5g5b5)).a = .one := by
  cases d24 <;> cases d32s8 <;> decide

theorem format_aspects_sound (f : D3dFormat) :
    formatHasDepthAspect f = semD3d9HasDepth f ∧
    formatHasStencilAspect f = semD3d9HasStencil f := by
  cases f <;> decide

-- ============================================================================
-- Compare, BlendOp, BlendFactor, StencilOp, ColorWriteMask (`R-VERIF-20.2`)
-- ============================================================================

inductive D3dCompare where
  | never | less | equal | lessEqual | greater | notEqual | greaterEqual | always
  deriving DecidableEq, Repr

inductive MetalCompare where
  | never | less | equal | lessEqual | greater | notEqual | greaterEqual | always
  deriving DecidableEq, Repr

def evalD3d9Compare (c : D3dCompare) (a b : Int) : Bool :=
  match c with
  | .never => false
  | .less => a < b
  | .equal => a == b
  | .lessEqual => a ≤ b
  | .greater => a > b
  | .notEqual => a != b
  | .greaterEqual => a ≥ b
  | .always => true

def evalMetalCompare (c : MetalCompare) (a b : Int) : Bool :=
  match c with
  | .never => false
  | .less => a < b
  | .equal => a == b
  | .lessEqual => a ≤ b
  | .greater => a > b
  | .notEqual => a != b
  | .greaterEqual => a ≥ b
  | .always => true

def toMetalCompare : D3dCompare → MetalCompare
  | .never => .never
  | .less => .less
  | .equal => .equal
  | .lessEqual => .lessEqual
  | .greater => .greater
  | .notEqual => .notEqual
  | .greaterEqual => .greaterEqual
  | .always => .always

theorem compare_function_preserves_d3d9 (c : D3dCompare) (a b : Int) :
    evalMetalCompare (toMetalCompare c) a b = evalD3d9Compare c a b := by
  cases c <;> rfl

inductive D3dBlendOp where
  | add | subtract | revSubtract | min | max
  deriving DecidableEq, Repr

inductive MetalBlendOp where
  | add | subtract | reverseSubtract | min | max
  deriving DecidableEq, Repr

def evalD3d9BlendOp (op : D3dBlendOp) (s d : Int) : Int :=
  match op with
  | .add => s + d
  | .subtract => s - d
  | .revSubtract => d - s
  | .min => min s d
  | .max => max s d

def evalMetalBlendOp (op : MetalBlendOp) (s d : Int) : Int :=
  match op with
  | .add => s + d
  | .subtract => s - d
  | .reverseSubtract => d - s
  | .min => min s d
  | .max => max s d

def toMetalBlendOp : D3dBlendOp → MetalBlendOp
  | .add => .add
  | .subtract => .subtract
  | .revSubtract => .reverseSubtract
  | .min => .min
  | .max => .max

theorem blend_operation_preserves_d3d9 (op : D3dBlendOp) (s d : Int) :
    evalMetalBlendOp (toMetalBlendOp op) s d = evalD3d9BlendOp op s d := by
  cases op <;> rfl

inductive D3dBlendFactor where
  | zero | one | srcColor | invSrcColor | srcAlpha | invSrcAlpha
  | destAlpha | invDestAlpha | destColor | invDestColor
  | srcAlphaSat | bothSrcAlpha | bothInvSrcAlpha | blendFactor | invBlendFactor
  deriving DecidableEq, Repr

inductive MetalBlendFactor where
  | zero | one | sourceColor | oneMinusSourceColor | sourceAlpha | oneMinusSourceAlpha
  | destinationColor | oneMinusDestinationColor | destinationAlpha | oneMinusDestinationAlpha
  | sourceAlphaSaturated | blendColor | oneMinusBlendColor | blendAlpha | oneMinusBlendAlpha
  deriving DecidableEq, Repr

/-- Normalized [0, 255] integer blend factor evaluation capturing RGB vs Alpha
    lane semantics (`SrcAlphaSat` = `(min(sa, 255-da), 255)` and `BlendFactor`
    RGB vs Alpha). -/
structure BlendInputs where
  sr : Int
  sa : Int
  dr : Int
  da : Int
  br : Int
  ba : Int

def evalD3d9BlendFactor (f : D3dBlendFactor) (alphaLane : Bool) (inp : BlendInputs) : Int :=
  match f with
  | .zero => 0
  | .one => 255
  | .srcColor => if alphaLane then inp.sa else inp.sr
  | .invSrcColor => 255 - (if alphaLane then inp.sa else inp.sr)
  | .srcAlpha | .bothSrcAlpha => inp.sa
  | .invSrcAlpha | .bothInvSrcAlpha => 255 - inp.sa
  | .destAlpha => inp.da
  | .invDestAlpha => 255 - inp.da
  | .destColor => if alphaLane then inp.da else inp.dr
  | .invDestColor => 255 - (if alphaLane then inp.da else inp.dr)
  | .srcAlphaSat => if alphaLane then 255 else min inp.sa (255 - inp.da)
  | .blendFactor => if alphaLane then inp.ba else inp.br
  | .invBlendFactor => 255 - (if alphaLane then inp.ba else inp.br)

def evalMetalBlendFactor (f : MetalBlendFactor) (alphaLane : Bool) (inp : BlendInputs) : Int :=
  match f with
  | .zero => 0
  | .one => 255
  | .sourceColor => if alphaLane then inp.sa else inp.sr
  | .oneMinusSourceColor => 255 - (if alphaLane then inp.sa else inp.sr)
  | .sourceAlpha => inp.sa
  | .oneMinusSourceAlpha => 255 - inp.sa
  | .destinationColor => if alphaLane then inp.da else inp.dr
  | .oneMinusDestinationColor => 255 - (if alphaLane then inp.da else inp.dr)
  | .destinationAlpha => inp.da
  | .oneMinusDestinationAlpha => 255 - inp.da
  | .sourceAlphaSaturated => min inp.sa (255 - inp.da)
  | .blendColor => inp.br
  | .oneMinusBlendColor => 255 - inp.br
  | .blendAlpha => inp.ba
  | .oneMinusBlendAlpha => 255 - inp.ba

/-- Production `dxmt9::convert::toBlendFactor(value, alphaLane)`. -/
def toMetalBlendFactor (f : D3dBlendFactor) (alphaLane : Bool) : MetalBlendFactor :=
  match f with
  | .zero => .zero
  | .one => .one
  | .srcColor => .sourceColor
  | .invSrcColor => .oneMinusSourceColor
  | .srcAlpha | .bothSrcAlpha => .sourceAlpha
  | .invSrcAlpha | .bothInvSrcAlpha => .oneMinusSourceAlpha
  | .destAlpha => .destinationAlpha
  | .invDestAlpha => .oneMinusDestinationAlpha
  | .destColor => .destinationColor
  | .invDestColor => .oneMinusDestinationColor
  | .srcAlphaSat => if alphaLane then .one else .sourceAlphaSaturated
  | .blendFactor => if alphaLane then .blendAlpha else .blendColor
  | .invBlendFactor => if alphaLane then .oneMinusBlendAlpha else .oneMinusBlendColor

theorem blend_factor_lane_sound (f : D3dBlendFactor) (alphaLane : Bool)
    (inp : BlendInputs) :
    evalMetalBlendFactor (toMetalBlendFactor f alphaLane) alphaLane inp =
      evalD3d9BlendFactor f alphaLane inp := by
  cases f <;> cases alphaLane <;> rfl

/-- Independent D3D9 legacy pair rule (`D3DBLEND_BOTHSRCALPHA` forces
    `dst = InvSrcAlpha`; `D3DBLEND_BOTHINVSRCALPHA` forces `dst = SrcAlpha`). -/
def semD3d9BlendPair (src dst : D3dBlendFactor) (alphaLane : Bool)
    (inp : BlendInputs) : Int × Int :=
  match src with
  | .bothSrcAlpha =>
    (evalD3d9BlendFactor .srcAlpha alphaLane inp,
     evalD3d9BlendFactor .invSrcAlpha alphaLane inp)
  | .bothInvSrcAlpha =>
    (evalD3d9BlendFactor .invSrcAlpha alphaLane inp,
     evalD3d9BlendFactor .srcAlpha alphaLane inp)
  | _ =>
    (evalD3d9BlendFactor src alphaLane inp,
     evalD3d9BlendFactor dst alphaLane inp)

/-- Production `dxmt9::convert::resolveLegacyBothBlendPair`. -/
def resolveLegacyBothBlendPair (src dst : D3dBlendFactor) :
    D3dBlendFactor × D3dBlendFactor :=
  match src with
  | .bothSrcAlpha => (.srcAlpha, .invSrcAlpha)
  | .bothInvSrcAlpha => (.invSrcAlpha, .srcAlpha)
  | _ => (src, dst)

theorem legacy_both_blend_pair_preserves_d3d9 (src dst : D3dBlendFactor)
    (alphaLane : Bool) (inp : BlendInputs) :
    let (s', d') := resolveLegacyBothBlendPair src dst
    (evalMetalBlendFactor (toMetalBlendFactor s' alphaLane) alphaLane inp,
     evalMetalBlendFactor (toMetalBlendFactor d' alphaLane) alphaLane inp) =
      semD3d9BlendPair src dst alphaLane inp := by
  cases src <;> cases dst <;> cases alphaLane <;> rfl

inductive D3dStencilOp where
  | keep | zero | replace | incrSat | decrSat | invert | incr | decr
  deriving DecidableEq, Repr

inductive MetalStencilOp where
  | keep | zero | replace | incrementClamp | decrementClamp | invert
  | incrementWrap | decrementWrap
  deriving DecidableEq, Repr

def evalD3d9StencilOp (op : D3dStencilOp) (cur ref : Nat) : Nat :=
  match op with
  | .keep => cur
  | .zero => 0
  | .replace => ref % 256
  | .incrSat => min 255 (cur + 1)
  | .decrSat => if cur > 0 then cur - 1 else 0
  | .invert => 255 - (cur % 256)
  | .incr => (cur + 1) % 256
  | .decr => (cur + 255) % 256

def evalMetalStencilOp (op : MetalStencilOp) (cur ref : Nat) : Nat :=
  match op with
  | .keep => cur
  | .zero => 0
  | .replace => ref % 256
  | .incrementClamp => min 255 (cur + 1)
  | .decrementClamp => if cur > 0 then cur - 1 else 0
  | .invert => 255 - (cur % 256)
  | .incrementWrap => (cur + 1) % 256
  | .decrementWrap => (cur + 255) % 256

def toMetalStencilOp : D3dStencilOp → MetalStencilOp
  | .keep => .keep
  | .zero => .zero
  | .replace => .replace
  | .incrSat => .incrementClamp
  | .decrSat => .decrementClamp
  | .invert => .invert
  | .incr => .incrementWrap
  | .decr => .decrementWrap

theorem stencil_operation_preserves_d3d9 (op : D3dStencilOp) (cur ref : Nat) :
    evalMetalStencilOp (toMetalStencilOp op) cur ref = evalD3d9StencilOp op cur ref := by
  cases op <;> rfl

-- ColorWriteMask: D3D9 (R=1, G=2, B=4, A=8) <-> Metal (R=8, G=4, B=2, A=1)
inductive ColorChan where
  | r | g | b | a
  deriving DecidableEq, Repr

def semD3d9WriteMaskEnabled (d3dMask : Nat) (ch : ColorChan) : Bool :=
  match ch with
  | .r => (d3dMask &&& 1) != 0
  | .g => (d3dMask &&& 2) != 0
  | .b => (d3dMask &&& 4) != 0
  | .a => (d3dMask &&& 8) != 0

def semMetalWriteMaskEnabled (mtlMask : Nat) (ch : ColorChan) : Bool :=
  match ch with
  | .r => (mtlMask &&& 8) != 0
  | .g => (mtlMask &&& 4) != 0
  | .b => (mtlMask &&& 2) != 0
  | .a => (mtlMask &&& 1) != 0

def toMetalColorWriteMask (d3dMask : Nat) : Nat :=
  (if (d3dMask &&& 1) != 0 then 8 else 0) |||
  (if (d3dMask &&& 2) != 0 then 4 else 0) |||
  (if (d3dMask &&& 4) != 0 then 2 else 0) |||
  (if (d3dMask &&& 8) != 0 then 1 else 0)

theorem color_write_mask_preserves_channels (m : Fin 16) (ch : ColorChan) :
    semMetalWriteMaskEnabled (toMetalColorWriteMask m.val) ch =
      semD3d9WriteMaskEnabled m.val ch := by
  cases ch <;> (revert m; decide)

-- ============================================================================
-- sRGB View & Format Policy View-Usage Soundness (`R-VERIF-20.3`)
-- ============================================================================

def toSrgbPixelFormat : MetalPixelFormat → MetalPixelFormat
  | .r8Unorm => .r8UnormSrgb
  | .rg8Unorm => .rg8UnormSrgb
  | .rgba8Unorm => .rgba8UnormSrgb
  | .bgra8Unorm => .bgra8UnormSrgb
  | .bc1Rgba => .bc1RgbaSrgb
  | .bc2Rgba => .bc2RgbaSrgb
  | .bc3Rgba => .bc3RgbaSrgb
  | other => other

def isSrgbCapableBase : MetalPixelFormat → Bool
  | .r8Unorm | .rg8Unorm | .rgba8Unorm | .bgra8Unorm
  | .bc1Rgba | .bc2Rgba | .bc3Rgba => true
  | _ => false

theorem srgb_format_mapping_sound (fmt : MetalPixelFormat) :
    (toSrgbPixelFormat fmt != fmt) = isSrgbCapableBase fmt ∧
    toSrgbPixelFormat (toSrgbPixelFormat fmt) = toSrgbPixelFormat fmt := by
  cases fmt <;> decide

def suppressibleFloatRt (f : D3dFormat) : Bool :=
  match f with
  | .r32f | .r16f | .g16r16f | .g32r32f => true
  | _ => false

def suppressibleX8Rt (f : D3dFormat) : Bool :=
  match f with
  | .x8r8g8b8 | .x8b8g8r8 => true
  | _ => false

def suppressesViews (f : D3dFormat) (isRt suppressFloatRt suppressX8Rt : Bool) : Bool :=
  isRt && ((suppressFloatRt && suppressibleFloatRt f) || (suppressX8Rt && suppressibleX8Rt f))

def policyHasPixelFormatView (f : D3dFormat) (d24 d32s8 isRt suppressFloatRt suppressX8Rt : Bool) : Bool :=
  let pf := toMetalPixelFormat d24 d32s8 f
  let srgb := toSrgbPixelFormat pf
  let suppressed := suppressesViews f isRt suppressFloatRt suppressX8Rt
  let needsSwiz := formatNeedsSwizzle f && !suppressed
  let supportsSrgb := (srgb != pf) && !suppressed
  needsSwiz || supportsSrgb

theorem format_policy_view_usage_sound (f : D3dFormat)
    (d24 d32s8 isRt suppressFloatRt suppressX8Rt : Bool)
    (hNotSuppressed : suppressesViews f isRt suppressFloatRt suppressX8Rt = false) :
    (formatNeedsSwizzle f = true ∨ isSrgbCapableBase (toMetalPixelFormat d24 d32s8 f) = true) →
    policyHasPixelFormatView f d24 d32s8 isRt suppressFloatRt suppressX8Rt = true := by
  intro h
  dsimp only [policyHasPixelFormatView]
  rw [hNotSuppressed]
  have hsrgb := (srgb_format_mapping_sound (toMetalPixelFormat d24 d32s8 f)).1
  rw [hsrgb]
  cases h with
  | inl hsw => simp [hsw]
  | inr hsr => simp [hsr]

end Dxmt9Semantics.StateFormat
