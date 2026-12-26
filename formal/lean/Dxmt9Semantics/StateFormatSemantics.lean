import Dxmt9Semantics.ApiConstants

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
  | r5g6b5 | a1r5g5b5 | x1r5g5b5 | a4r4g4b4 | x4r4g4b4
  | a8 | r16f | r32f | g16r16f | g32r32f | g16r16
  | a16b16g16r16f | a32b32g32r32f | a16b16g16r16 | q16w16v16u16
  | a2r10g10b10 | a2b10g10r10
  | l8 | l16 | a8l8 | a4l4
  | v8u8 | q8w8v8u8 | v16u16 | l6v5u5 | x8l8v8u8 | cxv8u8
  | dxt1 | dxt3 | dxt5 | ati1 | ati2
  | d24s8 | d24x8 | d16 | d32 | d32f | intz | df16 | df24 | d24fs8
  deriving DecidableEq, Repr

inductive MetalPixelFormat where
  | bgra8Unorm | bgra8UnormSrgb
  | bgrx8Unorm | bgrx8UnormSrgb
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
  | .x8r8g8b8 | .x8b8g8r8 | .x1r5g5b5 | .x4r4g4b4 | .r5g6b5
  | .l6v5u5 | .x8l8v8u8 | .cxv8u8 =>
    { r := .r, g := .g, b := .b, a := .one }
  | .a8 =>
    { r := .zero, g := .zero, b := .zero, a := .a }
  | .r16f | .r32f =>
    { r := .r, g := .one, b := .one, a := .one }
  | .g16r16f | .g32r32f | .g16r16 =>
    { r := .r, g := .g, b := .one, a := .one }
  | .l8 | .l16 =>
    { r := .r, g := .r, b := .r, a := .one }
  | .a8l8 | .a4l4 =>
    { r := .r, g := .r, b := .r, a := .g }
  | .v8u8 | .v16u16 =>
    { r := .r, g := .g, b := .zero, a := .one }
  | .ati2 =>
    -- D3D9 3Dc / ATI2N stores Y (green) in BC5 block 0 and X (red) in block 1;
    -- D3D9 hardware returns (G, R, 1, 1) when sampling ATI2.
    { r := .g, g := .r, b := .one, a := .one }
  | .ati1 =>
    { r := .r, g := .zero, b := .zero, a := .one }
  | .d24s8 | .d24x8 | .d16 | .d32 | .d32f | .intz | .df16 | .df24 | .d24fs8 =>
    { r := .r, g := .zero, b := .zero, a := .one }

def semD3d9HasDepth : D3dFormat → Bool
  | .d24s8 | .d24x8 | .d16 | .d32 | .d32f | .intz | .df16 | .df24 | .d24fs8 => true
  | _ => false

def semD3d9HasStencil : D3dFormat → Bool
  | .d24s8 | .d24fs8 | .intz => true
  | _ => false

/-- Independent Metal pixel-format raw shader-read channels (before swizzle).
    Metal's specification guarantees:
    - BGRA8 / RGBA8 / BGR5A1 / RGB10A2 / BGR10A2 / BC1-3 read `(R, G, B, A)`
      (for `BGR5A1Unorm`, Metal LSB→MSB is `[4:0]=B, [9:5]=G, [14:10]=R, [15]=A`,
      matching D3D9 `A1R5G5B5`/`X1R5G5B5` bit-for-bit)
    - `ABGR4Unorm` is LSB→MSB `[3:0]=A, [7:4]=B, [11:8]=G, [15:12]=R`; when D3D9
      `A4R4G4B4` (`[15:12]=A, [11:8]=R, [7:4]=G, [3:0]=B`) raw bytes are uploaded
      without CPU conversion, Metal reads `(r := A, g := R, b := G, a := B)` —
      requiring a `(G, B, A, R)` swizzle view to reconstruct D3D9 `(R, G, B, A)`.
    - B5G6R5 reads `(R, G, B, 1)` (exact bit-for-bit match with D3D9 `R5G6B5`)
    - A8Unorm reads `(0, 0, 0, A)`
    - R* / BC4 / Depth* read `(R, 0, 0, 1)`
    - RG* / BC5 read `(R, G, 0, 1)` -/
def semMetalRawRgba : MetalPixelFormat → RgbaSem
  | .bgra8Unorm | .bgra8UnormSrgb | .rgba8Unorm | .rgba8UnormSrgb
  | .bgr5a1Unorm
  | .rgba8Snorm | .rgba16Unorm | .rgba16Snorm | .rgba16Float | .rgba32Float
  | .rgb10a2Unorm | .bgr10a2Unorm
  | .bc1Rgba | .bc1RgbaSrgb | .bc2Rgba | .bc2RgbaSrgb | .bc3Rgba | .bc3RgbaSrgb =>
    { r := .r, g := .g, b := .b, a := .a }
  | .abgr4Unorm =>
    { r := .a, g := .r, b := .g, a := .b }
  | .b5g6r5Unorm | .bgrx8Unorm | .bgrx8UnormSrgb =>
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
  | .a4r4g4b4 | .x4r4g4b4 => .abgr4Unorm
  | .a8 => .a8Unorm
  | .r16f => .r16Float
  | .r32f => .r32Float
  | .g16r16f => .rg16Float
  | .g32r32f => .rg32Float
  | .g16r16 => .rg16Unorm
  | .a16b16g16r16f | .l6v5u5 | .x8l8v8u8 | .cxv8u8 => .rgba16Float
  | .a32b32g32r32f => .rgba32Float
  | .a16b16g16r16 => .rgba16Unorm
  | .q16w16v16u16 => .rgba16Snorm
  -- D3D9 MSB->LSB bit packing:
  --   A2R10G10B10 = [31:30]=A [29:20]=R [19:10]=G [9:0]=B -> Metal BGR10A2Unorm (B in LSB)
  --   A2B10G10R10 = [31:30]=A [29:20]=B [19:10]=G [9:0]=R -> Metal RGB10A2Unorm (R in LSB)
  | .a2r10g10b10 => .bgr10a2Unorm
  | .a2b10g10r10 => .rgb10a2Unorm
  | .l8 => .r8Unorm
  | .l16 => .r16Unorm
  | .a8l8 | .a4l4 => .rg8Unorm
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
  | .d32 | .d32f | .df24 => .depth32Float
  | .d24fs8 | .intz => .depth32FloatStencil8

def toShaderReadSwizzle : D3dFormat → SwizzleChannels
  | .x8r8g8b8 | .x8b8g8r8 | .x1r5g5b5 | .l6v5u5 | .x8l8v8u8 | .cxv8u8 =>
    { r := .red, g := .green, b := .blue, a := .one }
  | .a4r4g4b4 => { r := .green, g := .blue, b := .alpha, a := .red }
  | .x4r4g4b4 => { r := .green, g := .blue, b := .alpha, a := .one }
  | .r16f | .r32f => { r := .red, g := .one, b := .one, a := .one }
  | .g16r16f | .g32r32f | .g16r16 => { r := .red, g := .green, b := .one, a := .one }
  | .l8 | .l16 => { r := .red, g := .red, b := .red, a := .one }
  | .a8l8 | .a4l4 => { r := .red, g := .red, b := .red, a := .green }
  | .ati2 => { r := .green, g := .red, b := .one, a := .one }
  | _ => idSwizzle

def formatNeedsSwizzle (f : D3dFormat) : Bool :=
  toShaderReadSwizzle f != idSwizzle

def formatHasDepthAspect (f : D3dFormat) : Bool :=
  match f with
  | .d24s8 | .d24x8 | .d16 | .d32 | .d32f | .intz | .df16 | .df24 | .d24fs8 => true
  | _ => false

def formatHasStencilAspect (f : D3dFormat) : Bool :=
  match f with
  | .d24s8 | .d24fs8 | .intz => true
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

theorem ati2_3dc_swizzle_sound (d24 d32s8 : Bool) :
    semMetalSampleRgba (toMetalPixelFormat d24 d32s8 .ati2)
                       (toShaderReadSwizzle .ati2) =
      { r := .g, g := .r, b := .one, a := .one } := by
  cases d24 <;> cases d32s8 <;> decide

/-- **R-VERIF-20.1 (`A4R4G4B4` 16-bit nibble swizzle)**: D3D9 `A4R4G4B4` raw
    bytes (`[15:12]=A, [11:8]=R, [7:4]=G, [3:0]=B`) uploaded into Metal
    `ABGR4Unorm` (`[15:12]=R, [11:8]=G, [7:4]=B, [3:0]=A`) reconstruct exact
    `(R, G, B, A)` through `(G, B, A, R)` swizzle, whereas the pre-fix identity
    swizzle rotated every channel by 1 nibble to `(A, R, G, B)`. -/
theorem a4r4g4b4_abgr4_swizzle_sound (d24 d32s8 : Bool) :
    semMetalSampleRgba (toMetalPixelFormat d24 d32s8 .a4r4g4b4)
                       (toShaderReadSwizzle .a4r4g4b4) =
      { r := .r, g := .g, b := .b, a := .a } := by
  cases d24 <;> cases d32s8 <;> decide

theorem buggy_a4r4g4b4_identity_swizzle_rotates_channels_refuted (d24 d32s8 : Bool) :
    semMetalSampleRgba (toMetalPixelFormat d24 d32s8 .a4r4g4b4) idSwizzle =
      { r := .a, g := .r, b := .g, a := .b } ∧
    semMetalSampleRgba (toMetalPixelFormat d24 d32s8 .a4r4g4b4) idSwizzle ≠
      semD3d9FormatRgba .a4r4g4b4 := by
  cases d24 <;> cases d32s8 <;> decide

/-- Independent 16-bit packed RGB/RGBA bit-order model: verifies that `R5G6B5`,
    `A1R5G5B5`, `X1R5G5B5`, and `A4R4G4B4` map onto exact Metal 16-bit bit
    widths and (post-swizzle) exact channel positions. -/
inductive Packed16BitOrder where
  | b5g6r5_bLsb
  | bgr5a1_bLsb
  | bgra4_viaAbgr4Swizzle
  | x4r4g4b4_viaAbgr4Swizzle
  deriving DecidableEq, Repr

def semD3d9Packed16BitOrder : D3dFormat → Option Packed16BitOrder
  | .r5g6b5 => some .b5g6r5_bLsb
  | .a1r5g5b5 | .x1r5g5b5 => some .bgr5a1_bLsb
  | .a4r4g4b4 => some .bgra4_viaAbgr4Swizzle
  | .x4r4g4b4 => some .x4r4g4b4_viaAbgr4Swizzle
  | _ => none

def semMetalPacked16BitOrder (pf : MetalPixelFormat) (sw : SwizzleChannels) :
    Option Packed16BitOrder :=
  match pf with
  | .b5g6r5Unorm => some .b5g6r5_bLsb
  | .bgr5a1Unorm => some .bgr5a1_bLsb
  | .abgr4Unorm =>
    if sw == { r := .green, g := .blue, b := .alpha, a := .red } then
      some .bgra4_viaAbgr4Swizzle
    else if sw == { r := .green, g := .blue, b := .alpha, a := .one } then
      some .x4r4g4b4_viaAbgr4Swizzle
    else
      none
  | _ => none

theorem packed_16bit_layout_preserves_d3d9 (f : D3dFormat) (d24 d32s8 : Bool) :
    semMetalPacked16BitOrder (toMetalPixelFormat d24 d32s8 f) (toShaderReadSwizzle f) =
      semD3d9Packed16BitOrder f := by
  cases f <;> cases d24 <;> cases d32s8 <;> rfl

/-- Independent 32-bit packed 2:10:10:10 bit-order model: distinguishes
    whether bits `[9:0]` carry red (`rgb10a2_rLsb`) or blue (`bgr10a2_bLsb`). -/
inductive Packed10BitOrder where
  | rgb10a2_rLsb
  | bgr10a2_bLsb
  deriving DecidableEq, Repr

def semD3d9Packed10BitOrder : D3dFormat → Option Packed10BitOrder
  | .a2b10g10r10 => some .rgb10a2_rLsb
  | .a2r10g10b10 => some .bgr10a2_bLsb
  | _ => none

def semMetalPacked10BitOrder : MetalPixelFormat → Option Packed10BitOrder
  | .rgb10a2Unorm => some .rgb10a2_rLsb
  | .bgr10a2Unorm => some .bgr10a2_bLsb
  | _ => none

/-- **R-VERIF-20.1 (packed 10-bit order)**: `toMetalPixelFormat` preserves
    exact 32-bit LSB-to-MSB channel bit placement for both `D3DFMT_A2B10G10R10`
    (`RGB10A2Unorm`) and `D3DFMT_A2R10G10B10` (`BGR10A2Unorm`). -/
theorem packed_10bit_layout_preserves_d3d9 (f : D3dFormat) (d24 d32s8 : Bool) :
    semMetalPacked10BitOrder (toMetalPixelFormat d24 d32s8 f) =
      semD3d9Packed10BitOrder f := by
  cases f <;> cases d24 <;> cases d32s8 <;> rfl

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
  | .bgrx8Unorm => .bgrx8UnormSrgb
  | .bc1Rgba => .bc1RgbaSrgb
  | .bc2Rgba => .bc2RgbaSrgb
  | .bc3Rgba => .bc3RgbaSrgb
  | other => other

def isSrgbCapableBase : MetalPixelFormat → Bool
  | .r8Unorm | .rg8Unorm | .rgba8Unorm | .bgra8Unorm | .bgrx8Unorm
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

-- W1.2: Unified texture view + shader-read one-fill suppression policy (closes hNotSuppressed gap).
inductive SuppressedSwizzleKind where
  | none
  | x8AlphaOne
  | floatR1
  | floatRG1
  deriving DecidableEq, Repr

structure TextureViewPolicyResult where
  needsShaderReadView : Bool
  supportsSrgbView : Bool
  suppressedSwizzle : SuppressedSwizzleKind
  deriving DecidableEq, Repr

def suppressedSwizzleKind (f : D3dFormat) (isRt suppressFloatRt suppressX8Rt : Bool) :
    SuppressedSwizzleKind :=
  if !suppressesViews f isRt suppressFloatRt suppressX8Rt then .none
  else match f with
    | .x8r8g8b8 | .x8b8g8r8 => .x8AlphaOne
    | .r16f | .r32f => .floatR1
    | .g16r16f | .g32r32f => .floatRG1
    | _ => .none

def resolveTextureViewPolicy (f : D3dFormat) (d24 d32s8 isRt suppressFloatRt suppressX8Rt : Bool) :
    TextureViewPolicyResult :=
  let pf := toMetalPixelFormat d24 d32s8 f
  let srgb := toSrgbPixelFormat pf
  let suppressed := suppressesViews f isRt suppressFloatRt suppressX8Rt
  { needsShaderReadView := formatNeedsSwizzle f && !suppressed
  , supportsSrgbView := (srgb != pf) && !suppressed
  , suppressedSwizzle := suppressedSwizzleKind f isRt suppressFloatRt suppressX8Rt }

theorem texture_view_policy_swizzle_complete (f : D3dFormat)
    (d24 d32s8 isRt suppressFloatRt suppressX8Rt : Bool)
    (hSwiz : formatNeedsSwizzle f = true) :
    let p := resolveTextureViewPolicy f d24 d32s8 isRt suppressFloatRt suppressX8Rt
    p.needsShaderReadView = true ∨ p.suppressedSwizzle ≠ .none := by
  cases f <;> cases isRt <;> cases suppressFloatRt <;> cases suppressX8Rt <;>
    simp [resolveTextureViewPolicy, suppressedSwizzleKind, suppressesViews,
          suppressibleFloatRt, suppressibleX8Rt, formatNeedsSwizzle,
          toShaderReadSwizzle, idSwizzle] at hSwiz ⊢

-- Ordinal wrapper for CppExtract: matches `core::Format` -> `D3dFormat` subset
-- (X8R8G8B8=22, X8B8G8R8=33, R16F=111, G16R16F=112, R32F=114, G32R32F=115).
def resolveSuppressedSwizzleKindOrd (rawFmt : Nat) (isRt suppressFloatRt suppressX8Rt : Bool) :
    SuppressedSwizzleKind :=
  if !isRt then .none
  else if suppressX8Rt && (rawFmt == 22 || rawFmt == 33) then .x8AlphaOne
  else if suppressFloatRt && (rawFmt == 111 || rawFmt == 114) then .floatR1
  else if suppressFloatRt && (rawFmt == 112 || rawFmt == 115) then .floatRG1
  else .none

def resolveTextureViewPolicyFromFlags (needsSwizzle hasSrgb isRt suppressFloatRt suppressX8Rt : Bool)
    (rawFmt : Nat) : TextureViewPolicyResult :=
  let sup := resolveSuppressedSwizzleKindOrd rawFmt isRt suppressFloatRt suppressX8Rt
  let suppressed := sup != .none
  { needsShaderReadView := needsSwizzle && !suppressed
  , supportsSrgbView := hasSrgb && !suppressed
  , suppressedSwizzle := sup }

theorem resolveSuppressedSwizzleKindOrd_agrees (f : D3dFormat) (raw : Nat)
    (hRaw : raw = match f with
      | .x8r8g8b8 => 22 | .x8b8g8r8 => 33
      | .r16f => 111 | .g16r16f => 112 | .r32f => 114 | .g32r32f => 115
      | _ => 0)
    (isRt suppressFloatRt suppressX8Rt : Bool) :
    resolveSuppressedSwizzleKindOrd raw isRt suppressFloatRt suppressX8Rt =
      suppressedSwizzleKind f isRt suppressFloatRt suppressX8Rt := by
  subst hRaw
  cases f <;> cases isRt <;> cases suppressFloatRt <;> cases suppressX8Rt <;> decide

-- ============================================================================
-- D3D9 Buffer Lock-Flag Bitmask Precedence & PE/Unix/Core Agreement (`R-VERIF-20.4`)
-- ============================================================================

def d3dLockReadOnly : Nat := Dxmt9Semantics.ApiConstants.kD3DLOCK_READONLY
def d3dLockNoOverwrite : Nat := Dxmt9Semantics.ApiConstants.kD3DLOCK_NOOVERWRITE
def d3dLockDiscard : Nat := Dxmt9Semantics.ApiConstants.kD3DLOCK_DISCARD
def d3dLockDoNotWait : Nat := Dxmt9Semantics.ApiConstants.kD3DLOCK_DONOTWAIT

def coreUsageDiscard : Nat := Dxmt9Semantics.ApiConstants.kCoreUsageDiscard
def coreUsageNoOverwrite : Nat := Dxmt9Semantics.ApiConstants.kCoreUsageNoOverwrite
def coreUsageReadOnly : Nat := Dxmt9Semantics.ApiConstants.kCoreUsageReadOnly

/-- Maps a 4-bit subset index over `{READONLY, NOOVERWRITE, DISCARD, DONOTWAIT}`
    directly to the raw D3D9 `DWORD` lock-flag bitmask (`Sem_D3D9` entry point). -/
def lockBitsMask (m : Fin 16) : Nat :=
  (if (m.val &&& 1) != 0 then d3dLockReadOnly else 0) |||
  (if (m.val &&& 2) != 0 then d3dLockNoOverwrite else 0) |||
  (if (m.val &&& 4) != 0 then d3dLockDiscard else 0) |||
  (if (m.val &&& 8) != 0 then d3dLockDoNotWait else 0)

inductive BufferLockIntent where
  | readOnly
  | noOverwrite
  | discard
  | syncWrite
  deriving DecidableEq, Repr

structure BufferLockEffect where
  intent : BufferLockIntent
  requiresHazardSeal : Bool
  mayResetOffsetAndRotate : Bool
  deriving DecidableEq, Repr

/-- Independent D3D9 driver/conformance lock-flag semantics (`Sem_D3D9`,
    Wine `visual.c:25020`, DXVK `d3d9_device.cpp`):
    `D3DLOCK_READONLY` > `D3DLOCK_NOOVERWRITE` > `D3DLOCK_DISCARD` > `SyncWrite`.
    In particular, `D3DLOCK_DISCARD | D3DLOCK_NOOVERWRITE` (0x3000) has
    `noOverwrite` semantics and MUST NOT reset the lock offset to 0 or rotate
    the rename ring away from previously sub-allocated ranges. -/
def semD3d9BufferLockEffect (rawFlags : Nat) (isDynamic : Bool) : BufferLockEffect :=
  let hasRo := (rawFlags &&& d3dLockReadOnly) != 0
  let hasNo := (rawFlags &&& d3dLockNoOverwrite) != 0
  let hasDis := (rawFlags &&& d3dLockDiscard) != 0
  if hasRo then
    { intent := .readOnly, requiresHazardSeal := false, mayResetOffsetAndRotate := false }
  else if hasNo then
    { intent := .noOverwrite, requiresHazardSeal := false, mayResetOffsetAndRotate := false }
  else if hasDis then
    { intent := .discard, requiresHazardSeal := true, mayResetOffsetAndRotate := isDynamic }
  else
    { intent := .syncWrite, requiresHazardSeal := true, mayResetOffsetAndRotate := false }

/-- Production `dxmt9::d3d9::normalizeD3d9LockFlags` (`src/d3d9/wire/d3d9_lock_flags.hpp`). -/
def normalizeD3d9LockFlags (rawFlags : Nat) : Nat :=
  if (rawFlags &&& (d3dLockNoOverwrite ||| d3dLockReadOnly)) != 0 then
    rawFlags &&& (0xFFFFFFFF ^^^ d3dLockDiscard)
  else
    rawFlags

/-- Production `dxmt9::d3d9::classifyD3d9BufferLock`. -/
def classifyD3d9BufferLock (rawFlags : Nat) : BufferLockIntent :=
  let flags := normalizeD3d9LockFlags rawFlags
  if (flags &&& d3dLockReadOnly) != 0 then .readOnly
  else if (flags &&& d3dLockNoOverwrite) != 0 then .noOverwrite
  else if (flags &&& d3dLockDiscard) != 0 then .discard
  else .syncWrite

/-- Production `dxmt9::d3d9::d3d9BufferLockRequiresHazardFlush`. -/
def d3d9BufferLockRequiresHazardFlush (rawFlags : Nat) : Bool :=
  match classifyD3d9BufferLock rawFlags with
  | .discard | .syncWrite => true
  | .readOnly | .noOverwrite => false

/-- Production `lockFlagsToCore` (`src/d3d9/provider/device_c_resources.cpp`). -/
def lockFlagsToCore (rawFlags : Nat) : Nat :=
  let flags := normalizeD3d9LockFlags rawFlags
  (if (flags &&& d3dLockDiscard) != 0 then coreUsageDiscard else 0) |||
  (if (flags &&& d3dLockNoOverwrite) != 0 then coreUsageNoOverwrite else 0) |||
  (if (flags &&& d3dLockReadOnly) != 0 then coreUsageReadOnly else 0)

/-- Production `core::Buffer::lock` offset-0 reset & rename-ring trigger predicate. -/
def coreBufferLockResetsOffset (coreFlags : Nat) (isDynamic : Bool) : Bool :=
  let norm :=
    if (coreFlags &&& (coreUsageNoOverwrite ||| coreUsageReadOnly)) != 0 then
      coreFlags &&& (0xFFFFFFFF ^^^ coreUsageDiscard)
    else
      coreFlags
  isDynamic && ((norm &&& coreUsageDiscard) != 0)

/-- **R-VERIF-20.4 (1)**: Lock-flag normalization is idempotent across all 16
    raw `D3DLOCK_*` bitmask combinations. -/
theorem lock_flags_normalize_idempotent (m : Fin 16) :
    normalizeD3d9LockFlags (normalizeD3d9LockFlags (lockBitsMask m)) =
      normalizeD3d9LockFlags (lockBitsMask m) := by
  revert m; decide

/-- **R-VERIF-20.4 (2)**: After normalization, `D3DLOCK_DISCARD` is mutually
    exclusive with both `D3DLOCK_NOOVERWRITE` and `D3DLOCK_READONLY`. -/
theorem lock_flags_discard_mutually_exclusive (m : Fin 16) :
    let norm := normalizeD3d9LockFlags (lockBitsMask m)
    ((norm &&& d3dLockDiscard) != 0) →
      ((norm &&& d3dLockNoOverwrite) == 0) ∧ ((norm &&& d3dLockReadOnly) == 0) := by
  revert m; decide

/-- **R-VERIF-20.4 (3)**: `D3DLOCK_NOOVERWRITE` dominates `D3DLOCK_DISCARD`
    whenever `D3DLOCK_READONLY` is clear (including Unigine's `0x3000`). -/
theorem lock_flags_nooverwrite_dominates_discard (m : Fin 16) :
    let raw := lockBitsMask m
    ((raw &&& d3dLockReadOnly) == 0) →
    ((raw &&& d3dLockNoOverwrite) != 0) →
      classifyD3d9BufferLock raw = .noOverwrite ∧
      d3d9BufferLockRequiresHazardFlush raw = false ∧
      ((lockFlagsToCore raw &&& coreUsageDiscard) == 0) ∧
      coreBufferLockResetsOffset (lockFlagsToCore raw) true = false := by
  revert m; decide

/-- **R-VERIF-20.4 (4)**: `D3DLOCK_READONLY` never triggers discard, hazard seal,
    or offset-0 reset under any combination of other bits. -/
theorem lock_flags_readonly_never_discards (m : Fin 16) :
    let raw := lockBitsMask m
    ((raw &&& d3dLockReadOnly) != 0) →
      classifyD3d9BufferLock raw = .readOnly ∧
      d3d9BufferLockRequiresHazardFlush raw = false ∧
      ((lockFlagsToCore raw &&& coreUsageDiscard) == 0) ∧
      coreBufferLockResetsOffset (lockFlagsToCore raw) true = false := by
  revert m; decide

/-- **R-VERIF-20.4 (5)**: PE classification, PE hazard flush, Unix core-flag
    translation, and Core offset-reset trigger all refine `Sem_D3D9` across all
    16 raw bitmask combinations and both dynamic/static buffer usages. -/
theorem lock_flags_pe_unix_core_agree (m : Fin 16) (isDynamic : Bool) :
    let raw := lockBitsMask m
    let eff := semD3d9BufferLockEffect raw isDynamic
    classifyD3d9BufferLock raw = eff.intent ∧
    d3d9BufferLockRequiresHazardFlush raw = eff.requiresHazardSeal ∧
    coreBufferLockResetsOffset (lockFlagsToCore raw) isDynamic = eff.mayResetOffsetAndRotate := by
  cases isDynamic <;> (revert m; decide)

/-- Negative control witness: without normalization, combining
    `D3DLOCK_DISCARD | D3DLOCK_NOOVERWRITE` (0x3000) on a dynamic buffer sets
    `coreUsageDiscard` and clobbers sub-allocated `[0..off)` ranges — the exact
    bug that caused Unigine Heaven 4.0 cloud/smoke flickering. -/
theorem unnormalized_discard_nooverwrite_clobbers_offset :
    let raw := d3dLockDiscard ||| d3dLockNoOverwrite
    let buggyCoreFlags :=
      (if (raw &&& d3dLockDiscard) != 0 then coreUsageDiscard else 0) |||
      (if (raw &&& d3dLockNoOverwrite) != 0 then coreUsageNoOverwrite else 0)
    ((buggyCoreFlags &&& coreUsageDiscard) != 0) = true ∧
    (semD3d9BufferLockEffect raw true).mayResetOffsetAndRotate = false := by
  decide

-- ============================================================================
-- Surface / Texture / Volume D3DLOCK_DISCARD Policy (R-VERIF-20.5)
-- ============================================================================

/-- Outcome of validating and sanitizing `D3DLOCK_DISCARD` on a lockable
    surface, 2D/cube texture level, or volume level (Wine `device.c:2464, 2475,
    6306, 13100`, `wined3d/device.c:4560`, DXVK `d3d9_device.cpp:5017, 5084`). -/
structure SurfaceLockDiscardPolicy where
  rejectInvalidCall : Bool
  clearDiscard : Bool
  deriving DecidableEq, Repr

/-- Independent D3D9 driver semantics for `D3DLOCK_DISCARD` on surfaces/textures/
    volumes:
    - `D3DLOCK_DISCARD | D3DLOCK_READONLY` on `D3DPOOL_DEFAULT` fails with
      `D3DERR_INVALIDCALL`.
    - Otherwise, `D3DLOCK_DISCARD` is NEVER an error on `D3DPOOL_MANAGED`,
      `D3DPOOL_SYSTEMMEM`, `D3DPOOL_SCRATCH`, non-`D3DUSAGE_DYNAMIC` lockable
      `DEFAULT` surfaces (e.g. lockable backbuffers), or partial rects/boxes;
      instead, `D3DLOCK_DISCARD` is silently ignored (cleared) so the lock
      succeeds without discard-renaming or clobbering RMW contents. -/
def semD3d9SurfaceLockDiscardPolicy
    (hasDiscard hasReadOnly hasNoOverwrite poolIsDefault isDynamic isFullExtent : Bool) :
    SurfaceLockDiscardPolicy :=
  { rejectInvalidCall := hasDiscard && hasReadOnly && poolIsDefault
    clearDiscard :=
      hasDiscard &&
        (!poolIsDefault || !isDynamic || !isFullExtent || hasNoOverwrite || hasReadOnly) }

/-- Decodes a 6-bit `Fin 64` table index into
    `(hasDiscard, hasReadOnly, hasNoOverwrite, poolIsDefault, isDynamic, isFullExtent)`. -/
def surfaceLockDiscardBits (idx : Fin 64) : Bool × Bool × Bool × Bool × Bool × Bool :=
  ( (idx.val &&& 1) != 0
  , (idx.val &&& 2) != 0
  , (idx.val &&& 4) != 0
  , (idx.val &&& 8) != 0
  , (idx.val &&& 16) != 0
  , (idx.val &&& 32) != 0 )

def surfaceLockDiscardPolicyAt (idx : Fin 64) : SurfaceLockDiscardPolicy :=
  let (d, r, n, p, dyn, full) := surfaceLockDiscardBits idx
  semD3d9SurfaceLockDiscardPolicy d r n p dyn full

/-- **R-VERIF-20.5 (1)**: `MANAGED`, `SYSTEMMEM`, and `SCRATCH` surfaces/textures/
    volumes (`poolIsDefault = false`) NEVER reject `D3DLOCK_DISCARD`; instead
    the discard bit is stripped so RMW semantics are preserved. -/
theorem surface_lock_discard_non_default_never_rejects (idx : Fin 64) :
    let (d, _, _, p, _, _) := surfaceLockDiscardBits idx
    p = false →
      (surfaceLockDiscardPolicyAt idx).rejectInvalidCall = false ∧
      (surfaceLockDiscardPolicyAt idx).clearDiscard = d := by
  revert idx; decide

/-- **R-VERIF-20.5 (2)**: Combining `D3DLOCK_DISCARD | D3DLOCK_READONLY` on a
    `D3DPOOL_DEFAULT` resource is rejected with `D3DERR_INVALIDCALL`. -/
theorem surface_lock_discard_readonly_default_rejects (idx : Fin 64) :
    let (d, r, _, p, _, _) := surfaceLockDiscardBits idx
    (d = true ∧ r = true ∧ p = true) ↔
      (surfaceLockDiscardPolicyAt idx).rejectInvalidCall = true := by
  revert idx; decide

/-- **R-VERIF-20.5 (3)**: Full-extent `D3DLOCK_DISCARD` (without `READONLY` or
    `NOOVERWRITE`) on `D3DPOOL_DEFAULT | D3DUSAGE_DYNAMIC` succeeds and retains
    the discard bit for zero-copy UMA / rename upload. -/
theorem surface_lock_discard_dynamic_default_full_preserves (idx : Fin 64) :
    let (d, r, n, p, dyn, full) := surfaceLockDiscardBits idx
    (d = true ∧ r = false ∧ n = false ∧ p = true ∧ dyn = true ∧ full = true) ↔
      (d = true ∧
       (surfaceLockDiscardPolicyAt idx).rejectInvalidCall = false ∧
       (surfaceLockDiscardPolicyAt idx).clearDiscard = false) := by
  revert idx; decide

/-- **R-VERIF-20.5 (4)**: Non-dynamic lockable `DEFAULT` surfaces (such as
    lockable backbuffers) and partial rects/boxes without `READONLY` succeed
    and strip `D3DLOCK_DISCARD`. -/
theorem surface_lock_discard_non_dynamic_or_partial_strips (idx : Fin 64) :
    let (d, r, _, p, dyn, full) := surfaceLockDiscardBits idx
    r = false → p = true → (dyn = false ∨ full = false) →
      (surfaceLockDiscardPolicyAt idx).rejectInvalidCall = false ∧
      (surfaceLockDiscardPolicyAt idx).clearDiscard = d := by
  revert idx; decide

/-- Concrete regression witness for The Witcher 2 (Scaleform GFx):
    `LockRect(pRect=NULL, D3DLOCK_DISCARD)` on a `32x16 A8R8G8B8 D3DPOOL_MANAGED`
    (`usage=0`) texture surface succeeds and strips `D3DLOCK_DISCARD`. -/
theorem witcher2_managed_discard_accepted_and_stripped :
    semD3d9SurfaceLockDiscardPolicy true false false false false true =
      { rejectInvalidCall := false, clearDiscard := true } := by
  decide

-- ============================================================================
-- Buffer Pool / Usage / Config D3DLOCK_* Sanitization Policy (R-VERIF-20.6)
-- ============================================================================

/-- Outcome of sanitizing `D3DLOCK_*` flags on a VertexBuffer / IndexBuffer
    (DXVK `d3d9_device.cpp:5511-5530`, Wine `wined3d/device.c:4559-4590`):
    - Clears `D3DLOCK_DISCARD` when `!allowDiscard`, `!poolIsDefault`,
      `hasNoOverwrite`, or `hasReadOnly` (preventing `SYSTEMMEM + DYNAMIC`
      buffer zero-clobber and honoring `d3d9.allowDiscard=false` on PE).
    - Clears `D3DLOCK_NOOVERWRITE` when `!poolIsDefault`.
    - Clears `D3DLOCK_DONOTWAIT` when `isDynamic`. -/
structure BufferLockSanitizePolicy where
  clearMask : Nat
  deriving DecidableEq, Repr

def semD3d9BufferLockSanitizePolicy
    (hasDiscard hasReadOnly hasNoOverwrite hasDoNotWait poolIsDefault isDynamic allowDiscard : Bool) :
    BufferLockSanitizePolicy :=
  let clrDis :=
    hasDiscard && (!allowDiscard || !poolIsDefault || hasNoOverwrite || hasReadOnly)
  let clrNo := hasNoOverwrite && !poolIsDefault
  let clrDnw := hasDoNotWait && isDynamic
  { clearMask :=
      (if clrDis then d3dLockDiscard else 0) |||
      (if clrNo then d3dLockNoOverwrite else 0) |||
      (if clrDnw then d3dLockDoNotWait else 0) }

def bufferLockSanitizeBits (idx : Fin 128) :
    Bool × Bool × Bool × Bool × Bool × Bool × Bool :=
  ( (idx.val &&& 1) != 0
  , (idx.val &&& 2) != 0
  , (idx.val &&& 4) != 0
  , (idx.val &&& 8) != 0
  , (idx.val &&& 16) != 0
  , (idx.val &&& 32) != 0
  , (idx.val &&& 64) != 0 )

def bufferLockSanitizePolicyAt (idx : Fin 128) : BufferLockSanitizePolicy :=
  let (d, r, n, w, p, dyn, allow) := bufferLockSanitizeBits idx
  semD3d9BufferLockSanitizePolicy d r n w p dyn allow

/-- **R-VERIF-20.6 (1)**: Non-`DEFAULT` (`MANAGED`, `SYSTEMMEM`) buffers ALWAYS
    strip both `D3DLOCK_DISCARD` and `D3DLOCK_NOOVERWRITE`. -/
theorem buffer_lock_non_default_strips_discard_and_nooverwrite (idx : Fin 128) :
    let (d, _, n, _, p, _, _) := bufferLockSanitizeBits idx
    let mask := (bufferLockSanitizePolicyAt idx).clearMask
    p = false →
      (((mask &&& d3dLockDiscard) != 0) = d) ∧
      (((mask &&& d3dLockNoOverwrite) != 0) = n) := by
  revert idx; decide

/-- **R-VERIF-20.6 (2)**: `d3d9.allowDiscard = false` unconditionally strips
    `D3DLOCK_DISCARD` across every pool and flag combination (including PE
    direct-ring and staged-dynamic fast paths). -/
theorem buffer_lock_allow_discard_false_always_strips_discard (idx : Fin 128) :
    let (d, _, _, _, _, _, allow) := bufferLockSanitizeBits idx
    let mask := (bufferLockSanitizePolicyAt idx).clearMask
    allow = false →
      (((mask &&& d3dLockDiscard) != 0) = d) := by
  revert idx; decide

/-- **R-VERIF-20.6 (3)**: `D3DUSAGE_DYNAMIC` buffers strip `D3DLOCK_DONOTWAIT`,
    while static buffers preserve it. -/
theorem buffer_lock_dynamic_strips_donotwait (idx : Fin 128) :
    let (_, _, _, w, _, dyn, _) := bufferLockSanitizeBits idx
    let mask := (bufferLockSanitizePolicyAt idx).clearMask
    (((mask &&& d3dLockDoNotWait) != 0) = (w && dyn)) := by
  revert idx; decide

/-- **R-VERIF-20.6 (4)**: `D3DLOCK_NOOVERWRITE` and `D3DLOCK_READONLY` always
    strip `D3DLOCK_DISCARD` on buffers regardless of pool or `allowDiscard`. -/
theorem buffer_lock_readonly_and_nooverwrite_strip_discard (idx : Fin 128) :
    let (d, r, n, _, _, _, _) := bufferLockSanitizeBits idx
    let mask := (bufferLockSanitizePolicyAt idx).clearMask
    (r = true ∨ n = true) →
      (((mask &&& d3dLockDiscard) != 0) = d) := by
  revert idx; decide

-- ============================================================================
-- Texture / Volume D3DPOOL_DEFAULT Lockability Gate (R-VERIF-20.7)
-- ============================================================================

/-- Wine `test_resource_access` (`device.c:13659`): on a base D3D9 device, a
    `D3DPOOL_DEFAULT` texture/cube/volume subresource is only lockable if
    created with `D3DUSAGE_DYNAMIC`. D3D9Ex devices relax the 0-usage gate, and
    non-`DEFAULT` pools (`MANAGED`, `SYSTEMMEM`, `SCRATCH`) are always lockable. -/
def semD3d9DefaultPoolTextureLockAllowed
    (isExtended poolIsDefault isDynamic : Bool) : Bool :=
  isExtended || !poolIsDefault || isDynamic

/-- **R-VERIF-20.7**: Exact truth-table characterization of texture/volume
    `D3DPOOL_DEFAULT` lockability across D3D9 vs D3D9Ex devices. -/
theorem default_pool_texture_lock_policy_exact
    (isEx isDef isDyn : Bool) :
    semD3d9DefaultPoolTextureLockAllowed isEx isDef isDyn = false ↔
      (isEx = false ∧ isDef = true ∧ isDyn = false) := by
  cases isEx <;> cases isDef <;> cases isDyn <;> decide

-- ============================================================================
-- Table Index Extraction Helpers (R-VERIF-20.4..20.6)
-- ============================================================================

def d3d9LockFlagTableIndex (rawFlags : Nat) : Nat :=
  ((rawFlags >>> 4) &&& 1) ||| ((rawFlags >>> 11) &&& 0xE)

def d3d9SurfaceLockDiscardTableIndex
    (hasDiscard hasReadOnly hasNoOverwrite poolIsDefault isDynamic isFullExtent : Bool) : Nat :=
  (if hasDiscard then 1 else 0) |||
  (if hasReadOnly then 2 else 0) |||
  (if hasNoOverwrite then 4 else 0) |||
  (if poolIsDefault then 8 else 0) |||
  (if isDynamic then 16 else 0) |||
  (if isFullExtent then 32 else 0)

def d3d9BufferLockSanitizeTableIndex
    (hasDiscard hasReadOnly hasNoOverwrite hasDoNotWait poolIsDefault isDynamic allowDiscard : Bool) :
    Nat :=
  (if hasDiscard then 1 else 0) |||
  (if hasReadOnly then 2 else 0) |||
  (if hasNoOverwrite then 4 else 0) |||
  (if hasDoNotWait then 8 else 0) |||
  (if poolIsDefault then 16 else 0) |||
  (if isDynamic then 32 else 0) |||
  (if allowDiscard then 64 else 0)

theorem d3d9LockFlagTableIndex_lt_16 (rawFlags : Nat) :
    d3d9LockFlagTableIndex rawFlags < 16 := by
  unfold d3d9LockFlagTableIndex
  apply Nat.lt_of_lt_of_le (Nat.or_lt_two_pow (n := 4) ?_ ?_) (by decide)
  · exact Nat.lt_of_le_of_lt Nat.and_le_right (by decide)
  · exact Nat.lt_of_le_of_lt Nat.and_le_right (by decide)

theorem d3d9SurfaceLockDiscardTableIndex_lt_64
    (d r n p dyn full : Bool) :
    d3d9SurfaceLockDiscardTableIndex d r n p dyn full < 64 := by
  cases d <;> cases r <;> cases n <;> cases p <;> cases dyn <;> cases full <;> decide

theorem d3d9BufferLockSanitizeTableIndex_lt_128
    (d r n w p dyn allow : Bool) :
    d3d9BufferLockSanitizeTableIndex d r n w p dyn allow < 128 := by
  cases d <;> cases r <;> cases n <;> cases w <;> cases p <;> cases dyn <;> cases allow <;> decide

-- ============================================================================
-- 16-Bit Render Target Ordered 4×4 Bayer Dither (`D3DRS_DITHERENABLE`)
-- ============================================================================

/-- Maps raw `metal_base::PixelFormat` integer values to 16-bit dither target
    kinds: `0` = none, `1` = `B5G6R5Unorm (40)`, `2` = `BGR5A1Unorm (43)`,
    `3` = `ABGR4Unorm (42)`. -/
def ditherTargetKindFromMetalFormat (metalFmtRaw : Nat) : Nat :=
  match metalFmtRaw with
  | 40 => 1
  | 43 => 2
  | 42 => 3
  | _ => 0

def bayer4x4 (x y : Fin 4) : Nat :=
  let x0 := x.val &&& 1
  let y0 := y.val &&& 1
  let x1 := (x.val >>> 1) &&& 1
  let y1 := (y.val >>> 1) &&& 1
  8 * (x0 ^^^ y0) + 4 * y0 + 2 * (x1 ^^^ y1) + y1

/-- `bayer4x4` is a bijection `Fin 4 × Fin 4 → {0..15}` whose 16 entries sum
    to `120` (centered mean = `0`), and `ditherTargetKindFromMetalFormat`
    selects exactly the three 16-bit render target formats. -/
theorem bayer4x4_bijection_and_zero_mean :
    (∀ x y : Fin 4, bayer4x4 x y < 16) ∧
    (∀ x1 y1 x2 y2 : Fin 4, bayer4x4 x1 y1 = bayer4x4 x2 y2 → x1 = x2 ∧ y1 = y2) ∧
    ((List.finRange 4).foldl (fun acc x =>
      acc + (List.finRange 4).foldl (fun a y => a + bayer4x4 x y) 0) 0 = 120) ∧
    ditherTargetKindFromMetalFormat 40 = 1 ∧
    ditherTargetKindFromMetalFormat 43 = 2 ∧
    ditherTargetKindFromMetalFormat 42 = 3 ∧
    ditherTargetKindFromMetalFormat 80 = 0 ∧
    ditherTargetKindFromMetalFormat 115 = 0 := by
  decide

-- ============================================================================
-- Palettized LUT Expansion (`D3DFMT_P8` / `D3DFMT_A8P8`)
-- ============================================================================

/-- Canonical texel BGRA resolution for `P8` and `A8P8` palette lookup:
    `P8` keeps the palette entry alpha byte, while `A8P8` overrides alpha
    with the per-texel alpha byte and preserves RGB identically. -/
def resolvePalettizedTexelRgba (isA8P8 : Bool) (_idxByte alphaByte : Nat)
    (palB palG palR palA : Nat) : Nat × Nat × Nat × Nat :=
  (palB, palG, palR, if isA8P8 then alphaByte else palA)

theorem palettized_texel_alpha_contract (idxByte alphaByte palB palG palR palA : Nat) :
    resolvePalettizedTexelRgba false idxByte alphaByte palB palG palR palA =
      (palB, palG, palR, palA) ∧
    resolvePalettizedTexelRgba true idxByte alphaByte palB palG palR palA =
      (palB, palG, palR, alphaByte) := by
  exact ⟨rfl, rfl⟩

end Dxmt9Semantics.StateFormat
