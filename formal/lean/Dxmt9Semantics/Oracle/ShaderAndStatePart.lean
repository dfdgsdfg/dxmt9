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

def handleShaderAndStatePart? (toks : Array String) : Option String :=
  let res : String :=
    match toks[0]! with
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
      -- AIR_PIXEL_FLAGS <useFc> <fcFog> <alpha> <fog> <sA> <sF> <lod> <bank> <ms> <fw> <fdw> <ps> [flat]
      if toks.size == 13 || toks.size == 14 then
        let flat := if toks.size == 14 then toks[13]!.toNat? else some 0
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat?,
              toks[5]!.toNat?, toks[6]!.toNat?, toks[7]!.toNat?, toks[8]!.toNat?,
              toks[9]!.toNat?, toks[10]!.toNat?, toks[11]!.toNat?, toks[12]!.toNat?, flat with
        | some a, some b, some c, some d, some e, some f,
          some g, some h, some i, some j, some k, some l, some m =>
          s!"{encodePixelAirFlagBits (a != 0) (b != 0) (c != 0) (d != 0) (e != 0) (f != 0) (g != 0) (h != 0) (i != 0) (j != 0) (k != 0) (l != 0) (m != 0)}"
        | _, _, _, _, _, _, _, _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "FFP_MAT_SRC" =>
      -- FFP_MAT_SRC <colorVertex01> <rawSrc> -> <srcId>
      if toks.size == 3 then
        match toks[1]!.toNat?, toks[2]!.toNat? with
        | some cv, some rs =>
          s!"{materialSourceToNat (resolveMaterialSource (cv != 0) rs)}"
        | _, _ => "ERR"
      else "ERR"
    | "FFP_MAT_SRC_LAYOUT" =>
      -- FFP_MAT_SRC_LAYOUT <colorVertex01> <hasDiff01> <hasSpec01> <rawSrc> -> <srcId>
      if toks.size == 5 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat? with
        | some cv, some hd, some hs, some rs =>
          s!"{materialSourceToNat (resolveMaterialSourceForLayout (cv != 0) (hd != 0) (hs != 0) rs)}"
        | _, _, _, _ => "ERR"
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
    | "FFP_FOG_SRC" =>
      -- FFP_FOG_SRC <fogEn01> <tableMode> <vertexMode> <preTrans01> <orthoOrUnset01> -> <mode> <source>
      if toks.size == 6 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?,
              toks[4]!.toNat?, toks[5]!.toNat? with
        | some en, some tm, some vm, some pt, some oo =>
          let sel := resolveFfpFogSelection (en != 0) tm vm
          let src := resolveFfpFogSourceWithProj (en != 0) tm vm (pt != 0) (oo != 0)
          s!"{ffpFogSelectionModeNat sel} {src}"
        | _, _, _, _, _ => "ERR"
      else "ERR"
    | "FFP_LINEAR_FOG" =>
      -- FFP_LINEAR_FOG <dN> <dD> <sN> <sD> <eN> <eD> -> <outN> <outD>
      if toks.size == 7 then
        match toks[1]!.toInt?, toks[2]!.toNat?, toks[3]!.toInt?, toks[4]!.toNat?,
              toks[5]!.toInt?, toks[6]!.toNat? with
        | some dN, some dD, some sN, some sD, some eN, some eD =>
          if hd : dD > 0 then
            if hs : sD > 0 then
              if he : eD > 0 then
                let eps : RatQ := RatQ.mk 1 1000000 (by decide)
                let q := evalLinearFogWithEps (RatQ.mk dN dD hd) (RatQ.mk sN sD hs)
                           (RatQ.mk eN eD he) eps
                s!"{q.num} {q.den}"
              else "ERR"
            else "ERR"
          else "ERR"
        | _, _, _, _, _, _ => "ERR"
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
      -- CLEAR_CLIP <vpL> <vpT> <vpR> <vpB> <hasCr> <crL> <crT> <crR> <crB> <scEn> <scL> <scT> <scR> <scB> <rtW> <rtH> -> <ok> <x> <y> <w> <h>
      if toks.size == 17 then
        match toks[1]!.toInt?, toks[2]!.toInt?, toks[3]!.toInt?, toks[4]!.toInt?,
              toks[5]!.toNat?, toks[6]!.toInt?, toks[7]!.toInt?, toks[8]!.toInt?,
              toks[9]!.toInt?, toks[10]!.toNat?, toks[11]!.toInt?, toks[12]!.toInt?,
              toks[13]!.toInt?, toks[14]!.toInt?, toks[15]!.toNat?, toks[16]!.toNat? with
        | some vl, some vt, some vr, some vb, some hc, some cl, some ct, some cr, some cb,
          some se, some sl, some st, some sr, some sb, some w, some h =>
          let optCr := if hc != 0 then some { left := cl, top := ct, right := cr, bottom := cb } else none
          let optSc := if se != 0 then some { left := sl, top := st, right := sr, bottom := sb } else none
          match computeClearClipRect { left := vl, top := vt, right := vr, bottom := vb } optCr optSc w h with
          | some sc => s!"1 {sc.x} {sc.y} {sc.width} {sc.height}"
          | none => "0 0 0 0 0"
        | _, _, _, _, _, _, _, _, _, _, _, _, _, _, _, _ => "ERR"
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
    | _ => "__DXMT9_UNHANDLED__"
  if res == "__DXMT9_UNHANDLED__" then none else some res

end Dxmt9Semantics.Oracle
