import Dxmt9Semantics

/-!
# Executable Lean 4 Differential Oracle (`dxmt9-semantics-lean-oracle`, R-VERIF-18..21)

Line-oriented stdin/stdout oracle exporting all Priority 1–3 proved semantic
translation functions for direct C++ differential verification
(`dxmt9-semantics-lean-differential-spec`).
-/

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

private def bool01 (b : Bool) : String := if b then "1" else "0"

private def swizzleId : MetalSwizzle → Nat
  | .zero => 0
  | .one => 1
  | .red => 2
  | .green => 3
  | .blue => 4
  | .alpha => 5

private def metalPixelFormatId : MetalPixelFormat → Nat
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

private def parseD3dFormat? : String → Option D3dFormat
  | "A8R8G8B8" => some .a8r8g8b8
  | "X8R8G8B8" => some .x8r8g8b8
  | "A8B8G8R8" => some .a8b8g8r8
  | "X8B8G8R8" => some .x8b8g8r8
  | "R5G6B5" => some .r5g6b5
  | "A1R5G5B5" => some .a1r5g5b5
  | "X1R5G5B5" => some .x1r5g5b5
  | "A4R4G4B4" => some .a4r4g4b4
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
  | "V8U8" => some .v8u8
  | "Q8W8V8U8" => some .q8w8v8u8
  | "V16U16" => some .v16u16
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

private def parseLogicalDepth? : String → Option LogicalDepthFmt
  | "D16" => some .d16
  | "D24S8" => some .d24s8
  | "D24X8" => some .d24x8
  | "DF16" => some .df16
  | "DF24" => some .df24
  | "D32" => some .d32
  | "D32F" => some .d32f
  | "INTZ" => some .intz
  | _ => none

private def parseMetalDepth? : String → Option MetalDepthFmt
  | "D16U" => some .depth16Unorm
  | "D24S8" => some .depth24UnormStencil8
  | "D32F" => some .depth32Float
  | "D32FS8" => some .depth32FloatStencil8
  | _ => none

private def parseD3dCompare? : Nat → Option D3dCompare
  | 1 => some .never
  | 2 => some .less
  | 3 => some .equal
  | 4 => some .lessEqual
  | 5 => some .greater
  | 6 => some .notEqual
  | 7 => some .greaterEqual
  | 8 => some .always
  | _ => none

private def metalCompareId : MetalCompare → Nat
  | .never => 0
  | .less => 1
  | .equal => 2
  | .lessEqual => 3
  | .greater => 4
  | .notEqual => 5
  | .greaterEqual => 6
  | .always => 7

private def parseD3dBlendOp? : Nat → Option D3dBlendOp
  | 1 => some .add
  | 2 => some .subtract
  | 3 => some .revSubtract
  | 4 => some .min
  | 5 => some .max
  | _ => none

private def metalBlendOpId : MetalBlendOp → Nat
  | .add => 0
  | .subtract => 1
  | .reverseSubtract => 2
  | .min => 3
  | .max => 4

private def parseD3dBlendFactor? : Nat → Option D3dBlendFactor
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

private def d3dBlendFactorId : D3dBlendFactor → Nat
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

private def metalBlendFactorId : MetalBlendFactor → Nat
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

private def parseD3dStencilOp? : Nat → Option D3dStencilOp
  | 1 => some .keep
  | 2 => some .zero
  | 3 => some .replace
  | 4 => some .incrSat
  | 5 => some .decrSat
  | 6 => some .invert
  | 7 => some .incr
  | 8 => some .decr
  | _ => none

private def metalStencilOpId : MetalStencilOp → Nat
  | .keep => 0
  | .zero => 1
  | .replace => 2
  | .incrementClamp => 3
  | .decrementClamp => 4
  | .invert => 5
  | .incrementWrap => 6
  | .decrementWrap => 7

private def parseD3dCull? : Nat → Option D3dCullMode
  | 1 => some .none
  | 2 => some .cw
  | 3 => some .ccw
  | _ => none

private def metalCullId : MetalCullMode → Nat
  | .none => 0
  | .front => 1
  | .back => 2

private def bufferLockIntentId : BufferLockIntent → Nat
  | .readOnly => 0
  | .noOverwrite => 1
  | .discard => 2
  | .syncWrite => 3

private def resolvedVaryingKindId : ResolvedVaryingKind → Nat
  | .systemPosition => 0
  | .systemPointSize => 1
  | .locnFloat4 => 2
  | .locnScalarF32 => 3
  | .fallbackOne => 4
  | .fallbackZero => 5
  | .fallbackTexDefault => 6

private def parseExtraSemPairs (toks : Array String) (idx : Nat) : List ExtraSem :=
  if _ : idx + 1 < toks.size then
    match toks[idx]!.toNat?, toks[idx + 1]!.toNat? with
    | some u, some i => ⟨u, i⟩ :: parseExtraSemPairs toks (idx + 2)
    | _, _ => []
  else []
termination_by toks.size - idx

private def parseDefPairs (toks : Array String) (idx : Nat) : List (Nat × Int) :=
  if _ : idx + 1 < toks.size then
    match toks[idx]!.toNat?, toks[idx + 1]!.toInt? with
    | some k, some v => (k, v) :: parseDefPairs toks (idx + 2)
    | _, _ => []
  else []
termination_by toks.size - idx

private def samplerAddrId : MetalSamplerAddress → Nat
  | .clampToEdge => 0
  | .mirrorClampToEdge => 1
  | .repeat => 2
  | .mirrorRepeat => 3
  | .clampToBorderColor => 5

private def samplerMinMagId : MetalMinMagFilter → Nat
  | .nearest => 0
  | .linear => 1

private def samplerMipId : MetalMipFilter → Nat
  | .notMipmapped => 0
  | .nearest => 1
  | .linear => 2

private def samplerBorderId : MetalBorderColor → Nat
  | .transparentBlack => 0
  | .opaqueBlack => 1
  | .opaqueWhite => 2

private def storageModeId : MetalStorageMode → Nat
  | .shared => 0
  | .gpuPrivate => 32

private def copyOpOfNat? : Nat → Option CopyOp
  | 0 => some .updateTexture
  | 1 => some .updateSurface
  | 2 => some .stretchRect
  | 3 => some .getRenderTargetData
  | _ => none

private def sbScopeId : StateBlockScope → Nat
  | .none => 0
  | .pixelOnly => 1
  | .vertexOnly => 2
  | .pixelAndVertex => 3

private def handleLine (line : String) : String :=
  let toks := (line.trimAscii.toString.splitOn " ").filter (· ≠ "") |>.toArray
  if toks.isEmpty then ""
  else
    match toks[0]! with
    | "HPF" =>
      -- HPF <W> <H> -> <fxNum> <fxDen> <fyNum> <fyDen>
      if toks.size == 3 then
        match toks[1]!.toNat?, toks[2]!.toNat? with
        | some w, some h =>
          if hw : 0 < w then
            if hh : 0 < h then
              let vp : Viewport := ⟨0, 0, w, h, hw, hh⟩
              let (fx, fy) := halfPixelFixup vp
              s!"{fx.num} {fx.den} {fy.num} {fy.den}"
            else "0 1 0 1"
          else "0 1 0 1"
        | _, _ => "ERR"
      else "ERR"
    | "CULL" =>
      if toks.size == 2 then
        match toks[1]!.toNat? >>= parseD3dCull? with
        | some c => s!"{metalCullId (toMetalCullMode c)}"
        | none => "ERR"
      else "ERR"
    | "DBIAS" =>
      if toks.size == 3 then
        match parseLogicalDepth? toks[1]!, parseMetalDepth? toks[2]! with
        | some l, some m => s!"{depthBiasScale l m}"
        | _, _ => "ERR"
      else "ERR"
    | "CLAMP" =>
      if toks.size == 4 then
        match toks[1]!.toNat?, toks[2]!.toInt?, toks[3]!.toNat? with
        | some base, some a0, some maxIdx => s!"{clampConstIdx base a0 maxIdx}"
        | _, _, _ => "ERR"
      else "ERR"
    | "DEF_LOAD" =>
      -- DEF_LOAD <base> <a0> <maxIdx> <k0> <v0> ...
      if toks.size ≥ 4 then
        match toks[1]!.toNat?, toks[2]!.toInt?, toks[3]!.toNat? with
        | some base, some a0, some maxIdx =>
          let defs := parseDefPairs toks 4
          let host : Nat → Int := fun i => 1000 + (i : Int)
          let vf := lowerConstAirFlatRelative host defs base a0 maxIdx
          let vb := lowerConstAirBankedRelative host defs base a0 maxIdx
          let vm := lowerConstMsl host defs base (some a0) maxIdx
          s!"{vf} {vb} {vm}"
        | _, _, _ => "ERR"
      else "ERR"
    | "ALPHA_VOL" =>
      if toks.size == 3 then
        match toks[1]!.toNat?, toks[2]!.toNat? with
        | some en, some fn =>
          let b := en != 0
          s!"{makeFsVolatileAlphaTest b fn} {resolveFragmentAlphaTestMode b fn}"
        | _, _ => "ERR"
      else "ERR"
    | "FOG_RES" =>
      if toks.size == 5 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat? with
        | some psMaj, some en, some tab, some vtx =>
          let fog := resolveEffectiveFfpFog psMaj (en != 0) tab vtx
          let rawFog := resolveFragmentFog (en != 0) tab vtx
          s!"{fog.1} {fog.2} {encodeFogConfig rawFog}"
        | _, _, _, _ => "ERR"
      else "ERR"
    | "FMT" =>
      -- FMT <name> <d24> <d32s8> <isRt> <supF> <supX8>
      if toks.size == 7 then
        match parseD3dFormat? toks[1]!, toks[2]!.toNat?, toks[3]!.toNat?,
              toks[4]!.toNat?, toks[5]!.toNat?, toks[6]!.toNat? with
        | some fmt, some d24, some d32s8, some isRt, some supF, some supX8 =>
          let pf := toMetalPixelFormat (d24 != 0) (d32s8 != 0) fmt
          let srgb := toSrgbPixelFormat pf
          let sw := toShaderReadSwizzle fmt
          let hd := formatHasDepthAspect fmt
          let hs := formatHasStencilAspect fmt
          let nsw := formatNeedsSwizzle fmt
          let pfv := policyHasPixelFormatView fmt (d24 != 0) (d32s8 != 0)
                       (isRt != 0) (supF != 0) (supX8 != 0)
          s!"{metalPixelFormatId pf} {metalPixelFormatId srgb} {swizzleId sw.r} {swizzleId sw.g} {swizzleId sw.b} {swizzleId sw.a} {bool01 hd} {bool01 hs} {bool01 nsw} {bool01 pfv}"
        | _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "CMP" =>
      if toks.size == 2 then
        match toks[1]!.toNat? >>= parseD3dCompare? with
        | some c => s!"{metalCompareId (toMetalCompare c)}"
        | none => "ERR"
      else "ERR"
    | "BLEND_OP" =>
      if toks.size == 2 then
        match toks[1]!.toNat? >>= parseD3dBlendOp? with
        | some op => s!"{metalBlendOpId (toMetalBlendOp op)}"
        | none => "ERR"
      else "ERR"
    | "BLEND_FAC" =>
      if toks.size == 3 then
        match toks[1]!.toNat? >>= parseD3dBlendFactor?, toks[2]!.toNat? with
        | some fac, some lane => s!"{metalBlendFactorId (toMetalBlendFactor fac (lane != 0))}"
        | _, _ => "ERR"
      else "ERR"
    | "BLEND_PAIR" =>
      if toks.size == 3 then
        match toks[1]!.toNat? >>= parseD3dBlendFactor?,
              toks[2]!.toNat? >>= parseD3dBlendFactor? with
        | some src, some dst =>
          let (s', d') := resolveLegacyBothBlendPair src dst
          s!"{d3dBlendFactorId s'} {d3dBlendFactorId d'}"
        | _, _ => "ERR"
      else "ERR"
    | "STENCIL_OP" =>
      if toks.size == 2 then
        match toks[1]!.toNat? >>= parseD3dStencilOp? with
        | some op => s!"{metalStencilOpId (toMetalStencilOp op)}"
        | none => "ERR"
      else "ERR"
    | "WMASK" =>
      if toks.size == 2 then
        match toks[1]!.toNat? with
        | some m => s!"{toMetalColorWriteMask m}"
        | none => "ERR"
      else "ERR"
    | "LOCK_FLAGS" =>
      -- LOCK_FLAGS <rawFlags> -> <normFlags> <intentId> <hazardFlush01> <coreMask>
      if toks.size == 2 then
        match toks[1]!.toNat? with
        | some raw =>
          let norm := normalizeD3d9LockFlags raw
          let intent := bufferLockIntentId (classifyD3d9BufferLock raw)
          let flush := bool01 (d3d9BufferLockRequiresHazardFlush raw)
          let core := lockFlagsToCore raw
          s!"{norm} {intent} {flush} {core}"
        | none => "ERR"
      else "ERR"
    | "SM3_VARYING" =>
      -- SM3_VARYING <qUsage> <qIdx> <u0> <i0> ... ->
      --   <trimKind> <trimLocn> <trimExtra> <untrimKind> <untrimLocn> <untrimExtra>
      if toks.size ≥ 3 then
        match toks[1]!.toNat?, toks[2]!.toNat? with
        | some qU, some qI =>
          let livePairs := parseExtraSemPairs toks 3
          let live := livePairs.foldl (fun acc p => recordLiveSm3Varying acc p.usage p.usageIndex) {}
          let untrim := mergeUntrimmedVsOutLayout live
          let rt := resolveSm3VaryingSlot live qU qI
          let ru := resolveSm3VaryingSlot untrim qU qI
          s!"{resolvedVaryingKindId rt.kind} {rt.locn} {rt.extraSlot} {resolvedVaryingKindId ru.kind} {ru.locn} {ru.extraSlot}"
        | _, _ => "ERR"
      else "ERR"
    | "VTX_FMT" =>
      -- VTX_FMT <d3dType> -> <align> <byteSize> <supported>
      if toks.size == 2 then
        match toks[1]!.toNat? with
        | some t =>
          match d3dDeclTypeOfNat? t with
          | some dt =>
            let m := toMetalVertexMapping dt
            s!"{m.alignBytes} {m.byteSize} 1"
          | none => "4 0 0"
        | none => "ERR"
      else "ERR"
    | "STREAM_STEP" =>
      -- STREAM_STEP <streamIdx> <rawFreq> -> <isPerVertex01>
      if toks.size == 3 then
        match toks[1]!.toNat?, toks[2]!.toNat? with
        | some st, some freq => s!"{bool01 (streamIsPerVertexStep (st == 0) freq)}"
        | _, _ => "ERR"
      else "ERR"
    | "SAMPLER" =>
      -- SAMPLER <minF> <magF> <mipF> <addrU> <addrV> <addrW> <border> <aniso> <maxMip> <lod> <dc>
      if toks.size == 12 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?,
              toks[4]!.toNat?, toks[5]!.toNat?, toks[6]!.toNat?,
              toks[7]!.toNat?, toks[8]!.toNat?, toks[9]!.toNat?,
              toks[10]!.toNat?, toks[11]!.toNat? with
        | some minF, some magF, some mipF, some au, some av, some aw,
          some brd, some aniso, some maxMip, some lod, some dc =>
          let d := buildMetalSamplerDesc ⟨minF, magF, mipF, au, av, aw, brd, aniso, maxMip, lod, dc != 0⟩
          s!"{samplerMinMagId d.minFilter} {samplerMinMagId d.magFilter} {samplerMipId d.mipLod.mipFilter} {samplerAddrId d.addrU} {samplerAddrId d.addrV} {samplerAddrId d.addrW} {samplerBorderId d.border} {d.maxAnisotropy} {d.mipLod.lodMin} {bool01 d.mipLod.lodMaxUnbounded}"
        | _, _, _, _, _, _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "COPY_POOL" =>
      -- COPY_POOL <opId> <srcPool> <dstPool> -> <valid01> <srcStorage> <dstStorage>
      if toks.size == 4 then
        match toks[1]!.toNat? >>= copyOpOfNat?,
              toks[2]!.toNat? >>= d3dPoolOfNat?,
              toks[3]!.toNat? >>= d3dPoolOfNat? with
        | some op, some sp, some dp =>
          s!"{bool01 (copyOpPoolsValid op sp dp)} {storageModeId (toMetalStorageMode sp false)} {storageModeId (toMetalStorageMode dp false)}"
        | _, _, _ => "ERR"
      else "ERR"
    | "UPD_TEX_MIP" =>
      -- UPD_TEX_MIP <sw> <sh> <sd> <sl> <dw> <dh> <dd> <dl> -> <valid> <srcBase> <dstBase> <count>
      if toks.size == 9 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat?,
              toks[5]!.toNat?, toks[6]!.toNat?, toks[7]!.toNat?, toks[8]!.toNat? with
        | some sw, some sh, some sd, some sl, some dw, some dh, some dd, some dl =>
          match resolveUpdateTextureMipPlan sw sh sd sl dw dh dd dl with
          | some p => s!"1 {p.srcBase} {p.dstBase} {p.copyLevels}"
          | none => "0 0 0 0"
        | _, _, _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "TEXKILL_MASK" =>
      -- TEXKILL_MASK <major> <rawMask> -> <effMask>
      if toks.size == 3 then
        match toks[1]!.toNat?, toks[2]!.toNat? with
        | some maj, some m => s!"{effectiveTexkillMask maj m}"
        | _, _ => "ERR"
      else "ERR"
    | "OPT_SAMPLE_MASK" =>
      -- OPT_SAMPLE_MASK <is3d> <mayCompareZ> <needsW> -> <mask>
      if toks.size == 4 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat? with
        | some is3d, some cmpZ, some needW =>
          s!"{sampleTexDemandedCoordMask (is3d != 0) (cmpZ != 0) (needW != 0)}"
        | _, _, _ => "ERR"
      else "ERR"
    | "OPT_WM_SHADOW" =>
      -- OPT_WM_SHADOW <innerMask> <outerMask> -> <shadows01>
      if toks.size == 3 then
        match toks[1]!.toNat?, toks[2]!.toNat? with
        | some m1, some m2 =>
          let f1 : Fin 16 := ⟨m1 % 16, Nat.mod_lt m1 (by decide)⟩
          let f2 : Fin 16 := ⟨m2 % 16, Nat.mod_lt m2 (by decide)⟩
          match classifyWriteMaskShadow f1 f2 with
          | .shadowInner => "1"
          | .keep => "0"
        | _, _ => "ERR"
      else "ERR"
    | "OPT_POW_KIND" =>
      -- OPT_POW_KIND <expNat> -> <kindId>
      if toks.size == 2 then
        match toks[1]!.toNat? with
        | some k => s!"{powStrengthReduceKind k}"
        | none => "ERR"
      else "ERR"
    | "SB_RS_SCOPE" =>
      -- SB_RS_SCOPE <key> -> <scopeId>
      if toks.size == 2 then
        match toks[1]!.toNat? with
        | some k => s!"{sbScopeId (renderStateScope k)}"
        | none => "ERR"
      else "ERR"
    | "SB_TSS_SCOPE" =>
      -- SB_TSS_SCOPE <key> -> <scopeId>
      if toks.size == 2 then
        match toks[1]!.toNat? with
        | some k => s!"{sbScopeId (tssScope k)}"
        | none => "ERR"
      else "ERR"
    | "SB_SAMP_SCOPE" =>
      -- SB_SAMP_SCOPE <key> -> <scopeId>
      if toks.size == 2 then
        match toks[1]!.toNat? with
        | some k => s!"{sbScopeId (samplerStateScope k)}"
        | none => "ERR"
      else "ERR"
    | "SB_CAT_SCOPE" =>
      -- SB_CAT_SCOPE <catOrd> -> <scopeId>
      if toks.size == 2 then
        match toks[1]!.toNat? with
        | some idx =>
          match allCategories[idx]? with
          | some c => s!"{sbScopeId (categoryScope c)}"
          | none => "0"
        | none => "ERR"
      else "ERR"
    | "SB_DEF_RS" =>
      -- SB_DEF_RS <key> <autoDS01> <maxPtBits> -> <val>
      if toks.size == 4 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat? with
        | some k, some ads, some mp => s!"{defaultRenderStateValue k (ads != 0) mp}"
        | _, _, _ => "ERR"
      else "ERR"
    | "SB_DEF_TSS" =>
      -- SB_DEF_TSS <stage> <key> -> <val>
      if toks.size == 3 then
        match toks[1]!.toNat?, toks[2]!.toNat? with
        | some st, some k => s!"{defaultTextureStageStateValue st k}"
        | _, _ => "ERR"
      else "ERR"
    | "SB_DEF_SAMP" =>
      -- SB_DEF_SAMP <sampler> <key> -> <val>
      if toks.size == 3 then
        match toks[1]!.toNat?, toks[2]!.toNat? with
        | some sm, some k => s!"{defaultSamplerStateValue sm k}"
        | _, _ => "ERR"
      else "ERR"
    | "FVF_POS" =>
      -- FVF_POS <rawFvf> -> <valid01> <declType> <usage> <byteSize> <betaCount> <pretrans01> <hasW01>
      if toks.size == 2 then
        match toks[1]!.toNat? with
        | some fvf =>
          let pk := classifyFvfPosition fvf
          if pk == .none then "0 0 0 0 0 0 0"
          else s!"1 {fvfPositionDeclType pk} {fvfPositionUsage pk} {fvfPositionByteSize pk} {fvfPositionBetaCount pk} {bool01 (fvfPositionPretransformed pk)} {bool01 (fvfPositionHasW pk)}"
        | none => "ERR"
      else "ERR"
    | "FVF_STRIDE" =>
      -- FVF_STRIDE <rawFvf> -> <elemCount> <stride>
      if toks.size == 2 then
        match toks[1]!.toNat? with
        | some fvf =>
          let (elems, stride) := decodeFvfLayout fvf
          s!"{elems.length} {stride}"
        | none => "ERR"
      else "ERR"
    | "PRIM_VCOUNT" =>
      -- PRIM_VCOUNT <ptId> <primCount> -> <valid01> <vcount>
      if toks.size == 3 then
        match toks[1]!.toNat?, toks[2]!.toNat? with
        | some ptId, some n =>
          match d3dPrimitiveTypeOfNat? ptId with
          | some pt => s!"1 {primitiveVertexCount pt n}"
          | none => "0 0"
        | _, _ => "ERR"
      else "ERR"
    | "AIR_HALF_MASK" =>
      -- AIR_HALF_MASK <rawHalf> <depth> <shadow> <fetch4> <decl> -> <normMask>
      if toks.size == 6 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?,
              toks[4]!.toNat?, toks[5]!.toNat? with
        | some rh, some dm, some sm, some f4, some dl =>
          s!"{normalizeHalfSampleSafeMask rh dm sm f4 dl}"
        | _, _, _, _, _ => "ERR"
      else "ERR"
    | "AIR_DEPTH_MASK" =>
      -- AIR_DEPTH_MASK <depth> <shadow> <sampled> -> <normMask>
      if toks.size == 4 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat? with
        | some dm, some sm, some sp => s!"{normalizeSampledDepthMask dm sm sp}"
        | _, _, _ => "ERR"
      else "ERR"
    | "AIR_PIXEL_FLAGS" =>
      -- AIR_PIXEL_FLAGS <useFc> <fcFog> <alpha> <fog> <sA> <sF> <lod> <bank> <ms> <fw> <fdw> <ps>
      if toks.size == 13 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat?,
              toks[5]!.toNat?, toks[6]!.toNat?, toks[7]!.toNat?, toks[8]!.toNat?,
              toks[9]!.toNat?, toks[10]!.toNat?, toks[11]!.toNat?, toks[12]!.toNat? with
        | some a, some b, some c, some d, some e, some f,
          some g, some h, some i, some j, some k, some l =>
          s!"{encodePixelAirFlagBits (a != 0) (b != 0) (c != 0) (d != 0) (e != 0) (f != 0) (g != 0) (h != 0) (i != 0) (j != 0) (k != 0) (l != 0)}"
        | _, _, _, _, _, _, _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "FFP_MAT_SRC" =>
      -- FFP_MAT_SRC <colorVertex01> <rawSrc> -> <srcId>
      if toks.size == 3 then
        match toks[1]!.toNat?, toks[2]!.toNat? with
        | some cv, some rs =>
          match resolveMaterialSource (cv != 0) rs with
          | .material => "0"
          | .vertexDiffuse => "1"
          | .vertexSpecular => "2"
        | _, _ => "ERR"
      else "ERR"
    | "FFP_FOG_SEL" =>
      -- FFP_FOG_SEL <fogEn01> <tableMode> <vertexMode> -> <mode> <source>
      if toks.size == 4 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat? with
        | some en, some tm, some vm =>
          let sel := resolveFfpFogSelection (en != 0) tm vm
          s!"{ffpFogSelectionModeNat sel} {ffpFogSelectionSourceNat sel}"
        | _, _, _ => "ERR"
      else "ERR"
    | "DS_TWOSIDED" =>
      -- DS_TWOSIDED <twoSided01> <cullMode> -> <active01>
      if toks.size == 3 then
        match toks[1]!.toNat?, toks[2]!.toNat? with
        | some ts, some cm => bool01 (effectiveTwoSidedStencil (ts != 0) cm)
        | _, _ => "ERR"
      else "ERR"
    | "DS_STENCIL_WRITE" =>
      -- DS_STENCIL_WRITE <en> <wm> <f> <zf> <p> <ts> <cull> <cf> <czf> <cp> -> <writes01>
      if toks.size == 11 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat?,
              toks[5]!.toNat?, toks[6]!.toNat?, toks[7]!.toNat?, toks[8]!.toNat?,
              toks[9]!.toNat?, toks[10]!.toNat? with
        | some en, some wm, some f, some zf, some p, some ts, some cull, some cf, some czf, some cp =>
          bool01 (drawWritesStencilState (en != 0) wm f zf p (ts != 0) cull cf czf cp)
        | _, _, _, _, _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "DS_STENCIL_PASS" =>
      -- DS_STENCIL_PASS <en> <func> <ts> <cull> <ccwFunc> -> <always01>
      if toks.size == 6 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat?, toks[5]!.toNat? with
        | some en, some fn, some ts, some cull, some cfn =>
          bool01 (stencilTestIsAlwaysPass (en != 0) fn (ts != 0) cull cfn)
        | _, _, _, _, _ => "ERR"
      else "ERR"
    | "FMT_UMA_LAYOUT" =>
      -- FMT_UMA_LAYOUT <d3dFmt> <w> <h> -> <valid01> <pitch> <bytes> <x8Fill01>
      if toks.size == 4 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat? with
        | some fmt, some w, some h =>
          match computeDirectUmaUploadLayout fmt w h with
          | some u => s!"1 {u.rowPitch} {u.byteSize} {bool01 u.needsX8AlphaFill}"
          | none => "0 0 0 0"
        | _, _, _ => "ERR"
      else "ERR"
    | "FMT_SUBRECT_OFF" =>
      -- FMT_SUBRECT_OFF <d3dFmt> <w> <h> <left> <top> -> <valid01> <offset> <sliceBytes>
      if toks.size == 6 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat?, toks[5]!.toNat? with
        | some fmt, some w, some h, some l, some t =>
          match lookupD3d9FormatLayout fmt with
          | some info =>
            let p := formatRowPitch info w
            let off := lockSubrectByteOffset info w h p l t
            let sz := formatSliceBytes info w h
            s!"1 {off} {sz}"
          | none => "0 0 0"
        | _, _, _, _, _ => "ERR"
      else "ERR"
    | "FMT_DEPTH_TEX" =>
      -- FMT_DEPTH_TEX <d3dFmt> -> <allowed01>
      if toks.size == 2 then
        match toks[1]!.toNat? with
        | some fmt => bool01 (isDepthAsTextureAllowed fmt)
        | none => "ERR"
      else "ERR"
    | "FMT_AUTOGEN_Q" =>
      -- FMT_AUTOGEN_Q <dyn01> <rtype> -> <allowed01>
      if toks.size == 3 then
        match toks[1]!.toNat?, toks[2]!.toNat? with
        | some dyn, some rt => bool01 (isAutogenQueryAllowed (dyn != 0) rt)
        | _, _ => "ERR"
      else "ERR"
    | "SH_LOOP_CLAMP" =>
      -- SH_LOOP_CLAMP <rawCountInt> -> <clampedNat>
      if toks.size == 2 then
        match toks[1]!.toInt? with
        | some raw => s!"{clampD3d9LoopCount raw}"
        | none => "ERR"
      else "ERR"
    | "SH_CMP_FCMP" =>
      -- SH_CMP_FCMP <rawControl> -> <llvmFcmpCode>
      if toks.size == 2 then
        match toks[1]!.toNat? with
        | some ctrl => s!"{llvmFcmpCode (toLlvmFcmp (decodeD3dCmpCtrl ctrl))}"
        | none => "ERR"
      else "ERR"
    | "SKIN_PLAN" =>
      -- SKIN_PLAN <rawVb> <idxEn> <hasW> <hasI> -> <kindId> <wCount> <indexed>
      -- kindId: 0=disabled, 1=indexedRigid0Weight, 2=weighted
      if toks.size == 5 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat? with
        | some vb, some ie, some hw, some hi =>
          match resolveVertexBlendPlan vb (ie != 0) (hw != 0) (hi != 0) with
          | .disabled => "0 0 0"
          | .indexedRigid0Weight => "1 0 1"
          | .weighted wc ix => s!"2 {wc} {bool01 ix}"
        | _, _, _, _ => "ERR"
      else "ERR"
    | "SKIN_UPLOAD" =>
      -- SKIN_UPLOAD <rawVb> <idxEn> -> <count>
      if toks.size == 3 then
        match toks[1]!.toNat?, toks[2]!.toNat? with
        | some vb, some ie => s!"{blendMatrixUploadCount vb (ie != 0)}"
        | _, _ => "ERR"
      else "ERR"
    | "PT_SPRITE" =>
      -- PT_SPRITE <isPt> <en> -> <active01>
      if toks.size == 3 then
        match toks[1]!.toNat?, toks[2]!.toNat? with
        | some ip, some en => bool01 (pointSpriteActive (ip != 0) (en != 0))
        | _, _ => "ERR"
      else "ERR"
    | "PT_SCALE" =>
      -- PT_SCALE <preTrans> <en> -> <active01>
      if toks.size == 3 then
        match toks[1]!.toNat?, toks[2]!.toNat? with
        | some pt, some en => bool01 (pointScaleActive (pt != 0) (en != 0))
        | _, _ => "ERR"
      else "ERR"
    | "SCISSOR_CLAMP" =>
      -- SCISSOR_CLAMP <en> <l> <t> <r> <b> <rtW> <rtH> -> <x> <y> <w> <h>
      if toks.size == 8 then
        match toks[1]!.toNat?, toks[2]!.toInt?, toks[3]!.toInt?, toks[4]!.toInt?,
              toks[5]!.toInt?, toks[6]!.toNat?, toks[7]!.toNat? with
        | some en, some l, some t, some r, some b, some w, some h =>
          let sc := clampScissorRect (en != 0) { left := l, top := t, right := r, bottom := b } w h
          s!"{sc.x} {sc.y} {sc.width} {sc.height}"
        | _, _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "CLEAR_CLIP" =>
      -- CLEAR_CLIP <vpL> <vpT> <vpR> <vpB> <hasCr> <crL> <crT> <crR> <crB> <rtW> <rtH> -> <ok> <x> <y> <w> <h>
      if toks.size == 12 then
        match toks[1]!.toInt?, toks[2]!.toInt?, toks[3]!.toInt?, toks[4]!.toInt?,
              toks[5]!.toNat?, toks[6]!.toInt?, toks[7]!.toInt?, toks[8]!.toInt?,
              toks[9]!.toInt?, toks[10]!.toNat?, toks[11]!.toNat? with
        | some vl, some vt, some vr, some vb, some hc, some cl, some ct, some cr, some cb, some w, some h =>
          let optCr := if hc != 0 then some { left := cl, top := ct, right := cr, bottom := cb } else none
          match computeClearClipRect { left := vl, top := vt, right := vr, bottom := vb } optCr w h with
          | some sc => s!"1 {sc.x} {sc.y} {sc.width} {sc.height}"
          | none => "0 0 0 0 0"
        | _, _, _, _, _, _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "STRETCH_PATH" =>
      -- STRETCH_PATH <sD> <dD> <compat> <sW> <sH> <dW> <dH> <sRes> <dRes> <sSc> <dSc> -> <pathId>
      if toks.size == 12 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat?,
              toks[5]!.toNat?, toks[6]!.toNat?, toks[7]!.toNat?, toks[8]!.toNat?,
              toks[9]!.toNat?, toks[10]!.toNat?, toks[11]!.toNat? with
        | some sD, some dD, some cm, some sW, some sH, some dW, some dH, some sR, some dR, some sS, some dS =>
          match classifyStretchRectPath (sD != 0) (dD != 0) (cm != 0) sW sH dW dH (sR != 0) (dR != 0) sS dS with
          | .blitFastPath => "0"
          | .renderPassFallback => "1"
          | .invalid => "2"
        | _, _, _, _, _, _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "PP_VALID" =>
      -- PP_VALID <swap> <bbCnt> <interval> <msType> <msQual> <ext> -> <resCode>
      if toks.size == 7 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat?,
              toks[5]!.toNat?, toks[6]!.toNat? with
        | some sw, some bb, some iv, some mt, some mq, some ex =>
          match validatePresentParams
              { swapEffect := sw, backBufferCount := bb, presentationInterval := iv
              , multiSampleType := mt, multiSampleQuality := mq, extended := (ex != 0) } with
          | .ok => "0"
          | .invalidSwapEffect => "1"
          | .backBufferCountExceeded => "2"
          | .copySwapBackBufferLimit => "3"
          | .invalidPresentationInterval => "4"
          | .multisampleRequiresDiscard => "5"
          | .multisampleQualityWithoutType => "6"
        | _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "RESETEX_MODE" =>
      -- RESETEX_MODE <win> <hasM> <mSz> <expSz> <mW> <mH> <ppW> <ppH> -> <ok01>
      if toks.size == 9 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat?,
              toks[5]!.toNat?, toks[6]!.toNat?, toks[7]!.toNat?, toks[8]!.toNat? with
        | some win, some hm, some ms, some es, some mw, some mh, some pw, some ph =>
          bool01 (validateResetExMode (win != 0) (hm != 0) ms es mw mh pw ph)
        | _, _, _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "MAT_MULT_XFORM" =>
      -- MAT_MULT_XFORM <tx> <sx> -> <vOutX> <row3X> for cur=Translate(tx,0,0), arg=Scale3D(sx,sx,sx), v=(1,0,0,1)
      if toks.size == 3 then
        match toks[1]!.toInt?, toks[2]!.toInt? with
        | some tx, some sx =>
          let m := d3d9MultiplyTransform (matTranslate tx 0 0) (matScale3D sx sx sx)
          let v : Vec4 := fun i => match i.val with | 0 => 1 | 3 => 1 | _ => 0
          s!"{vecMulMat v m 0} {m 3 0}"
        | _, _ => "ERR"
      else "ERR"
    | "ALU_ADDR_ROUND" =>
      -- ALU_ADDR_ROUND <shaderMajor> -> <modeId: 0=Floor, 1=RoundNearest>
      if toks.size == 2 then
        match toks[1]!.toNat? with
        | some maj => s!"{(resolveAddressRoundMode maj).toNat}"
        | none => "ERR"
      else "ERR"
    | "ALU_POW_GUARD" =>
      -- ALU_POW_GUARD <rhsIsHalf01> <rhsIsNonZeroConst01> -> <needsGuard01>
      if toks.size == 3 then
        match toks[1]!.toNat?, toks[2]!.toNat? with
        | some h, some nz => bool01 (powExponentNeedsZeroGuard (h != 0) (nz != 0))
        | _, _ => "ERR"
      else "ERR"
    | "RES_MIP_CNT" =>
      -- RES_MIP_CNT <levels> <usage> <w> <h> <d> -> <fullMax> <seeded> <valid01>
      if toks.size == 6 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat?, toks[5]!.toNat? with
        | some lv, some us, some w, some h, some d =>
          let mn := min w (min h d)
          let mx := max w (max h d)
          s!"{fullMipLevelCount mx} {seedTextureLevelCount lv us w h d} {bool01 (validateTextureLevels mn mx lv)}"
        | _, _, _, _, _ => "ERR"
      else "ERR"
    | "RES_AUTOGEN" =>
      -- RES_AUTOGEN <usage> <pool> <levels> <isVol01> -> <valid01>
      if toks.size == 5 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat? with
        | some us, some pl, some lv, some iv => bool01 (validateAutogenTexture us pl lv (iv != 0))
        | _, _, _, _ => "ERR"
      else "ERR"
    | "RES_POOL_USAGE" =>
      -- RES_POOL_USAGE <kindId> <ext01> <pool> <usage> -> <valid01>
      if toks.size == 5 then
        match toks[1]!.toNat? >>= ResourceKind.ofNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat? with
        | some k, some ex, some pl, some us => bool01 (validateResourcePoolAndUsage k (ex != 0) pl us)
        | _, _, _, _ => "ERR"
      else "ERR"
    | "RES_SHARED" =>
      -- RES_SHARED <kindId> <ext01> <hasH01> <pool> <levels> -> <statusId>
      if toks.size == 6 then
        match toks[1]!.toNat? >>= ResourceKind.ofNat?, toks[2]!.toNat?, toks[3]!.toNat?,
              toks[4]!.toNat?, toks[5]!.toNat? with
        | some k, some ex, some hh, some pl, some lv =>
          s!"{(validateSharedHandle k (ex != 0) (hh != 0) pl lv).toNat}"
        | _, _, _, _, _ => "ERR"
      else "ERR"
    | "BLEND_KEY" =>
      -- BLEND_KEY <fmt> <bl> <sep> <rOp> <aOp> <sR> <dR> <sA> <dA> <wm> -> <fmt> <bl> <rOp> <aOp> <sR> <dR> <sA> <dA> <wm>
      if toks.size == 11 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat?, toks[5]!.toNat?,
              toks[6]!.toNat?, toks[7]!.toNat?, toks[8]!.toNat?, toks[9]!.toNat?, toks[10]!.toNat? with
        | some fmt, some bl, some sep, some ro, some ao, some sr, some dr, some sa, some da, some wm =>
          let k := resolveBlendKey fmt (bl != 0) (sep != 0) ro ao sr dr sa da wm
          s!"{k.pixelFormat} {bool01 k.blendEnabled} {k.rgbOp} {k.alphaOp} {k.srcRgb} {k.dstRgb} {k.srcAlpha} {k.dstAlpha} {k.colorWriteMask}"
        | _, _, _, _, _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "MS_MASK_A2C" =>
      -- MS_MASK_A2C <sampleCnt> <rawMask> <tessY> <ptSize> -> <msActive01> <a2c01>
      if toks.size == 5 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat? with
        | some sc, some rm, some ty, some ps =>
          s!"{bool01 (multisampleMaskActive sc rm)} {bool01 (alphaToCoverageEnabled ty ps)}"
        | _, _, _, _ => "ERR"
      else "ERR"
    | "DRAW_BOUNDS" =>
      -- DRAW_BOUNDS <prims> <first> <ibBytes> <wide01> <indexed01> <bvInt> <s0Freq> -> <fit01> <instCnt> <stageIn01>
      if toks.size == 8 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat?,
              toks[5]!.toNat?, toks[6]!.toInt?, toks[7]!.toNat? with
        | some pr, some fi, some ib, some wd, some ix, some bv, some fr =>
          s!"{bool01 (indexedTrianglesFit pr fi ib (wd != 0))} {resolveDrawInstanceCount (ix != 0) fr} {bool01 (stageInAllowedForDraw (ix != 0) bv fr)}"
        | _, _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "DEV_LIFE" =>
      -- DEV_LIFE <isEx01> <phaseId> <occ01> <inScene01> <isBegin01> <poolDefCnt>
      --   -> <coopId> <stateId> <sceneHrId> <nextInScene01> <poolBlocked01> <failNotReset01>
      if toks.size == 7 then
        match toks[1]!.toNat?, toks[2]!.toNat? >>= DevicePhase.ofNat?, toks[3]!.toNat?,
              toks[4]!.toNat?, toks[5]!.toNat?, toks[6]!.toNat? with
        | some ex, some ph, some oc, some ins, some isb, some pdc =>
          let isEx := ex != 0
          let coop := queryCooperativeLevel isEx ph
          let st := queryCheckDeviceState ph (oc != 0)
          let (shr, nins) := stepSceneToggle isEx ph (ins != 0) (isb != 0)
          let pblk := resetPoolDefaultBlocked isEx pdc
          let fnr := resetFailureEntersNotReset isEx
          s!"{coop.toNat} {st.toNat} {shr.toNat} {bool01 nins} {bool01 pblk} {bool01 fnr}"
        | _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "QRY_API" =>
      -- QRY_API <rawType> <phaseId> <issueFlags> <pDataNull01> <size> <getFlags> <gpuReady01>
      --   -> <dataSize> <issueOutId> <nextPhaseId> <getOutId> <copyBytes>
      if toks.size == 8 then
        match toks[1]!.toNat?, toks[2]!.toNat? >>= QueryApiPhase.ofNat?, toks[3]!.toNat?,
              toks[4]!.toNat?, toks[5]!.toNat?, toks[6]!.toNat?, toks[7]!.toNat? with
        | some qt, some ph, some ifl, some pdn, some sz, some gfl, some gr =>
          let dsz := queryDataSize qt
          let (iout, nph) := stepQueryApi qt ph ifl
          let (gout, cpy) := classifyQueryGetData ph (pdn != 0) sz dsz gfl (gr != 0)
          s!"{dsz} {iout.toNat} {nph.toNat} {gout.toNat} {cpy}"
        | _, _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "FAC_CAPS" =>
      -- FAC_CAPS <adapter> <cnt> <devType> <aFmt> <bFmt> <win01> <rtFmt> <dsFmt> <sm>
      --   -> <gateId> <devTypeId> <dsMatchId> <convId> <vsVer> <psVer> <vs20> <ps20>
      if toks.size == 10 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat?,
              toks[5]!.toNat?, toks[6]!.toNat?, toks[7]!.toNat?, toks[8]!.toNat?,
              toks[9]!.toNat? with
        | some ad, some cnt, some dt, some af, some bf, some wn, some rt, some ds, some sm =>
          let g := validateFactoryAdapterAndDevType ad cnt dt
          let cdt := checkDeviceTypePair ad cnt dt af bf (wn != 0)
          let cds := checkDepthStencilMatch ad cnt dt rt ds
          let ccv := checkFormatConversion ad cnt dt af bf
          let caps := resolveShaderModelCaps sm
          s!"{g.toNat} {cdt.toNat} {cds.toNat} {ccv.toNat} {caps.vsVersion} {caps.psVersion} {bool01 caps.supportsVs20} {bool01 caps.supportsPs20}"
        | _, _, _, _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "D3DBC_TEX" =>
      -- D3DBC_TEX <hdrTok> <isVs01> <sKind> <proj01> <dimId> <isPx01> <opId> <major> <ctrl>
      --   -> <hdrOk01> <doProj01> <lanes> <stageOk01> <ctrlKindOr255> <dsxPol> <dsyPol>
      if toks.size == 10 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat? >>= SampleKind.ofNat?,
              toks[4]!.toNat?, toks[5]!.toNat? >>= TexDim.ofNat?, toks[6]!.toNat?,
              toks[7]!.toNat? >>= TexOpKind.ofNat?, toks[8]!.toNat?, toks[9]!.toNat? with
        | some hdr, some vs, some sk, some prj, some dm, some px, some opk, some maj, some ctl =>
          let hdrOk := validateD3dbcVersionHeader hdr (vs != 0)
          let doProj := shouldProjectTextureCoord sk (prj != 0) dm
          let lanes := sampleCoordLaneCount dm
          let stOk := stageAllowsTexOp (px != 0) opk
          let cKind := match resolveTexControls maj ctl with
            | some k => k.toNat
            | none => 255
          s!"{bool01 hdrOk} {bool01 doProj} {lanes} {bool01 stOk} {cKind} {mslDerivativePolarity.1} {airDerivativePolarity.2}"
        | _, _, _, _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "TEX_HEAP_PRES" =>
      -- TEX_HEAP_PRES <curU> <reqU> <appInt> <ovInt> <dv01> <lds01> <hl01> <fp> <pool> <usage> <live> <lSeq> <cSeq>
      --   -> <promMask> <effInt> <modeTag> <texFamOr255> <bufFamOr255> <reclaim01>
      if toks.size == 14 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat? >>= AppPresentInterval.ofNat?,
              toks[4]!.toInt?, toks[5]!.toNat?, toks[6]!.toNat?, toks[7]!.toNat?,
              toks[8]!.toNat?, toks[9]!.toNat?, toks[10]!.toNat?,
              toks[11]!.toNat?, toks[12]!.toNat?, toks[13]!.toNat? with
        | some cu, some ru, some ai, some ov, some dv, some lds, some hl,
          some fp, some pl, some us, some lv, some ls, some cs =>
          let pm := (promoteUsage (TextureUsageBits.ofMask cu) (TextureUsageBits.ofMask ru)).toMask
          let eff := resolveEffectivePresentInterval ai ov (dv != 0)
          let pmMode := resolvePresentPacingMode ai ov (dv != 0) (lds != 0) (hl != 0)
          let tf := match classifyTextureHeap fp pl us with | some f => f.toNat | none => 255
          let bf := match classifyBufferHeap fp pl us with | some f => f.toNat | none => 255
          let rc := heapEligibleForReclaim lv ls cs
          s!"{pm} {eff} {pmMode.tagNat} {tf} {bf} {bool01 rc}"
        | _, _, _, _, _, _, _, _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "WSI_LIFE" =>
      -- WSI_LIFE <ux01> <ow01> <es01> <lg01> <ul01> <hl01> <prot> <hwnd> <sTok> <lTok> <dc01> <q01> <ra01> <claims>
      --   -> <adapterId> <curProt> <adopt01> <restore01> <canRel01> <clValid01> <clRem> <clRelHost01>
      if toks.size == 15 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat?,
              toks[5]!.toNat?, toks[6]!.toNat?, toks[7]!.toNat?, toks[8]!.toNat?,
              toks[9]!.toNat?, toks[10]!.toNat?, toks[11]!.toNat?, toks[12]!.toNat?,
              toks[13]!.toNat?, toks[14]!.toNat? with
        | some ux, some ow, some es, some lg, some ul, some hl,
          some pr, some hw, some st, some lt, some dc, some q, some ra, some cl =>
          let ad := selectWsiAdapter ⟨ux != 0, ow != 0, es != 0, lg != 0, ul != 0⟩ (hl != 0)
          let cp := selectCurrentSurfaceProtocol (es != 0) (lg != 0)
          let adOk := validWsiAdoptionCandidate pr hw st lt (ra != 0)
          let rsOk := validWsiPresenterRestore pr hw lt
          let relOk := canAttemptWsiWineRelease pr st (dc != 0) (q != 0) (ra != 0)
          let (cv, crem, crh) := releaseLegacyHostViewClaim cl
          s!"{ad.toNat} {cp} {bool01 adOk} {bool01 rsOk} {bool01 relOk} {bool01 cv} {crem} {bool01 crh}"
        | _, _, _, _, _, _, _, _, _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "CFG_PREC" =>
      -- CFG_PREC <keyStr> <piInt> <fps> <lat> <sm> <biHas> <biV> <cgHas> <cgV> <caHas> <caV> <inHas> <inV> <evHas> <evV>
      --   -> <nsId> <acc01> <piOk01> <fpsOk01> <latOk01> <smOk01> <resolved>
      if toks.size == 16 then
        let keyStr := toks[1]!
        match toks[2]!.toInt?, toks[3]!.toNat?, toks[4]!.toNat?, toks[5]!.toNat?,
              toks[6]!.toNat?, toks[7]!.toNat?, toks[8]!.toNat?, toks[9]!.toNat?,
              toks[10]!.toNat?, toks[11]!.toNat?, toks[12]!.toNat?, toks[13]!.toNat?,
              toks[14]!.toNat?, toks[15]!.toNat? with
        | some pi, some fps, some lat, some sm,
          some bh, some bv, some gh, some gv, some ah, some av, some ih, some iv, some eh, some ev =>
          let ns := classifyKeyNamespace keyStr
          let acc := isAcceptedNamespace ns
          let optOf (h v : Nat) : Option Nat := if h != 0 then some v else none
          let res := resolveFiveTiers (fun _ : Unit => 99)
            (fun _ => optOf bh bv) (fun _ => optOf gh gv) (fun _ => optOf ah av)
            (fun _ => optOf ih iv) (fun _ => optOf eh ev) ()
          s!"{ns.toNat} {bool01 acc} {bool01 (validatePresentInterval pi).isSome} {bool01 (validateMaxFrameRate fps).isSome} {bool01 (validateMaxFrameLatency lat).isSome} {bool01 (validateShaderModel sm).isSome} {res}"
        | _, _, _, _, _, _, _, _, _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "PSO_ARCH_CACHE" =>
      -- PSO_ARCH_CACHE <flagMask13> <air01> <eEp> <cEp> <eH> <cH> <dirty01>
      --   -> <archElig01> <archNs> <snapValid01>
      if toks.size == 8 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat?,
              toks[5]!.toNat?, toks[6]!.toNat?, toks[7]!.toNat? with
        | some fm, some air, some eEp, some cEp, some eH, some cH, some drt =>
          let fl : DebugEnvFlags :=
            { trimUnusedVaryings := (fm &&& 1) != 0
            , forceFullscreenVertex := (fm &&& 2) != 0
            , flipTranslatedVertexY := (fm &&& 4) != 0
            , forceFragmentShaderColor := (fm &&& 8) != 0
            , disableAlphaTest := (fm &&& 16) != 0
            , disableFog := (fm &&& 32) != 0
            , forceTextureWhite := (fm &&& 64) != 0
            , forceSampledDepthWhite := (fm &&& 128) != 0
            , hasFragmentMode := (fm &&& 256) != 0
            , forcePixelVFlip := (fm &&& 512) != 0
            , debugFfpUv := (fm &&& 1024) != 0
            , debugFfpTexture := (fm &&& 2048) != 0
            , debugFfpAlpha := (fm &&& 4096) != 0
            }
          let elig := isProductionArchiveEligible fl (air != 0)
          let ns := archiveBackendNamespace (air != 0)
          let sv := snapshotCacheEntryValid eEp cEp eH cH (drt != 0)
          s!"{bool01 elig} {ns} {bool01 sv}"
        | _, _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "COM_VRAM" =>
      -- COM_VRAM <packed> <actId> <pool> <imp01> <mib> <usedBytes>
      --   -> <next> <ext> <acqP01> <relP01> <dest01> <val01> <pdDelta> <availBytes>
      if toks.size == 7 then
        match toks[1]!.toNat?, toks[2]!.toNat? >>= CachedComAction.ofNat?, toks[3]!.toNat?,
              toks[4]!.toNat?, toks[5]!.toNat?, toks[6]!.toNat? with
        | some pk, some act, some pl, some imp, some mib, some ub =>
          let tr := planCachedComTransition pk act
          let pd := poolDefaultResetContribution pl (imp != 0)
          let av := computeAvailableTextureMem mib ub
          s!"{tr.next} {tr.externalRefs} {bool01 tr.acquireParents} {bool01 tr.releaseParents} {bool01 tr.destroy} {bool01 tr.valid} {pd} {av}"
        | _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "FLAT_CODEC" =>
      -- FLAT_CODEC <op> <pBytes> <remBytes> <curB> <capB> <fe> <le> <fs> <ls>
      --   -> <frameBytes> <hdrOk01> <wrap01> <prodImp01>
      if toks.size == 10 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat?,
              toks[5]!.toNat?, toks[6]!.toNat?, toks[7]!.toNat?, toks[8]!.toNat?,
              toks[9]!.toNat? with
        | some op, some pb, some rb, some cb, some cap, some fe, some le, some fs, some ls =>
          let fb := totalFrameBytes pb
          let hOk := isValidOpcode op && pb % 4 == 0 && fb ≤ rb
          let wr := ringTailNeedsWrap cb fb cap
          let pi := producerIdentityImportable fe le fs ls
          s!"{fb} {bool01 hOk} {bool01 wr} {bool01 pi}"
        | _, _, _, _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "CROSS_REFINE" =>
      -- CROSS_REFINE <upKind> <adm01> <pol> <more01> <pb01> <subCbs> <recs> <cap>
      --   -> <clrS0> <clrIb> <split01> <repIdx01>
      if toks.size == 9 then
        match toks[1]!.toNat? >>= UpDrawKind.ofNat?, toks[2]!.toNat?,
              toks[3]!.toNat? >>= MidChunkPolicy.ofNat?, toks[4]!.toNat?,
              toks[5]!.toNat?, toks[6]!.toNat?, toks[7]!.toNat?, toks[8]!.toNat? with
        | some uk, some adm, some pol, some mr, some pb, some sub, some rec, some cap =>
          let cs0 := upPostDrawClearsStream0 uk (adm != 0)
          let cib := upPostDrawClearsIndexBuffer uk (adm != 0)
          let spl := shouldSplitSubCb pol (mr != 0) (pb != 0) sub rec cap
          let rep := repeatIndexedAllowedForPolicy pol
          s!"{bool01 cs0} {bool01 cib} {bool01 spl} {bool01 rep}"
        | _, _, _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "TRACE_HR" =>
      -- TRACE_HR <tsA> <tsB> <unc> <refCnt> <liveOwn01> <rawHr>
      --   -> <causal01> <evict01> <statusId> <roundHr> <succ01>
      if toks.size == 7 then
        match toks[1]!.toInt?, toks[2]!.toInt?, toks[3]!.toInt?,
              toks[4]!.toNat?, toks[5]!.toNat?, toks[6]!.toNat? with
        | some ta, some tb, some un, some rc, some lo, some rhr =>
          let ca := checkCausalBracket ta tb un
          let ev := canEvictArtifact ⟨0, rc, lo != 0, false⟩
          let st := decodeBridgeHresult rhr
          let hr := statusToHresult st
          let ok := hresultSucceeded hr
          s!"{bool01 ca} {bool01 ev} {st.toNat} {hr} {bool01 ok}"
        | _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "TBDR_PASS" =>
      -- TBDR_PASS <rects> <scEn01> <scCov01> <vpCov01> <req> <back> <open01> <pres01> <sameDs01> <reason> <hasPend01> <presAtt01> <hzEp> <wtEp> <isW01>
      --   -> <coalesce01> <discardMask> <flush01> <wait01> <vis01>
      if toks.size == 16 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat?,
              toks[5]!.toNat?, toks[6]!.toNat?, toks[7]!.toNat?, toks[8]!.toNat?,
              toks[9]!.toNat?, toks[10]!.toNat? >>= PendingClearFlushReason.ofNat?,
              toks[11]!.toNat?, toks[12]!.toNat?, toks[13]!.toNat?, toks[14]!.toNat?,
              toks[15]!.toNat? with
        | some rects, some scEn, some scCov, some vpCov, some req, some back,
          some act, some pres, some sameDs, some rsn, some hasP, some presA,
          some hz, some wt, some isW =>
          let co := canCoalescePendingClear rects (scEn != 0) (scCov != 0) (vpCov != 0)
                      req back (act != 0) (pres != 0)
          let dm := computePassCloseDiscardAspects (sameDs != 0) (vpCov != 0) (scEn != 0)
                      (scCov != 0) (pres != 0) req back rects
          let fl := mustFlushPendingClearBefore rsn (hasP != 0) (presA != 0)
          let br := decideTbdrBarrierSync hz wt (isW != 0)
          s!"{bool01 co} {dm} {bool01 fl} {bool01 br.waitNeeded} {bool01 br.needsDeviceVisibility}"
        | _, _, _, _, _, _, _, _, _, _, _, _, _, _, _ => "ERR"
      else "ERR"
    | _ => "ERR"

def main : IO Unit := do
  let stdin ← IO.getStdin
  let stdout ← IO.getStdout
  let content ← stdin.readToEnd
  for line in content.splitOn "\n" do
    let resp := handleLine line
    if !resp.isEmpty then
      stdout.putStrLn resp
  stdout.flush
