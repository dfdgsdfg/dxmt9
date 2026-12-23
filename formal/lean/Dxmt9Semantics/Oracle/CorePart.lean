import Dxmt9Semantics
import Dxmt9Semantics.Oracle.Common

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

def handleCorePart? (toks : Array String) : Option String :=
  let res : String :=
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
    | "SURFACE_LOCK_DISCARD" =>
      -- SURFACE_LOCK_DISCARD <d> <r> <n> <p> <dyn> <full> -> <reject01> <clearDiscard01>
      if toks.size == 7 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat?,
              toks[5]!.toNat?, toks[6]!.toNat? with
        | some d, some r, some n, some p, some dyn, some full =>
          let pol := semD3d9SurfaceLockDiscardPolicy (d != 0) (r != 0) (n != 0)
            (p != 0) (dyn != 0) (full != 0)
          s!"{bool01 pol.rejectInvalidCall} {bool01 pol.clearDiscard}"
        | _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "BUFFER_LOCK_SANITIZE" =>
      -- BUFFER_LOCK_SANITIZE <d> <r> <n> <w> <p> <dyn> <allow> -> <clearMask>
      if toks.size == 8 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat?,
              toks[5]!.toNat?, toks[6]!.toNat?, toks[7]!.toNat? with
        | some d, some r, some n, some w, some p, some dyn, some allow =>
          let pol := semD3d9BufferLockSanitizePolicy (d != 0) (r != 0) (n != 0)
            (w != 0) (p != 0) (dyn != 0) (allow != 0)
          s!"{pol.clearMask}"
        | _, _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "DEFAULT_TEX_LOCK" =>
      -- DEFAULT_TEX_LOCK <ex> <def> <dyn> -> <allowed01>
      if toks.size == 4 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat? with
        | some ex, some defP, some dyn =>
          s!"{bool01 (semD3d9DefaultPoolTextureLockAllowed (ex != 0) (defP != 0) (dyn != 0))}"
        | _, _, _ => "ERR"
      else "ERR"
    | "RT_DS_BIND" =>
      -- RT_DS_BIND <isDs> <idx> <hasSurf> <pool> <usage> -> <valid01>
      if toks.size == 6 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?,
              toks[4]!.toNat?, toks[5]!.toNat? with
        | some isDs, some idx, some hasSurf, some pool, some usage =>
          let ok :=
            if isDs != 0 then validateDepthStencilBind (hasSurf != 0) pool usage
            else validateRenderTargetBind idx (hasSurf != 0) pool usage
          s!"{bool01 ok}"
        | _, _, _, _, _ => "ERR"
      else "ERR"
    | "MAX_FRAME_LATENCY" =>
      -- MAX_FRAME_LATENCY <req> -> <valid01> <normalized>
      if toks.size == 2 then
        match toks[1]!.toNat? with
        | some req =>
          match normalizeMaxFrameLatency req with
          | some v => s!"1 {v}"
          | none => "0 0"
        | none => "ERR"
      else "ERR"
    | "EXTRA_FRONTBUFFER" =>
      -- EXTRA_FRONTBUFFER <swapEffect> <count> <extra01> -> <effectiveCount>
      if toks.size == 4 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat? with
        | some se, some cnt, some extra =>
          s!"{effectiveBackBufferCountWithExtraFrontbuffer se cnt (extra != 0)}"
        | _, _, _ => "ERR"
      else "ERR"
    | "D3D_DEPTH_STENCIL_FMT" =>
      -- D3D_DEPTH_STENCIL_FMT <d3dFmt> -> <isDepth01> <hasStencil01>
      if toks.size == 2 then
        match toks[1]!.toNat? with
        | some f => s!"{bool01 (isDepthStencilD3dFormat f)} {bool01 (hasStencilD3dFormat f)}"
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
    | "SB_CAPTURE_APPLY" =>
      -- SB_CAPTURE_APPLY <dispNat> <key> <capturedVal> <mutatedVal> -> <restoredVal> <tracked01>
      if toks.size == 5 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat? with
        | some dispNat, some k, some capVal, some mutVal =>
          let disp := dispositionFromD3dType dispNat
          let mask := renderStateSelected disp
          let restored := applyState (captureState mask (fun _ => capVal)) (fun _ => mutVal) k
          s!"{restored} {bool01 (mask k)}"
        | _, _, _, _ => "ERR"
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
    | _ => "__DXMT9_UNHANDLED__"
  if res == "__DXMT9_UNHANDLED__" then none else some res

end Dxmt9Semantics.Oracle
