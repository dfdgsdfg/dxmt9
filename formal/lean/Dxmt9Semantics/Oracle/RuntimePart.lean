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

def handleRuntimePart? (toks : Array String) : Option String :=
  let res : String :=
    match toks[0]! with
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
          let cp := selectCurrentSurfaceProtocol (es != 0) (lg != 0) (ow != 0)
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
    | "TRACE_TRIG" =>
      -- TRACE_TRIG <refreshHz> <obs> <thr> <mode> <cbNs> <fires> <maxF> <nowNs> <lastNs> <coolMs> <matched01> <prevStr> <consec> <hasLast01> <lastOrd> <curOrd>
      --   -> <budgetNs> <cmp01> <ratio01> <canFire01> <nextStr> <nextHitchStr> <shouldFire01>
      if toks.size == 17 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat?,
              toks[5]!.toNat?, toks[6]!.toNat?, toks[7]!.toNat?, toks[8]!.toNat?,
              toks[9]!.toNat?, toks[10]!.toNat?, toks[11]!.toNat?, toks[12]!.toNat?,
              toks[13]!.toNat?, toks[14]!.toNat?, toks[15]!.toNat?, toks[16]!.toNat? with
        | some hz, some obs, some thr, some mode, some cbNs, some fires, some maxF,
          some nowNs, some lastNs, some coolMs, some matched, some prevStr, some consec,
          some hasLast, some lastOrd, some curOrd =>
          let bNs := triggerRefreshBudgetNs hz
          let cmp := triggerCompareValue obs thr mode
          let rat := triggerCompareRefreshBudgetRatio cbNs bNs thr
          let cf := triggerCanFireNow fires maxF nowNs lastNs coolMs
          let ns := triggerNextStreak (matched != 0) prevStr
          let nhs := triggerNextHitchStreak (hasLast != 0) lastOrd curOrd prevStr
          let sf := triggerShouldFireOnStreak ns consec
          s!"{bNs} {bool01 cmp} {bool01 rat} {bool01 cf} {ns} {nhs} {bool01 sf}"
        | _, _, _, _, _, _, _, _, _, _, _, _, _, _, _, _ => "ERR"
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
    | "OPT_SAMPLE_EX" =>
      -- OPT_SAMPLE_EX <isPx01> <major> <hasAbi01> <declTt> <mayCmp01> <needsW01>
      --   -> <effIs3d01> <coordMask> <derivMask>
      if toks.size == 7 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?,
              toks[4]!.toNat?, toks[5]!.toNat?, toks[6]!.toNat? with
        | some px, some maj, some abi, some tt, some cmp, some nw =>
          let is3d := effectiveSampleTexIs3d (px != 0) maj (abi != 0) tt
          let cm := sampleTexDemandedCoordMaskEx (px != 0) maj (abi != 0) tt (cmp != 0) (nw != 0)
          let dm := sampleTexDemandedDerivMaskEx (px != 0) maj (abi != 0) tt
          s!"{bool01 is3d} {cm} {dm}"
        | _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "SM_EXPP_OUTSAT" =>
      -- SM_EXPP_OUTSAT <isVs01> <major> <semOrd> -> <exppModeId> <sat01>
      if toks.size == 4 then
        match toks[1]!.toNat?, toks[2]!.toNat?,
              toks[3]!.toNat? >>= ShaderOutputSemantic.ofNat? with
        | some vs, some maj, some sem =>
          let mode := resolveExppLoweringMode maj
          let sat := shouldSaturateShaderOutput (vs != 0) maj sem
          s!"{mode.toNat} {bool01 sat}"
        | _, _, _ => "ERR"
      else "ERR"
    | "D3DBC_FRAME" =>
      -- D3DBC_FRAME <opcode> <isVs01> <major> <minor> <instLen> <opIdx>
      --   -> <fixedOr255> <legacyOr255> <logicalOr255> <streamSkip> <hasRel01> <isReg01>
      if toks.size == 7 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?,
              toks[4]!.toNat?, toks[5]!.toNat?, toks[6]!.toNat? with
        | some op, some vs, some maj, some min, some ilen, some oidx =>
          let f := (d3dbcFixedOperandCount op).getD 255
          let l := (d3dbcLegacyPixelOperandCount op (vs != 0) maj min).getD 255
          let r := (d3dbcResolveLogicalOperandCount op (vs != 0) maj min ilen).getD 255
          let s := d3dbcResolveStreamSkipWords op (vs != 0) maj min ilen
          let hr := d3dbcHasExplicitRelAddrToken maj
          let ir := d3dbcOperandIsRegister op oidx
          s!"{f} {l} {r} {s} {bool01 hr} {bool01 ir}"
        | _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "D3DBC_LOWER" =>
      -- D3DBC_LOWER <tok> <op> <isVs01> <maj> <min> <rawType> <ctrl> <rawMask> <regKind> <regIdx>
      --   -> <rtype> <ridx> <swz0> <swz1> <swz2> <swz3> <smod> <dmod> <wmask> <rel01> <bcast01>
      --      <ver01> <kindOrd> <wf01> <ssawf01> <mrows> <mdot> <tex01> <legtex01> <dcltt> <cmpop> <effm>
      if toks.size == 11 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat?, toks[5]!.toNat?,
              toks[6]!.toNat?, toks[7]!.toNat?, toks[8]!.toNat?, toks[9]!.toNat?, toks[10]!.toNat? with
        | some tok, some op, some vs, some maj, some min,
          some rt, some ctrl, some rmask, some rk, some ri =>
          s!"{d3dbcDecodeRegisterType tok} {d3dbcDecodeRegisterIndex tok} " ++
          s!"{d3dbcDecodeSwizzleLane tok 0} {d3dbcDecodeSwizzleLane tok 1} " ++
          s!"{d3dbcDecodeSwizzleLane tok 2} {d3dbcDecodeSwizzleLane tok 3} " ++
          s!"{d3dbcDecodeSourceModifier tok} {d3dbcDecodeDestModifier tok} " ++
          s!"{d3dbcDecodeWriteMask tok} {bool01 (d3dbcHasRelAddrBit tok)} " ++
          s!"{bool01 (d3dbcIsScalarBroadcastSwizzle tok)} " ++
          s!"{bool01 (d3dbcDecodeVersionSupported (vs != 0) maj min)} " ++
          s!"{d3dbcDecodeRegisterKindOrd rt (vs != 0)} " ++
          s!"{bool01 (d3dbcOpcodeWritesFirstOperand op)} " ++
          s!"{bool01 (d3dbcSsaOpcodeWritesFirstOperand op)} " ++
          s!"{d3dbcMatrixConstantRows op} {d3dbcMatrixDotLanes op} " ++
          s!"{bool01 (d3dbcIsTextureSampleOpcode op)} {bool01 (d3dbcIsLegacyTextureSampleOpcode op)} " ++
          s!"{d3dbcDecodeDclTextureTypeOrd tok} {d3dbcCompareControlToBinOpOrd ctrl} " ++
          s!"{d3dbcResolveEffectiveWriteMask rmask rk ri}"
        | _, _, _, _, _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "SC_PRESENT_ROUTE" =>
      -- SC_PRESENT_ROUTE <isPrim01> <hasRec01> <hasDirty01> <hasBb0> -> <routeId>
      if toks.size == 5 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat? with
        | some pr, some rec, some drt, some bb0 =>
          let rt := resolveSwapChainPresentRoute (pr != 0) (rec != 0) (drt != 0) (bb0 != 0)
          s!"{rt.toNat}"
        | _, _, _, _ => "ERR"
      else "ERR"
    | "COM_SUBRES" =>
      -- COM_SUBRES <hasCont01> <isTex01> <pool>
      --   -> <kind> <del01> <devRef01> <trackPd01>
      if toks.size == 4 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat? with
        | some hc, some it, some pl =>
          let k := classifySurfaceComOwnership (hc != 0) (it != 0)
          s!"{k} {bool01 (comSubresourceDelegatesRefcount k)} {bool01 (comSubresourceHoldsDeviceRef k)} {bool01 (comSubresourceTracksDefaultPool k pl)}"
        | _, _, _ => "ERR"
      else "ERR"
    | "COM_DUAL" =>
      -- COM_DUAL <pub> <priv> <actId> <contIsDev01> <isPrim01> <scIdx> <impCnt>
      --   -> <nextPub> <nextPriv> <acqP01> <relP01> <dest01> <val01> <scPriv01> <impPd01> <scPd01> <idxOk01>
      if toks.size == 8 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat? >>= DualComAction.ofNat?,
              toks[4]!.toNat?, toks[5]!.toNat?, toks[6]!.toNat?, toks[7]!.toNat? with
        | some pb, some pv, some act, some cid, some ipr, some sci, some imc =>
          let tr := planDualComTransition pb pv act
          let bbKind := classifySurfaceComOwnership true false
          let scPriv := surfaceHoldsSwapChainPrivateRef bbKind (cid != 0)
          let impPd := implicitSurfaceTracksResetPoolDefault bbKind
          let scPd := swapChainTracksResetPoolDefault (ipr != 0)
          let idxOk := implicitSwapChainIndexValid sci imc
          s!"{tr.nextPublic} {tr.nextPrivate} {bool01 tr.acquireParents} {bool01 tr.releaseParents} {bool01 tr.destroy} {bool01 tr.valid} {bool01 scPriv} {bool01 impPd} {bool01 scPd} {bool01 idxOk}"
        | _, _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "SAMPLER_OVR" =>
      -- SAMPLER_OVR <minF> <magF> <rawAniso> <dc01> <f401> <hasOvr01> <ovrLvl> <rawBias>
      --   -> <effAniso> <isF4Sent01>
      if toks.size == 9 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat?,
              toks[5]!.toNat?, toks[6]!.toNat?, toks[7]!.toNat?, toks[8]!.toNat? with
        | some mn, some mg, some ra, some dc, some f4, some ho, some ol, some rb =>
          let eff := resolveEffectiveAnisotropyWithOverride mn mg ra (dc != 0) (f4 != 0) (ho != 0) ol
          let sent := isFetch4Sentinel rb
          s!"{eff} {bool01 sent}"
        | _, _, _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "METALFX_SPATIAL" =>
      -- METALFX_SPATIAL <en01> <hw01> <srcW> <srcH> <milli> <maxDim> <gamma01>
      --   -> <clampedMilli> <dstW> <dstH> <elig01>
      if toks.size == 8 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat?,
              toks[5]!.toNat?, toks[6]!.toNat?, toks[7]!.toNat? with
        | some en, some hw, some sw, some sh, some ml, some md, some gm =>
          let cm := clampMetalFxSpatialFactorMilli ml
          let dw := computeMetalFxScaledDim sw ml md
          let dh := computeMetalFxScaledDim sh ml md
          let el := metalFxSpatialEligible (en != 0) (hw != 0) sw sh dw dh (gm != 0)
          s!"{cm} {dw} {dh} {bool01 el}"
        | _, _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "FFP_MSTREAM" =>
      -- FFP_MSTREAM <stream> <usage> <usageIdx> <declType> <nnMask> <voMask> <stride> <freq>
      --   -> <attrClass> <slot> <comps> <elig01>
      if toks.size == 9 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat?,
              toks[5]!.toNat?, toks[6]!.toNat?, toks[7]!.toNat?, toks[8]!.toNat? with
        | some st, some us, some ui, some dt, some nn, some vo, some strd, some frq =>
          let ac := classifyFfpDeclAttribute st us ui dt
          let sl := ffpStreamBufferSlot st
          let cp := ffpDeclTypeComponents dt
          let el := ffpStageInStreamEligible st nn vo strd frq
          s!"{ac} {sl} {cp} {bool01 el}"
        | _, _, _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "COMPUTE_COALESCE" =>
      -- COMPUTE_COALESCE <subMask> <raw01> <war01> -> <effAll01> <kind> <clrW01> <clrR01>
      if toks.size == 4 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat? with
        | some sm, some rw, some wr =>
          let eff := computeEffectiveSubresourceMask sm
          let k := computeIntraBarrierKind (rw != 0) (wr != 0)
          let cw := computeClearWrittenAfterBarrier k
          let cr := computeClearReadAfterBarrier k
          s!"{bool01 (eff == kTbdrAllSubresourcesMask)} {k} {bool01 cw} {bool01 cr}"
        | _, _, _ => "ERR"
      else "ERR"
    | "MEMLESS_PROMOTE" =>
      -- MEMLESS_PROMOTE <da01> <tbdr01> <a301> <disc01> <lock01> <sh01> <ds01> <sc01> <priv01> <isMl01> <ret> <last>
      --   -> <elig01> <regRes01> <privView01> <undefMask> <retireSeq>
      if toks.size == 13 then
        match toks[1]!.toNat?, toks[2]!.toNat?, toks[3]!.toNat?, toks[4]!.toNat?,
              toks[5]!.toNat?, toks[6]!.toNat?, toks[7]!.toNat?, toks[8]!.toNat?,
              toks[9]!.toNat?, toks[10]!.toNat?, toks[11]!.toNat?, toks[12]!.toNat? with
        | some da, some tb, some a3, some di, some lo, some sh,
          some ds, some sc, some pr, some ml, some rt, some lu =>
          let el := surfaceEligibleForMemoryless (da != 0) (tb != 0) (a3 != 0) (di != 0)
                      (lo != 0) (sh != 0) (ds != 0) (sc != 0) (pr != 0)
          let rr := surfaceShouldRegisterInResidency true (ml != 0)
          let pv := surfaceShouldCreatePrivateSrgbView true (ml != 0)
          let um := surfaceUndefinedAspectMaskOnCreate (tb != 0) (sh != 0) (da != 0)
          let rs := surfacePromoteRetireSeq rt lu
          s!"{bool01 el} {bool01 rr} {bool01 pv} {um} {rs}"
        | _, _, _, _, _, _, _, _, _, _, _, _ => "ERR"
      else "ERR"
    | "PRESENT_HUD_POLICY" =>
      -- PRESENT_HUD_POLICY <hdrCfg> <isOff> <edr> <forceNonFb> <envFb> <reqDraw>
      --   <drwDim> <fbDim> <opA> <srcF> <gam> <allowB> <useAsync>
      --   <srcW> <srcH> <dstW> <dstH> <srcFmt> <dstFmt> <curW> <curH> <curFmt>
      --   <hasS0> <hasQ> <nowNs> <lastNs> <minIv> <curr> <prev> <frames>
      --   <hudEn> <envHud> <handle> <hwnd> <layerTok>
      if toks.size == 36 then
        let rest := toks.toList.drop 1
        if rest.all (fun s => s.toNat?.isSome) then
          let arg (i : Nat) : Nat := (toks[i]!.toNat?).getD 0
          let hdrAct := resolvePresentHdrActive (arg 1 != 0) (arg 2 != 0) (arg 3 != 0)
          let lfmt := resolvePresentLayerPixelFormat hdrAct
          let fbOnly := resolvePresentLayerFramebufferOnly (arg 4 != 0) (arg 5 != 0)
          let maxDraw := clampPresentMaxDrawableCount (arg 6)
          let tgtDim := resolvePresentTargetDim (arg 7) (arg 8)
          let sdrIdx := resolvePresentSdrPipelineIdx (arg 9 != 0) (arg 11 != 0)
          let hdrIdx := resolvePresentHdrPipelineIdx (arg 9 != 0) (arg 10 != 0) (arg 11 != 0)
          let blitOk := presentBlitFastPathEligible (arg 12 != 0) (arg 2 != 0) (arg 13 != 0) hdrAct
                          fbOnly (arg 11 != 0) (arg 9 != 0) true true
                          (arg 14) (arg 15) (arg 16) (arg 17) (arg 18) (arg 19)
          let realloc := asyncPresentRingNeedsRealloc (arg 20) (arg 21) (arg 22)
                           (arg 14) (arg 15) (arg 18) (arg 23 != 0)
          let asyncOk := asyncPresentSlotBlitCompatible true true (arg 24 != 0)
                           (arg 14) (arg 15) (arg 18) (arg 16) (arg 17) (arg 19)
          let hudRef := shouldRefreshHudNs (arg 25) (arg 26) (arg 27)
          let hudDel := hudSaturatingDelta (arg 28) (arg 29)
          let hudDiv := hudAvgDivisor (arg 30)
          let hudAct := hudShouldActivate (arg 31 != 0) (arg 32 != 0)
          let objcOk := isPlausibleObjCHandle (arg 33)
          let brwOk := canBorrowLayerToken (arg 34) (arg 35)
          s!"{bool01 hdrAct} {lfmt} {bool01 fbOnly} {maxDraw} {tgtDim} {sdrIdx} {hdrIdx} {bool01 blitOk} {bool01 realloc} {bool01 asyncOk} {bool01 hudRef} {hudDel} {hudDiv} {bool01 hudAct} {bool01 objcOk} {bool01 brwOk}"
        else "ERR"
      else "ERR"
    | "PRESENT_CB_PACING_POLICY" =>
      -- PRESENT_CB_PACING_POLICY <hasScene> <canCoalesce> <presentOrd> <maxGpuInFlight>
      if toks.size == 5 then
        let rest := toks.toList.drop 1
        if rest.all (fun s => s.toNat?.isSome) then
          let arg (i : Nat) : Nat := (toks[i]!.toNat?).getD 0
          let split := shouldSplitPresentCommandBuffer (arg 1 != 0) (arg 2 != 0)
          let target := workerGpuInFlightPresentTarget (arg 3) (arg 4)
          s!"{bool01 split} {target}"
        else "ERR"
      else "ERR"
    | "PRESENT_DISPLAY_SYNC_HUD_FPS" =>
      -- PRESENT_DISPLAY_SYNC_HUD_FPS <pacingSync> <asyncElig> <isOff> <asyncSync> <frames> <elapsedNs>
      if toks.size == 7 then
        let rest := toks.toList.drop 1
        if rest.all (fun s => s.toNat?.isSome) then
          let arg (i : Nat) : Nat := (toks[i]!.toNat?).getD 0
          let lds := resolvePresentLayerDisplaySync (arg 1 != 0) (arg 2 != 0) (arg 3 != 0) (arg 4 != 0)
          let fps := hudActualFpsCenti (arg 5) (arg 6)
          s!"{bool01 lds} {fps}"
        else "ERR"
      else "ERR"
    | "ASYNC_PRESENT_DEADLINE" =>
      -- ASYNC_PRESENT_DEADLINE <nowNs> <lastPresentedNs> <lastScheduledNs> <nomPeriodNs> <curPeriodNs> <obsDeltaNs> <curLeadNs> <emaBlitNs> <missed>
      if toks.size == 10 then
        let rest := toks.toList.drop 1
        if rest.all (fun s => s.toNat?.isSome) then
          let arg (i : Nat) : Nat := (toks[i]!.toNat?).getD 0
          let nextPeriod := refineAsyncPresentPeriodNs (arg 5) (arg 4) (arg 6)
          let nextLead := stepAsyncPresentLeadNs (arg 7) (arg 8) nextPeriod (arg 9 != 0)
          let target := computeAsyncPresentTargetVsyncNs (arg 1) (arg 2) (arg 3) nextPeriod
          let sleep := computeAsyncPresentSleepNs (arg 1) target nextLead nextPeriod
          s!"{target} {sleep} {nextLead} {nextPeriod}"
        else "ERR"
      else "ERR"
    | "ASYNC_PRESENT_DEADLINE_MISS" =>
      -- ASYNC_PRESENT_DEADLINE_MISS <hadAnchor> <presentedTimeNs> <targetVsyncNs> <presentedDeltaNs> <periodNs>
      if toks.size == 6 then
        let rest := toks.toList.drop 1
        if rest.all (fun s => s.toNat?.isSome) then
          let arg (i : Nat) : Nat := (toks[i]!.toNat?).getD 0
          let missed := detectAsyncPresentDeadlineMiss (arg 1 != 0) (arg 2) (arg 3) (arg 4) (arg 5)
          s!"{bool01 missed}"
        else "ERR"
      else "ERR"
    | "PE_DIRECT_RING_LEASE" =>
      -- PE_DIRECT_RING_LEASE <probed> <enabled> <active> <priorW> <slabCnt> <slabSz> <actSlab> <swSeq>
      --   <evTag> <evSlabCnt> <evSlabSz> <evReqAct> <evMinSz> <evSlabsVal> <evPrevSeq> <evProdSeq>
      --   <evOpenRef> <evShared> <evNewSlab> <evSwSeq> <evStamped>
      -- -> <probed> <enabled> <active> <priorW> <slabCnt> <slabSz> <actSlab> <swSeq> <effTag> <effSlab> <effStamp>
      if toks.size == 22 then
        let rest := toks.toList.drop 1
        if rest.all (fun s => s.toNat?.isSome) then
          let arg (i : Nat) : Nat := (toks[i]!.toNat?).getD 0
          let evTagOpt : Option SubresourceLockFsm.PeDirectRingLeaseEventTag :=
            match arg 9 with
            | 0 => some .markProbed
            | 1 => some .noteWritableLock
            | 2 => some .configure
            | 3 => some .stampOutgoing
            | 4 => some .commitSlabSwitch
            | 5 => some .exitToFallback
            | _ => none
          match evTagOpt with
          | some evTag =>
            let st : SubresourceLockFsm.PeDirectRingLeaseState := {
              probed := arg 1 != 0
              enabled := arg 2 != 0
              active := arg 3 != 0
              priorWritableLocks := arg 4
              slabCount := arg 5
              slabSize := arg 6
              activeSlab := arg 7
              activeSlabSwitchSeq := arg 8
            }
            let ev : SubresourceLockFsm.PeDirectRingLeaseEvent := {
              tag := evTag
              slabCount := arg 10
              slabSize := arg 11
              requestedActiveSlab := arg 12
              minSize := arg 13
              slabsValid := arg 14 != 0
              prevSlotSeq := arg 15
              producerSeq := arg 16
              openChunkReferencesBuffer := arg 17 != 0
              lastCommitUsedSharedRing := arg 18 != 0
              newSlab := arg 19
              switchChunkSeq := arg 20
              stampedOutgoing := arg 21 != 0
            }
            let res := SubresourceLockFsm.stepPeDirectRingLease st ev
            let n := res.next
            let e := res.effect
            s!"{bool01 n.probed} {bool01 n.enabled} {bool01 n.active} {n.priorWritableLocks} {n.slabCount} {n.slabSize} {n.activeSlab} {n.activeSlabSwitchSeq} {e.tag.toNat} {e.slabIndex} {e.stampSeq}"
          | none => "ERR"
        else "ERR"
      else "ERR"
    | "TBDR_CLEAR_TYPED" =>
      -- TBDR_CLEAR_TYPED <tbdr> <passOpen> <fused> <occ> <validMask> <cOk> <dOk> <sOk> <noRo> <noMix>
      --   <fullCover> <presUnc> <reqAsp> <backAsp> <openLive> <canInPass>
      -- -> <guard01> <actionOrd>
      if toks.size == 17 then
        let rest := toks.toList.drop 1
        if rest.all (fun s => s.toNat?.isSome) then
          let arg (i : Nat) : Nat := (toks[i]!.toNat?).getD 0
          let gIn : InPassClearGuardInput := {
            tbdr := arg 1 != 0
            passOpen := arg 2 != 0
            fusedSubpassActive := arg 3 != 0
            hasActiveOcclusion := arg 4 != 0
            validAspectMask := arg 5 != 0
            colorOk := arg 6 != 0
            depthOk := arg 7 != 0
            stencilOk := arg 8 != 0
            noReadOnlyDsConflict := arg 9 != 0
            noMixedSrgbConflict := arg 10 != 0
          }
          let dIn : ClearLoweringInput := {
            tbdr := arg 1 != 0
            passOpen := arg 2 != 0
            fullCover := arg 11 != 0
            preservesUncleared := arg 12 != 0
            requestedAspects := arg 13
            backingPresentAspects := arg 14
            openLiveAspects := arg 15
            canInPassDraw := arg 16 != 0
          }
          let g := canEmitInPassClearGuardTyped gIn
          let a := (decideClearLoweringActionTyped dIn).toNat
          s!"{bool01 g} {a}"
        else "ERR"
      else "ERR"
    | _ => "__DXMT9_UNHANDLED__"
  if res == "__DXMT9_UNHANDLED__" then none else some res

end Dxmt9Semantics.Oracle
