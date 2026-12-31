import Dxmt9TbdrValidator.TbdrLang
import Dxmt9TbdrValidator.IslandComposeValidator
import Dxmt9TbdrValidator.EagerFallbackValidator
import Dxmt9TbdrValidator.GeomAlignValidator
import Dxmt9TbdrValidator.LoweringLang

/-!
# Line-Oriented Trace Parser (`Dxmt9TbdrValidator.Parser`)

Parses `DAG_TRACE_V1`, `REORDER_TRACE_V1`, `FUSION_TRACE_V1`, `PS_COORD_TRACE_V1`,
`ISLAND_COMPOSE_TRACE_V1`, `EAGER_FALLBACK_TRACE_V1`, `GEOM_ALIGN_TRACE_V1`,
and `LOWERING_TRACE_V1`.
-/

namespace Dxmt9TbdrValidator

private def splitToks (s : String) : List String :=
  (s.splitOn " ").filter (· != "")

private def parseNatE (s : String) (ctx : String) : Except String Nat :=
  match s.toNat? with
  | some n => .ok n
  | none => .error s!"bad nat '{s}' in {ctx}"

private def parseIntE (s : String) (ctx : String) : Except String Int :=
  match s.toInt? with
  | some i => .ok i
  | none => .error s!"bad int '{s}' in {ctx}"

private def parseBoolE (s : String) (ctx : String) : Except String Bool :=
  if s == "0" then .ok false
  else if s == "1" then .ok true
  else .error s!"bad bool '{s}' in {ctx}"

private def parseEventKind (n : Nat) : Except String DagEventKind :=
  match n with
  | 0 => .ok .pass
  | 1 => .ok .clear
  | 2 => .ok .barrier
  | 3 => .ok .present
  | 4 => .ok .surfaceOp
  | 5 => .ok .pendingClearFlush
  | _ => .error s!"unknown event kind {n}"

private def parseNatList (toks : List String) (ctx : String) : Except String (List Nat) :=
  toks.mapM (fun t => parseNatE t ctx)

private def parseBoolList (toks : List String) (ctx : String) : Except String (List Bool) :=
  toks.mapM (fun t => parseBoolE t ctx)

private def parseEventToks (toks : List String) : Except String DagEventTrace := do
  match toks with
  | kS :: rt0 :: rt1 :: rt2 :: rt3 :: rto0 :: rto1 :: rto2 :: rto3 ::
    dsH :: dsO :: presO :: presH :: autoDs :: sSrcO :: sDstO :: sDstH ::
    sDstFull :: sSrcMsaa :: presMsaa :: discDs :: discBb ::
    pendClr :: colWr :: clrFull :: clrPart ::
    useD :: useS :: wrD :: wrS :: splitN :: hitQ :: readsAll :: hasVs :: openEnd ::
    srgb :: isLa :: contLa :: contQ ::
    cValid :: cColDisc :: cDefCol :: cDsDisc :: cDefDs :: cPostLive :: cFlAsp :: cFlCol ::
    numSampS :: sampToks =>
    let k ← parseEventKind (← parseNatE kS "event.kind")
    let numSamp ← parseNatE numSampS "event.numSamp"
    if sampToks.length != numSamp then
      throw s!"event.sampledTexIds count mismatch: expected {numSamp}, got {sampToks.length}"
    pure {
      kind := k
      rtHandles := [← parseNatE rt0 "rt0", ← parseNatE rt1 "rt1", ← parseNatE rt2 "rt2", ← parseNatE rt3 "rt3"]
      rtOwningTex := [← parseNatE rto0 "rto0", ← parseNatE rto1 "rto1", ← parseNatE rto2 "rto2", ← parseNatE rto3 "rto3"]
      dsHandle := ← parseNatE dsH "dsH"
      dsOwningTex := ← parseNatE dsO "dsO"
      presentSourceOwningTex := ← parseNatE presO "presO"
      presentSourceHandle := ← parseNatE presH "presH"
      autoDsHandle := ← parseNatE autoDs "autoDs"
      surfSrcOwningTex := ← parseNatE sSrcO "sSrcO"
      surfDstOwningTex := ← parseNatE sDstO "sDstO"
      surfDstHandle := ← parseNatE sDstH "sDstH"
      surfDstFullOverwrite := ← parseBoolE sDstFull "sDstFull"
      surfSrcIsMsaaResolve := ← parseBoolE sSrcMsaa "sSrcMsaa"
      presentSourceIsMsaa := ← parseBoolE presMsaa "presMsaa"
      discardDepthStencilOnPresent := ← parseBoolE discDs "discDs"
      discardBackbufferOnPresent := ← parseBoolE discBb "discBb"
      pendingClearAspects := ← parseNatE pendClr "pendClr"
      colorWrittenMask := ← parseNatE colWr "colWr"
      clearFullCoverageMask := ← parseNatE clrFull "clrFull"
      clearPartialReadMask := ← parseNatE clrPart "clrPart"
      usesDepth := ← parseBoolE useD "useD"
      usesStencil := ← parseBoolE useS "useS"
      writesDepth := ← parseBoolE wrD "wrD"
      writesStencil := ← parseBoolE wrS "wrS"
      splitByPerN := ← parseBoolE splitN "splitN"
      hitQuery := ← parseBoolE hitQ "hitQ"
      readsAllTextures := ← parseBoolE readsAll "readsAll"
      hasVertexSampledTex := ← parseBoolE hasVs "hasVs"
      openAtChunkEnd := ← parseBoolE openEnd "openEnd"
      srgbWriteEnable := ← parseBoolE srgb "srgb"
      isLookahead := ← parseBoolE isLa "isLa"
      continuesInLookahead := ← parseBoolE contLa "contLa"
      continuesAfterQuery := ← parseBoolE contQ "contQ"
      claimedValid := ← parseBoolE cValid "cValid"
      claimedColorDiscardMask := ← parseNatE cColDisc "cColDisc"
      claimedDeferColorStoreMask := ← parseNatE cDefCol "cDefCol"
      claimedDsDiscardMask := ← parseNatE cDsDisc "cDsDisc"
      claimedDeferDsStore := ← parseBoolE cDefDs "cDefDs"
      claimedPostEventLiveColorBitset := ← parseNatE cPostLive "cPostLive"
      claimedFlushLiveAspects := ← parseNatE cFlAsp "cFlAsp"
      claimedFlushLiveColorMask := ← parseNatE cFlCol "cFlCol"
      sampledTexIds := ← parseNatList sampToks "samp"
    }
  | _ => throw s!"malformed E line ({toks.length} tokens)"

def parseDagTraceV1 (lines : List String) : Except String DagTrace := do
  match lines with
  | hdr :: rest =>
    if hdr != "DAG_TRACE_V1" then throw s!"expected DAG_TRACE_V1, got '{hdr}'"
    let mut tracked : Array TrackedSurfaceTrace := #[]
    let mut events : Array DagEventTrace := #[]
    let mut sawEnd := false
    for ln in rest do
      let toks := splitToks ln
      match toks with
      | [] => pure ()
      | _ =>
        if sawEnd then throw s!"unexpected line after DAG_END: {ln}"
        match toks with
        | ["T", hS, oS, mS] =>
          tracked := tracked.push {
            handle := ← parseNatE hS "T.h",
            owningId := ← parseNatE oS "T.o",
            crossFrameDiscardMask := ← parseNatE mS "T.m" }
        | "E" :: evToks =>
          events := events.push (← parseEventToks evToks)
        | ["FO", colMaskS, depthS] =>
          if events.isEmpty then throw "FO without preceding E line"
          let colMask ← parseNatE colMaskS "FO.colMask"
          let depth ← parseBoolE depthS "FO.depth"
          let idx := events.size - 1
          let prev := events[idx]!
          events := events.set! idx {
            prev with fullOverwriteColorMask := colMask, fullOverwriteDepth := depth }
        | ["DAG_END", tCntS, eCntS] =>
          let expT ← parseNatE tCntS "DAG_END.tracked"
          let expE ← parseNatE eCntS "DAG_END.events"
          if tracked.size != expT || events.size != expE then
            throw s!"DAG_END count mismatch (got {tracked.size}/{events.size}, exp {expT}/{expE})"
          sawEnd := true
        | _ => throw s!"unexpected DAG line: {ln}"
    if !sawEnd then throw "missing DAG_END terminator"
    pure { tracked := tracked.toList, events := events.toList }
  | [] => throw "empty DAG trace"

def parseReorderTraceV1 (lines : List String) : Except String ReorderTrace := do
  match lines with
  | hdr :: rest =>
    if hdr != "REORDER_TRACE_V1" then throw s!"expected REORDER_TRACE_V1, got '{hdr}'"
    let mut events : Array DagEventTrace := #[]
    let mut order : List Nat := []
    let mut groups : Array CoalescedGroupTrace := #[]
    let mut sawOrder := false
    let mut sawEnd := false
    for ln in rest do
      let toks := splitToks ln
      if sawEnd && !toks.isEmpty then
        throw s!"unexpected trailing line after REORDER_END: {ln}"
      match toks with
      | [] => pure ()
      | "E" :: evToks => events := events.push (← parseEventToks evToks)
      | ["EX", inPassClrS, b0S, b1S, b2S, b3S] =>
        if events.isEmpty then throw "EX without preceding E line"
        let inPassClr ← parseBoolE inPassClrS "EX.hasInPassClear"
        let b0 ← parseNatE b0S "EX.b0"
        let b1 ← parseNatE b1S "EX.b1"
        let b2 ← parseNatE b2S "EX.b2"
        let b3 ← parseNatE b3S "EX.b3"
        let idx := events.size - 1
        let prev := events[idx]!
        events := events.set! idx {
          prev with hasInPassClear := inPassClr, boundRtHandles := [b0, b1, b2, b3] }
      | "O" :: ordToks =>
        if sawOrder then throw "duplicate O line in REORDER_TRACE_V1"
        order := ← parseNatList ordToks "O"
        sawOrder := true
      | "G" :: gBeginS :: gEndS :: validS :: colWrS :: useDS :: useSS :: wrDS :: wrSS ::
        readsAllS :: hasVsS :: colDiscS :: dsDiscS :: defColS :: defDsS :: openEndS ::
        numSampS :: sampToks =>
        let numSamp ← parseNatE numSampS "G.numSamp"
        if sampToks.length != numSamp then
          throw s!"G.sampledTexIds count mismatch: expected {numSamp}, got {sampToks.length}"
        groups := groups.push {
          gBegin := ← parseNatE gBeginS "G.gBegin"
          gEnd := ← parseNatE gEndS "G.gEnd"
          claimedValid := ← parseBoolE validS "G.valid"
          claimedColorWrittenMask := ← parseNatE colWrS "G.colWr"
          claimedUsesDepth := ← parseBoolE useDS "G.useD"
          claimedUsesStencil := ← parseBoolE useSS "G.useS"
          claimedWritesDepth := ← parseBoolE wrDS "G.wrD"
          claimedWritesStencil := ← parseBoolE wrSS "G.wrS"
          claimedReadsAll := ← parseBoolE readsAllS "G.readsAll"
          claimedHasVertexSampled := ← parseBoolE hasVsS "G.hasVs"
          claimedColorDiscardMask := ← parseNatE colDiscS "G.colDisc"
          claimedDsDiscardMask := ← parseNatE dsDiscS "G.dsDisc"
          claimedDeferColorStoreMask := ← parseNatE defColS "G.defCol"
          claimedDeferDsStore := ← parseBoolE defDsS "G.defDs"
          claimedOpenAtChunkEnd := ← parseBoolE openEndS "G.openEnd"
          claimedSampledTexIds := ← parseNatList sampToks "G.samp"
        }
      | ["REORDER_END", evCountS, grpCountS] =>
        if sawEnd then throw "duplicate REORDER_END line"
        let expEv ← parseNatE evCountS "REORDER_END.events"
        let expGrp ← parseNatE grpCountS "REORDER_END.groups"
        if events.size != expEv || groups.size != expGrp then
          throw s!"REORDER_END count mismatch (got {events.size}/{groups.size}, exp {expEv}/{expGrp})"
        sawEnd := true
      | _ => throw s!"unexpected REORDER line: {ln}"
    if !sawOrder then throw "missing O line in REORDER_TRACE_V1"
    if !sawEnd then throw "missing REORDER_END terminator in REORDER_TRACE_V1"
    pure { events := events.toList, order := order, groups := groups.toList }
  | [] => throw "empty REORDER trace"

private def setListAt {α : Type} (xs : List α) (i : Nat) (v : α) : List α :=
  (xs.toArray.set! i v).toList

def parseFusionTraceV1 (lines : List String) : Except String FusionTrace := do
  match lines with
  | hdr :: rest =>
    if hdr != "FUSION_TRACE_V1" then throw s!"expected FUSION_TRACE_V1, got '{hdr}'"
    let mut plan : FusionPlanTrace := {}
    let mut lp : Array (List Nat) := Array.replicate 4 (List.replicate 8 255)
    let mut tl : Array (List Nat) := Array.replicate 4 (List.replicate 4 255)
    let mut stages : Array FusionStageTrace := #[]
    let mut sawPlan := false
    let mut sawPR := false
    let mut sawPO := false
    let mut sawPL := false
    let mut sawTC := false
    let mut seenLp : Array Bool := Array.replicate 4 false
    let mut seenTl : Array Bool := Array.replicate 4 false
    let mut stageClosed := true
    let mut seenSm : Array Bool := Array.replicate 4 false
    let mut sawEnd := false
    for ln in rest do
      let toks := splitToks ln
      if sawEnd && !toks.isEmpty then
        throw s!"unexpected trailing line after END_FUSION: {ln}"
      match toks with
      | [] => pure ()
      | ["P", elS, warS, scS, pcS, consS, elidS] =>
        if sawPlan then throw "duplicate P line in FUSION_TRACE_V1"
        plan := {
          plan with
          eligible := ← parseBoolE elS "P.el"
          rejectedByWarAlias := ← parseBoolE warS "P.war"
          stageCount := ← parseNatE scS "P.sc"
          physicalColorCount := ← parseNatE pcS "P.pc"
          consumedViaTilePhysicalMask := ← parseNatE consS "P.cons"
          elidedStorePhysicalMask := ← parseNatE elidS "P.elid" }
        sawPlan := true
      | "PR" :: xs =>
        if sawPR then throw "duplicate PR line in FUSION_TRACE_V1"
        sawPR := true
        plan := { plan with physicalRtHandles := ← parseNatList xs "PR" }
      | "PO" :: xs =>
        if sawPO then throw "duplicate PO line in FUSION_TRACE_V1"
        sawPO := true
        plan := { plan with physicalOwningIds := ← parseNatList xs "PO" }
      | "PL" :: xs =>
        if sawPL then throw "duplicate PL line in FUSION_TRACE_V1"
        sawPL := true
        plan := { plan with physicalLiveAfterChain := ← parseBoolList xs "PL" }
      | "TC" :: xs =>
        if sawTC then throw "duplicate TC line in FUSION_TRACE_V1"
        sawTC := true
        plan := { plan with tileReadCount := ← parseNatList xs "TC" }
      | "LP" :: spS :: xs =>
        let sp ← parseNatE spS "LP.sp"
        if sp >= 4 || xs.length != 8 then throw "bad LP line"
        if seenLp[sp]! then throw s!"duplicate LP line for subpass {sp}"
        seenLp := seenLp.set! sp true
        lp := lp.set! sp (← parseNatList xs "LP")
      | "TL" :: spS :: xs =>
        let sp ← parseNatE spS "TL.sp"
        if sp >= 4 || xs.length != 4 then throw "bad TL line"
        if seenTl[sp]! then throw s!"duplicate TL line for subpass {sp}"
        seenTl := seenTl.set! sp true
        tl := tl.set! sp (← parseNatList xs "TL")
      | "S" :: caS :: r1S :: uvS :: ntS :: trToks =>
        if !stageClosed then throw "S before E in FUSION_TRACE_V1"
        let nt ← parseNatE ntS "S.nt"
        if trToks.length != nt then throw "S tileRead count mismatch"
        stageClosed := false
        seenSm := Array.replicate 4 false
        stages := stages.push {
          rts := List.replicate 4 {}
          clearAspects := ← parseNatE caS "S.ca"
          readsOnlyPixelAligned1To1 := ← parseBoolE r1S "S.r1"
          usesVertexSampleOnFused := ← parseBoolE uvS "S.uv"
          tileReadOwningIds := ← parseNatList trToks "S.tr" }
      | ["SM", idxS, hS, oS, wS, htS, scS, lvS] =>
        if stages.isEmpty || stageClosed then throw "SM outside open stage"
        let sIdx ← parseNatE idxS "SM.idx"
        if sIdx >= 4 then throw "SM.idx out of range"
        if seenSm[sIdx]! then throw s!"duplicate SM line for slot {sIdx}"
        seenSm := seenSm.set! sIdx true
        let last := stages.size - 1
        let st := stages[last]!
        let m : SubpassSurfaceMetaTrace := {
          handle := ← parseNatE hS "SM.h"
          owningTex := ← parseNatE oS "SM.o"
          width := ← parseNatE wS "SM.w"
          height := ← parseNatE htS "SM.ht"
          sampleCount := ← parseNatE scS "SM.sc"
          liveAfterConsumer := ← parseBoolE lvS "SM.lv" }
        stages := stages.set! last { st with rts := setListAt st.rts sIdx m }
      | "E" :: evToks =>
        if stages.isEmpty || stageClosed then throw "unexpected E in FUSION_TRACE_V1"
        let last := stages.size - 1
        stages := stages.set! last { stages[last]! with pass := ← parseEventToks evToks }
        stageClosed := true
      | ["END_FUSION", scS] =>
        if sawEnd then throw "duplicate END_FUSION line"
        if !stageClosed then throw "unclosed stage before END_FUSION"
        let sc ← parseNatE scS "END_FUSION.sc"
        if sc != stages.size then throw s!"END_FUSION stage count mismatch: {sc} vs {stages.size}"
        sawEnd := true
      | _ => throw s!"unexpected FUSION line: {ln}"
    if !sawPlan then throw "missing P line in FUSION_TRACE_V1"
    if !sawEnd then throw "missing END_FUSION line in FUSION_TRACE_V1"
    if !stageClosed then throw "unclosed stage in FUSION_TRACE_V1"
    plan := { plan with logicalToPhysical := lp.toList, tileReadLogicalSlot := tl.toList }
    pure { stages := stages.toList, plan := plan }
  | [] => throw "empty FUSION trace"

private def parseConstKind (n : Nat) : Except String PsConstKind :=
  match n with
  | 0 => .ok .invalid
  | 1 => .ok .literal
  | 2 => .ok .hostConst
  | _ => .error s!"bad const kind {n}"

private def parseProofKind (n : Nat) : Except String PsProofKind :=
  match n with
  | 0 => .ok .disqualified
  | 1 => .ok .texcoordXY
  | 2 => .ok .texcoordZW
  | 3 => .ok .vpos
  | _ => .error s!"bad proof kind {n}"

private def parseAffineConst5 (toks : List String) (ctx : String) :
    Except String (PsAffineConstTrace × List String) := do
  match toks with
  | kS :: rS :: lS :: nS :: dS :: rest =>
    pure ({
      kind := ← parseConstKind (← parseNatE kS s!"{ctx}.k")
      constReg := ← parseNatE rS s!"{ctx}.r"
      constLane := ← parseNatE lS s!"{ctx}.l"
      val := { num := ← parseIntE nS s!"{ctx}.n", den := ← parseNatE dS s!"{ctx}.d" }
    }, rest)
  | _ => throw s!"truncated affine const in {ctx}"

private def parseOperands : Nat → List String → Except String (List PsOperandTrace)
  | 0, [] => .ok []
  | 0, _ => .error "extra tokens in instruction operands"
  | n + 1, rtS :: riS :: s0 :: s1 :: s2 :: s3 :: mS :: relS :: rest => do
    let op : PsOperandTrace := {
      regType := ← parseNatE rtS "op.rt"
      regIdx := ← parseNatE riS "op.ri"
      swz0 := ← parseNatE s0 "op.s0"
      swz1 := ← parseNatE s1 "op.s1"
      swz2 := ← parseNatE s2 "op.s2"
      swz3 := ← parseNatE s3 "op.s3"
      srcMod := ← parseNatE mS "op.mod"
      hasRel := ← parseBoolE relS "op.rel"
    }
    let tail ← parseOperands n rest
    pure (op :: tail)
  | _, _ => .error "truncated operand tuple"

def parsePsCoordTraceV1 (lines : List String) : Except String PsCoordTrace := do
  match lines with
  | hdr :: rest =>
    if hdr != "PS_COORD_TRACE_V1" then throw s!"expected PS_COORD_TRACE_V1, got '{hdr}'"
    let mut isPs := false
    let mut major := 0
    let mut insts : Array PsInstTrace := #[]
    let mut claimed : Array PsSamplerProofTrace := Array.replicate 16 {}
    let mut sawHeader := false
    let mut seenC : Array Bool := Array.replicate 16 false
    let mut sawEnd := false
    for ln in rest do
      let toks := splitToks ln
      if sawEnd && !toks.isEmpty then
        throw s!"unexpected trailing line after END_PS_COORD: {ln}"
      match toks with
      | [] => pure ()
      | ["H", psS, majS] =>
        if sawHeader then throw "duplicate H line in PS_COORD_TRACE_V1"
        isPs := ← parseBoolE psS "H.isPs"
        major := ← parseNatE majS "H.major"
        sawHeader := true
      | "I" :: opS :: ctrlS :: predS :: wfS :: texS :: sampS :: dmS :: dmodS ::
        d2dS :: dtcS :: dtciS :: hdS ::
        dn0 :: dd0 :: dn1 :: dd1 :: dn2 :: dd2 :: dn3 :: dd3 ::
        numOpS :: opToks =>
        let hasDef ← parseBoolE hdS "I.hasDef"
        let defVals : List PsRat ←
          if hasDef then do
            let n0 ← parseIntE dn0 "dn0"
            let d0 ← parseNatE dd0 "dd0"
            let n1 ← parseIntE dn1 "dn1"
            let d1 ← parseNatE dd1 "dd1"
            let n2 ← parseIntE dn2 "dn2"
            let d2 ← parseNatE dd2 "dd2"
            let n3 ← parseIntE dn3 "dn3"
            let d3 ← parseNatE dd3 "dd3"
            pure [{ num := n0, den := d0 },
                  { num := n1, den := d1 },
                  { num := n2, den := d2 },
                  { num := n3, den := d3 }]
          else
            pure []
        let numOps ← parseNatE numOpS "I.numOps"
        let ops ← parseOperands numOps opToks
        insts := insts.push {
          opcode := ← parseNatE opS "I.op"
          controls := ← parseNatE ctrlS "I.ctrl"
          predicated := ← parseBoolE predS "I.pred"
          writesFirstOp := ← parseBoolE wfS "I.wf"
          isTexSample := ← parseBoolE texS "I.isTex"
          samplerIndex := ← parseNatE sampS "I.samp"
          dstWriteMask := ← parseNatE dmS "I.dm"
          dstMod := ← parseNatE dmodS "I.dmod"
          dclSamplerIs2D := ← parseBoolE d2dS "I.d2d"
          dclIsTexcoordInput := ← parseBoolE dtcS "I.dtc"
          dclTexcoordIdx := ← parseNatE dtciS "I.dtci"
          defVals := defVals
          operands := ops
        }
      | "C" :: sS :: pkS :: tcS :: reqS :: cToks =>
        let sIdx ← parseNatE sS "C.s"
        if sIdx >= 16 then throw "C.s out of range"
        if seenC[sIdx]! then throw s!"duplicate C line for sampler {sIdx}"
        seenC := seenC.set! sIdx true
        let (su, r1) ← parseAffineConst5 cToks "C.su"
        let (bu, r2) ← parseAffineConst5 r1 "C.bu"
        let (sv, r3) ← parseAffineConst5 r2 "C.sv"
        let (bv, r4) ← parseAffineConst5 r3 "C.bv"
        let (pw, r5) ← parseAffineConst5 r4 "C.pw"
        if !r5.isEmpty then throw "extra tokens in C line"
        claimed := claimed.set! sIdx {
          kind := ← parseProofKind (← parseNatE pkS "C.pk")
          tcIndex := ← parseNatE tcS "C.tc"
          requiresProjWOne := ← parseBoolE reqS "C.req"
          scaleU := su, biasU := bu, scaleV := sv, biasV := bv, projW := pw
        }
      | ["END_PS_COORD", instCntS, cCntS] =>
        if sawEnd then throw "duplicate END_PS_COORD line"
        let instCnt ← parseNatE instCntS "END_PS_COORD.insts"
        let cCnt ← parseNatE cCntS "END_PS_COORD.proofs"
        if instCnt != insts.size then
          throw s!"END_PS_COORD inst count mismatch: {instCnt} vs {insts.size}"
        if cCnt != 16 then
          throw s!"END_PS_COORD proof count must be 16, got {cCnt}"
        sawEnd := true
      | _ => throw s!"unexpected PS_COORD line: {ln}"
    if !sawHeader then throw "missing H line in PS_COORD_TRACE_V1"
    if !sawEnd then throw "missing END_PS_COORD line in PS_COORD_TRACE_V1"
    if !seenC.all (· == true) then throw "missing C proof entry in PS_COORD_TRACE_V1"
    pure { isPixelShader := isPs, major := major, insts := insts.toList, claimed := claimed.toList }
  | [] => throw "empty PS_COORD trace"

def parseIslandComposeTraceV1 (lines : List String) : Except String IslandComposeTrace := do
  match lines with
  | hdr :: rest =>
    if hdr != "ISLAND_COMPOSE_TRACE_V1" then
      throw s!"expected ISLAND_COMPOSE_TRACE_V1, got '{hdr}'"
    let mut tr : IslandComposeTrace := {}
    let mut sawB := false
    let mut sawC := false
    let mut sawI := false
    let mut sawO := false
    let mut sawLB := false
    let mut sawLC := false
    for ln in rest do
      let toks := splitToks ln
      match toks with
      | [] => pure ()
      | ["B", pq, ub, ur, blk] =>
        if sawB then throw "duplicate B line in ISLAND_COMPOSE_TRACE_V1"
        tr := { tr with
          hasPrefixQuery := ← parseBoolE pq "B.pq"
          hasUmaBank := ← parseBoolE ub "B.ub"
          hasUmaRing := ← parseBoolE ur "B.ur"
          claimedBlockerOrd := ← parseNatE blk "B.blk" }
        sawB := true
      | ["C", po, op, hv, ed, hd, pd, cd, ec, hc, pc, cc] =>
        if sawC then throw "duplicate C line in ISLAND_COMPOSE_TRACE_V1"
        tr := { tr with
          passOpen := ← parseBoolE po "C.po"
          openedPasses := ← parseNatE op "C.op"
          hintsValid := ← parseBoolE hv "C.hv"
          explicitDs := ← parseNatE ed "C.ed"
          hintDs := ← parseNatE hd "C.hd"
          pendingDs := ← parseNatE pd "C.pd"
          claimedDs := ← parseNatE cd "C.cd"
          explicitColor := ← parseNatE ec "C.ec"
          hintColor := ← parseNatE hc "C.hc"
          pendingColor := ← parseNatE pc "C.pc"
          claimedColor := ← parseNatE cc "C.cc" }
        sawC := true
      | ["I", il, pos, clen, cand, evm, clmInv, clmM] =>
        if sawI then throw "duplicate I line in ISLAND_COMPOSE_TRACE_V1"
        tr := { tr with
          islandLen := ← parseNatE il "I.il"
          pos := ← parseNatE pos "I.pos"
          chainLen := ← parseNatE clen "I.clen"
          candOrig := ← parseNatE cand "I.cand"
          evDsDiscardMask := ← parseNatE evm "I.evm"
          claimedHasInvertedTail := ← parseBoolE clmInv "I.clmInv"
          claimedMergedDsDiscardMask := ← parseNatE clmM "I.clmM" }
        sawI := true
      | "O" :: xs =>
        if sawO then throw "duplicate O line in ISLAND_COMPOSE_TRACE_V1"
        tr := { tr with order := ← parseNatList xs "O" }
        sawO := true
      | "LB" :: xs =>
        if sawLB then throw "duplicate LB line in ISLAND_COMPOSE_TRACE_V1"
        tr := { tr with baseLiveFlags := ← parseBoolList xs "LB" }
        sawLB := true
      | "LC" :: xs =>
        if sawLC then throw "duplicate LC line in ISLAND_COMPOSE_TRACE_V1"
        tr := { tr with claimedLiveFlags := ← parseBoolList xs "LC" }
        sawLC := true
      | _ => throw s!"unexpected ISLAND_COMPOSE line: {ln}"
    if !sawB || !sawC || !sawI || !sawO then
      throw "incomplete ISLAND_COMPOSE_TRACE_V1"
    pure tr
  | [] => throw "empty ISLAND_COMPOSE trace"

def parseEagerFallbackTraceV1 (lines : List String) : Except String EagerFallbackTrace := do
  match lines with
  | hdr :: rest =>
    if hdr != "EAGER_FALLBACK_TRACE_V1" then
      throw s!"expected EAGER_FALLBACK_TRACE_V1, got '{hdr}'"
    let mut tr : EagerFallbackTrace := {}
    let mut sawH := false
    let mut sawK := false
    let mut sawS := false
    for ln in rest do
      let toks := splitToks ln
      match toks with
      | [] => pure ()
      | ["H", ds, pn, cd, rl, cm, cu] =>
        if sawH then throw "duplicate H line in EAGER_FALLBACK_TRACE_V1"
        tr := { tr with
          openDs := ← parseNatE ds "H.ds"
          perNBlocked := ← parseBoolE pn "H.pn"
          chunkEndCanDefer := ← parseBoolE cd "H.cd"
          reachedLookaheadEnd := ← parseBoolE rl "H.rl"
          claimedDiscardMask := ← parseNatE cm "H.cm"
          claimedUndecided := ← parseBoolE cu "H.cu" }
        sawH := true
      | ["K", same, rc, vp, se, sc, pu, ra, ba] =>
        if sawK then throw "duplicate K line in EAGER_FALLBACK_TRACE_V1"
        tr := { tr with
          clearSameNonNullDs := ← parseBoolE same "K.same"
          clearRectCount := ← parseNatE rc "K.rc"
          clearVpCovers := ← parseBoolE vp "K.vp"
          clearScEnabled := ← parseBoolE se "K.se"
          clearScCovers := ← parseBoolE sc "K.sc"
          clearPreservesUncleared := ← parseBoolE pu "K.pu"
          clearReqAspects := ← parseNatE ra "K.ra"
          clearBackingAspects := ← parseNatE ba "K.ba" }
        sawK := true
      | "S" :: xs =>
        if sawS then throw "duplicate S line in EAGER_FALLBACK_TRACE_V1"
        tr := { tr with steps := ← parseNatList xs "S" }
        sawS := true
      | _ => throw s!"unexpected EAGER_FALLBACK line: {ln}"
    if !sawH || !sawK then
      throw "incomplete EAGER_FALLBACK_TRACE_V1"
    pure tr
  | [] => throw "empty EAGER_FALLBACK trace"

def parseGeomAlignTraceV1 (lines : List String) : Except String GeomAlignTrace := do
  match lines with
  | hdr :: rest =>
    if hdr != "GEOM_ALIGN_TRACE_V1" then
      throw s!"expected GEOM_ALIGN_TRACE_V1, got '{hdr}'"
    let mut tr : GeomAlignTrace := {}
    let mut pts : Array GeomPt := #[]
    let mut sawA := false
    let mut sawB := false
    let mut sawF := false
    let mut sawG := false
    for ln in rest do
      let toks := splitToks ln
      match toks with
      | [] => pure ()
      | ["A", en, fn, clm] =>
        if sawA then throw "duplicate A line in GEOM_ALIGN_TRACE_V1"
        tr := { tr with
          alphaTestEnable := ← parseNatE en "A.en"
          alphaFunc := ← parseNatE fn "A.fn"
          claimedAlphaAlways := ← parseBoolE clm "A.clm" }
        sawA := true
      | ["B", en, sb, db, bo, sep, sba, dba, boa, clm] =>
        if sawB then throw "duplicate B line in GEOM_ALIGN_TRACE_V1"
        tr := { tr with
          blendEnable := ← parseNatE en "B.en"
          srcBlend := ← parseNatE sb "B.sb"
          dstBlend := ← parseNatE db "B.db"
          blendOp := ← parseNatE bo "B.bo"
          sepAlphaEnable := ← parseNatE sep "B.sep"
          srcBlendAlpha := ← parseNatE sba "B.sba"
          dstBlendAlpha := ← parseNatE dba "B.dba"
          blendOpAlpha := ← parseNatE boa "B.boa"
          claimedBlendOpaque := ← parseBoolE clm "B.clm" }
        sawB := true
      | ["F", cop, tci, ttf, ps, pvs, st, clm] =>
        if sawF then throw "duplicate F line in GEOM_ALIGN_TRACE_V1"
        tr := { tr with
          colorOp := ← parseNatE cop "F.cop"
          texCoordIndex := ← parseNatE tci "F.tci"
          texTransformFlags := ← parseNatE ttf "F.ttf"
          pointSpriteEnable := ← parseBoolE ps "F.ps"
          hasProgrammableVs := ← parseBoolE pvs "F.pvs"
          stage := ← parseNatE st "F.st"
          claimedFfpTexcoordOrd := ← parseNatE clm "F.clm" }
        sawF := true
      | ["G", strip, w, h, cull, cov, opOv] =>
        if sawG then throw "duplicate G line in GEOM_ALIGN_TRACE_V1"
        tr := { tr with
          isTriangleStrip := ← parseBoolE strip "G.strip"
          rtWidth := ← parseNatE w "G.w"
          rtHeight := ← parseNatE h "G.h"
          cullMode := ← parseNatE cull "G.cull"
          claimedCovered := ← parseBoolE cov "G.cov"
          claimedOpaqueOverwrite := ← parseBoolE opOv "G.opOv" }
        sawG := true
      | ["P", xn, xd, yn, yd] =>
        pts := pts.push {
          x := { num := ← parseIntE xn "P.xn", den := ← parseNatE xd "P.xd" }
          y := { num := ← parseIntE yn "P.yn", den := ← parseNatE yd "P.yd" } }
      | _ => throw s!"unexpected GEOM_ALIGN line: {ln}"
    if !sawA || !sawB || !sawF || !sawG then
      throw "incomplete GEOM_ALIGN_TRACE_V1"
    pure { tr with pts := pts.toList }
  | [] => throw "empty GEOM_ALIGN trace"

private def parsePairsNat : List String → String → Except String (List (Nat × Nat))
  | [], _ => .ok []
  | a :: b :: rest, ctx => do
    let x ← parseNatE a ctx
    let y ← parseNatE b ctx
    let tail ← parsePairsNat rest ctx
    pure ((x, y) :: tail)
  | [_], ctx => .error s!"odd pair count in {ctx}"

private def takePairsExact : Nat → List String → String →
    Except String (List (Nat × Nat) × List String)
  | 0, rest, _ => .ok ([], rest)
  | n + 1, a :: b :: rest, ctx => do
    let x ← parseNatE a ctx
    let y ← parseNatE b ctx
    let (tail, rem) ← takePairsExact n rest ctx
    pure ((x, y) :: tail, rem)
  | _ + 1, _, ctx => .error s!"truncated pair list in {ctx}"

private def takeTriplesExact : Nat → List String → String →
    Except String (List (Nat × Nat × Nat) × List String)
  | 0, rest, _ => .ok ([], rest)
  | n + 1, a :: b :: c :: rest, ctx => do
    let x ← parseNatE a ctx
    let y ← parseNatE b ctx
    let z ← parseNatE c ctx
    let (tail, rem) ← takeTriplesExact n rest ctx
    pure ((x, y, z) :: tail, rem)
  | _ + 1, _, ctx => .error s!"truncated triple list in {ctx}"

private def parseTriplesNat : List String → String → Except String (List (Nat × Nat × Nat))
  | [], _ => .ok []
  | a :: b :: c :: rest, ctx => do
    let x ← parseNatE a ctx
    let y ← parseNatE b ctx
    let z ← parseNatE c ctx
    let tail ← parseTriplesNat rest ctx
    pure ((x, y, z) :: tail)
  | _, ctx => .error s!"invalid triple count in {ctx}"

private def takeGeomPtsExact : Nat → List String → String →
    Except String (List GeomPt × List String)
  | 0, rest, _ => .ok ([], rest)
  | n + 1, xn :: xd :: yn :: yd :: rest, ctx => do
    let xN ← parseIntE xn ctx
    let xD ← parseNatE xd ctx
    let yN ← parseIntE yn ctx
    let yD ← parseNatE yd ctx
    let (tail, rem) ← takeGeomPtsExact n rest ctx
    pure ({ x := { num := xN, den := xD }, y := { num := yN, den := yD } } :: tail, rem)
  | _ + 1, _, ctx => .error s!"truncated geom point list in {ctx}"

def parseLoweringTraceV1 (lines : List String) : Except String LoweringTrace := do
  match lines with
  | hdr :: rest =>
    if hdr != "LOWERING_TRACE_V1" then
      throw s!"expected LOWERING_TRACE_V1, got '{hdr}'"
    let mut initUndef : List (Nat × Nat) := []
    let mut initMl : List Nat := []
    let mut liveOut : List (Nat × Nat × Nat) := []
    let mut d3d9 : Array D3d9Op := #[]
    let mut m4 : Array Metal4Op := #[]
    let mut pendingOpen := false
    let mut pendingNeedColors := 0
    let mut pendingColors : Array M4ColorAttach := #[]
    let mut pendingDs : Option M4DsAttach := none
    let mut pendingLp : List Nat := []
    let mut sawEnd := false
    for ln in rest do
      let toks := splitToks ln
      if toks.isEmpty then continue
      if sawEnd then throw s!"unexpected line after LOWERING_END: {ln}"
      match toks with
      | ["LOWERING_END", dCntS, mCntS] =>
        let expD ← parseNatE dCntS "LOWERING_END.d3d9"
        let expM ← parseNatE mCntS "LOWERING_END.metal4"
        if d3d9.size != expD || m4.size != expM then
          throw s!"LOWERING_END count mismatch (got {d3d9.size}/{m4.size}, exp {expD}/{expM})"
        sawEnd := true
      | "U" :: xs => initUndef := initUndef ++ (← parsePairsNat xs "U")
      | "ML" :: xs => initMl := initMl ++ (← parseNatList xs "ML")
      | "LO" :: xs =>
        let ps ← parsePairsNat xs "LO"
        liveOut := liveOut ++ (ps.map fun (t, a) => (t, a, 0))
      | "LOS" :: xs => liveOut := liveOut ++ (← parseTriplesNat xs "LOS")
      | ["DC", opS, r0, r1, r2, r3, ds, asp, fc, ct, zt, st] =>
        d3d9 := d3d9.push (.clear
          (← parseNatE opS "DC.op")
          [← parseNatE r0 "DC.r0", ← parseNatE r1 "DC.r1",
           ← parseNatE r2 "DC.r2", ← parseNatE r3 "DC.r3"]
          (← parseNatE ds "DC.ds")
          (← parseNatE asp "DC.asp")
          (← parseBoolE fc "DC.fc")
          (← parseNatE ct "DC.ct")
          (← parseNatE zt "DC.zt")
          (← parseNatE st "DC.st"))
      | ["DC", opS, r0, r1, r2, r3, ds, asp, fc, ct, zt, st, rs0, rs1, rs2, rs3, dsm] =>
        d3d9 := d3d9.push (.clear
          (← parseNatE opS "DC.op")
          [← parseNatE r0 "DC.r0", ← parseNatE r1 "DC.r1",
           ← parseNatE r2 "DC.r2", ← parseNatE r3 "DC.r3"]
          (← parseNatE ds "DC.ds")
          (← parseNatE asp "DC.asp")
          (← parseBoolE fc "DC.fc")
          (← parseNatE ct "DC.ct")
          (← parseNatE zt "DC.zt")
          (← parseNatE st "DC.st")
          [← parseNatE rs0 "DC.rs0", ← parseNatE rs1 "DC.rs1",
           ← parseNatE rs2 "DC.rs2", ← parseNatE rs3 "DC.rs3"]
          (← parseNatE dsm "DC.dsm"))
      | "DD" :: opS :: r0 :: r1 :: r2 :: r3 :: ds :: cwm :: wD :: wS ::
        foC :: foD :: foS :: rD :: rS :: hq :: nsS :: sampToks =>
        let ns ← parseNatE nsS "DD.nSamp"
        let (samp, rem) ← takePairsExact ns sampToks "DD.samp"
        if !rem.isEmpty then throw "extra tokens in DD line"
        d3d9 := d3d9.push (.draw
          (← parseNatE opS "DD.op")
          [← parseNatE r0 "DD.r0", ← parseNatE r1 "DD.r1",
           ← parseNatE r2 "DD.r2", ← parseNatE r3 "DD.r3"]
          (← parseNatE ds "DD.ds")
          (← parseNatE cwm "DD.cwm")
          (← parseBoolE wD "DD.wD")
          (← parseBoolE wS "DD.wS")
          (← parseNatE foC "DD.foC")
          (← parseBoolE foD "DD.foD")
          (← parseBoolE foS "DD.foS")
          (← parseBoolE rD "DD.rD")
          (← parseBoolE rS "DD.rS")
          (samp.map fun (t, a) => (t, a, 0))
          (← parseBoolE hq "DD.hq"))
      | "DD2" :: opS :: r0 :: r1 :: r2 :: r3 :: rs0 :: rs1 :: rs2 :: rs3 ::
        ds :: dsm :: cwm :: wD :: wS :: foC :: foD :: foS :: rD :: rS :: hq ::
        nsS :: sampToks =>
        let ns ← parseNatE nsS "DD2.nSamp"
        let (samp, rem) ← takeTriplesExact ns sampToks "DD2.samp"
        if !rem.isEmpty then throw "extra tokens in DD2 line"
        d3d9 := d3d9.push (.draw
          (← parseNatE opS "DD2.op")
          [← parseNatE r0 "DD2.r0", ← parseNatE r1 "DD2.r1",
           ← parseNatE r2 "DD2.r2", ← parseNatE r3 "DD2.r3"]
          (← parseNatE ds "DD2.ds")
          (← parseNatE cwm "DD2.cwm")
          (← parseBoolE wD "DD2.wD")
          (← parseBoolE wS "DD2.wS")
          (← parseNatE foC "DD2.foC")
          (← parseBoolE foD "DD2.foD")
          (← parseBoolE foS "DD2.foS")
          (← parseBoolE rD "DD2.rD")
          (← parseBoolE rS "DD2.rS")
          samp
          (← parseBoolE hq "DD2.hq")
          [← parseNatE rs0 "DD2.rs0", ← parseNatE rs1 "DD2.rs1",
           ← parseNatE rs2 "DD2.rs2", ← parseNatE rs3 "DD2.rs3"]
          (← parseNatE dsm "DD2.dsm"))
      | "DFW" :: opS :: aEn :: aFn :: sEn :: sFn :: twoS :: sCcw ::
        clip :: fill :: cull :: zEn :: zW :: zFn ::
        bEn :: sb :: db :: bo :: sep :: sba :: dba :: boa ::
        cwe0 :: cwe1 :: cwe2 :: cwe3 ::
        psDisc :: psWM :: vsOk :: hasD ::
        rtW :: rtH :: vpX :: vpY :: vpW :: vpH ::
        scEn :: scL :: scT :: scR :: scB ::
        isStrip :: nPtsS :: ptToks =>
        let opId ← parseNatE opS "DFW.op"
        let nPts ← parseNatE nPtsS "DFW.nPts"
        let (pts, rem) ← takeGeomPtsExact nPts ptToks "DFW.pts"
        if !rem.isEmpty then throw "extra tokens in DFW line"
        let fw : FullscreenWitness := {
          alphaTestEnable := ← parseNatE aEn "DFW.aEn"
          alphaFunc := ← parseNatE aFn "DFW.aFn"
          stencilEnable := ← parseNatE sEn "DFW.sEn"
          stencilFunc := ← parseNatE sFn "DFW.sFn"
          twoSided := ← parseNatE twoS "DFW.twoS"
          stencilCcwFunc := ← parseNatE sCcw "DFW.sCcw"
          clipPlaneEnable := ← parseNatE clip "DFW.clip"
          fillMode := ← parseNatE fill "DFW.fill"
          cullMode := ← parseNatE cull "DFW.cull"
          zEnable := ← parseNatE zEn "DFW.zEn"
          zWriteEnable := ← parseNatE zW "DFW.zW"
          zFunc := ← parseNatE zFn "DFW.zFn"
          blendEnable := ← parseNatE bEn "DFW.bEn"
          srcBlend := ← parseNatE sb "DFW.sb"
          dstBlend := ← parseNatE db "DFW.db"
          blendOp := ← parseNatE bo "DFW.bo"
          sepAlpha := ← parseNatE sep "DFW.sep"
          srcBlendAlpha := ← parseNatE sba "DFW.sba"
          dstBlendAlpha := ← parseNatE dba "DFW.dba"
          blendOpAlpha := ← parseNatE boa "DFW.boa"
          cwe := [← parseNatE cwe0 "DFW.cwe0", ← parseNatE cwe1 "DFW.cwe1",
                  ← parseNatE cwe2 "DFW.cwe2", ← parseNatE cwe3 "DFW.cwe3"]
          psUsesDiscard := ← parseBoolE psDisc "DFW.psDisc"
          psWrittenMask := ← parseNatE psWM "DFW.psWM"
          vsPassThroughOrPosT := ← parseBoolE vsOk "DFW.vsOk"
          hasDepth := ← parseBoolE hasD "DFW.hasD"
          rtW := ← parseNatE rtW "DFW.rtW"
          rtH := ← parseNatE rtH "DFW.rtH"
          vpX := ← parseNatE vpX "DFW.vpX"
          vpY := ← parseNatE vpY "DFW.vpY"
          vpW := ← parseNatE vpW "DFW.vpW"
          vpH := ← parseNatE vpH "DFW.vpH"
          scEnable := ← parseNatE scEn "DFW.scEn"
          scLeft := ← parseIntE scL "DFW.scL"
          scTop := ← parseIntE scT "DFW.scT"
          scRight := ← parseIntE scR "DFW.scR"
          scBottom := ← parseIntE scB "DFW.scB"
          isStrip := ← parseBoolE isStrip "DFW.isStrip"
          pts := pts }
        if d3d9.isEmpty then throw "DFW without preceding DD/DD2"
        let lastIdx := d3d9.size - 1
        match d3d9[lastIdx]! with
        | .draw dOp rts ds cwm wD wS foC foD foS rD rS samp hq rtSubs dsm _ =>
          if dOp != opId then throw s!"DFW opId mismatch (expected {dOp}, got {opId})"
          d3d9 := d3d9.set! lastIdx (.draw dOp rts ds cwm wD wS foC foD foS rD rS samp hq rtSubs dsm (some fw))
        | _ => throw "DFW must immediately follow DD/DD2"
      | ["DS", opS, st, sa, dt, da, fo, vt] =>
        d3d9 := d3d9.push (.surfaceOp
          (← parseNatE opS "DS.op")
          (← parseNatE st "DS.st")
          (← parseNatE sa "DS.sa")
          (← parseNatE dt "DS.dt")
          (← parseNatE da "DS.da")
          (← parseBoolE fo "DS.fo")
          (← parseNatE vt "DS.vt"))
      | ["DS", opS, st, sa, dt, da, fo, vt, ssm, dsm] =>
        d3d9 := d3d9.push (.surfaceOp
          (← parseNatE opS "DS.op")
          (← parseNatE st "DS.st")
          (← parseNatE sa "DS.sa")
          (← parseNatE dt "DS.dt")
          (← parseNatE da "DS.da")
          (← parseBoolE fo "DS.fo")
          (← parseNatE vt "DS.vt")
          (← parseNatE ssm "DS.ssm")
          (← parseNatE dsm "DS.dsm"))
      | ["DQ", opS] => d3d9 := d3d9.push (.query (← parseNatE opS "DQ.op"))
      | ["DR", opS, st] =>
        d3d9 := d3d9.push (.readback (← parseNatE opS "DR.op") (← parseNatE st "DR.st"))
      | ["DR", opS, st, ss, ssm] =>
        d3d9 := d3d9.push (.readback
          (← parseNatE opS "DR.op")
          (← parseNatE st "DR.st")
          (← parseNatE ss "DR.ss")
          (← parseNatE ssm "DR.ssm"))
      | ["DP", opS, st, ads, db, dd] =>
        d3d9 := d3d9.push (.present
          (← parseNatE opS "DP.op")
          (← parseNatE st "DP.st")
          (← parseNatE ads "DP.ads")
          (← parseBoolE db "DP.db")
          (← parseBoolE dd "DP.dd"))
      | ["DP", opS, st, ads, db, dd, ss, ssm] =>
        d3d9 := d3d9.push (.present
          (← parseNatE opS "DP.op")
          (← parseNatE st "DP.st")
          (← parseNatE ads "DP.ads")
          (← parseBoolE db "DP.db")
          (← parseBoolE dd "DP.dd")
          (← parseNatE ss "DP.ss")
          (← parseNatE ssm "DP.ssm"))
      | ["MB", pm, cm, dv] =>
        m4 := m4.push (.barrier
          (← parseNatE pm "MB.pm") (← parseNatE cm "MB.cm") (← parseBoolE dv "MB.dv"))
      | ["MFU", sl, pm] =>
        m4 := m4.push (.fenceUpdate (← parseNatE sl "MFU.sl") (← parseNatE pm "MFU.pm"))
      | ["MFW", sl, cm] =>
        m4 := m4.push (.fenceWait (← parseNatE sl "MFW.sl") (← parseNatE cm "MFW.cm"))
      | ["MPM", tid] => m4 := m4.push (.promoteMemoryless (← parseNatE tid "MPM.tid"))
      | "MO" :: ncS :: hDsS :: dsT :: hD :: dL :: dSt :: dCo :: dCt ::
        hS :: sL :: sSt :: sCo :: sCt :: dsMl :: nLpS :: lpToks =>
        if pendingOpen then throw "nested MO before previous MC lines completed"
        let nc ← parseNatE ncS "MO.nc"
        let nLp ← parseNatE nLpS "MO.nLp"
        if lpToks.length != nLp then throw "MO logToPhys count mismatch"
        let dsOpt : Option M4DsAttach ←
          if (← parseBoolE hDsS "MO.hasDs") then
            pure (some {
              texId := ← parseNatE dsT "MO.dsT"
              hasDepth := ← parseBoolE hD "MO.hD"
              dLoad := ← parseNatE dL "MO.dL"
              dStore := ← parseNatE dSt "MO.dSt"
              dClearOp := ← parseNatE dCo "MO.dCo"
              dClearTag := ← parseNatE dCt "MO.dCt"
              hasStencil := ← parseBoolE hS "MO.hS"
              sLoad := ← parseNatE sL "MO.sL"
              sStore := ← parseNatE sSt "MO.sSt"
              sClearOp := ← parseNatE sCo "MO.sCo"
              sClearTag := ← parseNatE sCt "MO.sCt"
              isMemoryless := ← parseBoolE dsMl "MO.dsMl" })
          else pure none
        let lp ← parseNatList lpToks "MO.lp"
        if nc == 0 then
          m4 := m4.push (.openPass [] dsOpt lp)
        else
          pendingOpen := true
          pendingNeedColors := nc
          pendingColors := #[]
          pendingDs := dsOpt
          pendingLp := lp
      | "MO2" :: ncS :: hDsS :: dsT :: hD :: dL :: dSt :: dCo :: dCt ::
        hS :: sL :: sSt :: sCo :: sCt :: dsMl :: dsm :: nLpS :: lpToks =>
        if pendingOpen then throw "nested MO2 before previous MC lines completed"
        let nc ← parseNatE ncS "MO2.nc"
        let nLp ← parseNatE nLpS "MO2.nLp"
        if lpToks.length != nLp then throw "MO2 logToPhys count mismatch"
        let dsOpt : Option M4DsAttach ←
          if (← parseBoolE hDsS "MO2.hasDs") then
            pure (some {
              texId := ← parseNatE dsT "MO2.dsT"
              hasDepth := ← parseBoolE hD "MO2.hD"
              dLoad := ← parseNatE dL "MO2.dL"
              dStore := ← parseNatE dSt "MO2.dSt"
              dClearOp := ← parseNatE dCo "MO2.dCo"
              dClearTag := ← parseNatE dCt "MO2.dCt"
              hasStencil := ← parseBoolE hS "MO2.hS"
              sLoad := ← parseNatE sL "MO2.sL"
              sStore := ← parseNatE sSt "MO2.sSt"
              sClearOp := ← parseNatE sCo "MO2.sCo"
              sClearTag := ← parseNatE sCt "MO2.sCt"
              isMemoryless := ← parseBoolE dsMl "MO2.dsMl"
              subMask := ← parseNatE dsm "MO2.dsm" })
          else pure none
        let lp ← parseNatList lpToks "MO2.lp"
        if nc == 0 then
          m4 := m4.push (.openPass [] dsOpt lp)
        else
          pendingOpen := true
          pendingNeedColors := nc
          pendingColors := #[]
          pendingDs := dsOpt
          pendingLp := lp
      | ["MC", tid, la, sa, co, ct, ml] =>
        if !pendingOpen then throw "MC without preceding MO"
        pendingColors := pendingColors.push {
          texId := ← parseNatE tid "MC.tid"
          loadAct := ← parseNatE la "MC.la"
          storeAct := ← parseNatE sa "MC.sa"
          clearOpId := ← parseNatE co "MC.co"
          clearTag := ← parseNatE ct "MC.ct"
          isMemoryless := ← parseBoolE ml "MC.ml" }
        if pendingColors.size == pendingNeedColors then
          m4 := m4.push (.openPass pendingColors.toList pendingDs pendingLp)
          pendingOpen := false
          pendingNeedColors := 0
          pendingColors := #[]
          pendingDs := none
          pendingLp := []
      | ["MC", tid, la, sa, co, ct, ml, sm] =>
        if !pendingOpen then throw "MC without preceding MO"
        pendingColors := pendingColors.push {
          texId := ← parseNatE tid "MC.tid"
          loadAct := ← parseNatE la "MC.la"
          storeAct := ← parseNatE sa "MC.sa"
          clearOpId := ← parseNatE co "MC.co"
          clearTag := ← parseNatE ct "MC.ct"
          isMemoryless := ← parseBoolE ml "MC.ml"
          subMask := ← parseNatE sm "MC.sm" }
        if pendingColors.size == pendingNeedColors then
          m4 := m4.push (.openPass pendingColors.toList pendingDs pendingLp)
          pendingOpen := false
          pendingNeedColors := 0
          pendingColors := #[]
          pendingDs := none
          pendingLp := []
      | ["MC", tid, la, sa, co, ct, ml, sm, rtid] =>
        if !pendingOpen then throw "MC without preceding MO"
        pendingColors := pendingColors.push {
          texId := ← parseNatE tid "MC.tid"
          loadAct := ← parseNatE la "MC.la"
          storeAct := ← parseNatE sa "MC.sa"
          clearOpId := ← parseNatE co "MC.co"
          clearTag := ← parseNatE ct "MC.ct"
          isMemoryless := ← parseBoolE ml "MC.ml"
          subMask := ← parseNatE sm "MC.sm"
          resolveTexId := ← parseNatE rtid "MC.rtid" }
        if pendingColors.size == pendingNeedColors then
          m4 := m4.push (.openPass pendingColors.toList pendingDs pendingLp)
          pendingOpen := false
          pendingNeedColors := 0
          pendingColors := #[]
          pendingDs := none
          pendingLp := []
      | ["MC", tid, la, sa, co, ct, ml, sm, rtid, pfmt, srgb] =>
        if !pendingOpen then throw "MC without preceding MO"
        pendingColors := pendingColors.push {
          texId := ← parseNatE tid "MC.tid"
          loadAct := ← parseNatE la "MC.la"
          storeAct := ← parseNatE sa "MC.sa"
          clearOpId := ← parseNatE co "MC.co"
          clearTag := ← parseNatE ct "MC.ct"
          isMemoryless := ← parseBoolE ml "MC.ml"
          subMask := ← parseNatE sm "MC.sm"
          resolveTexId := ← parseNatE rtid "MC.rtid"
          pixelFormat := ← parseNatE pfmt "MC.pfmt"
          isSrgb := ← parseBoolE srgb "MC.srgb" }
        if pendingColors.size == pendingNeedColors then
          m4 := m4.push (.openPass pendingColors.toList pendingDs pendingLp)
          pendingOpen := false
          pendingNeedColors := 0
          pendingColors := #[]
          pendingDs := none
          pendingLp := []
      | "MS" :: nLpS :: restToks =>
        let nLp ← parseNatE nLpS "MS.nLp"
        if restToks.length < nLp + 1 then throw "MS truncated"
        let lp ← parseNatList (restToks.take nLp) "MS.lp"
        let after := restToks.drop nLp
        match after with
        | nTpS :: tpToks =>
          let nTp ← parseNatE nTpS "MS.nTp"
          if tpToks.length != nTp then throw "MS tileReadPhys count mismatch"
          m4 := m4.push (.setSubpassMap lp (← parseNatList tpToks "MS.tp"))
        | [] => throw "MS missing nTp"
      | "MD" :: opS :: cwm :: wD :: wS :: foC :: foD :: foS :: rD :: rS :: hq :: nExtS :: restToks =>
        let nExt ← parseNatE nExtS "MD.nExt"
        let (ext, afterExt) ← takePairsExact nExt restToks "MD.ext"
        match afterExt with
        | nTileS :: tileToks =>
          let nTile ← parseNatE nTileS "MD.nTile"
          if tileToks.length != nTile then throw "MD tileReads count mismatch"
          let tiles ← parseNatList tileToks "MD.tiles"
          m4 := m4.push (.draw
            (← parseNatE opS "MD.op")
            (← parseNatE cwm "MD.cwm")
            (← parseBoolE wD "MD.wD")
            (← parseBoolE wS "MD.wS")
            (← parseNatE foC "MD.foC")
            (← parseBoolE foD "MD.foD")
            (← parseBoolE foS "MD.foS")
            (← parseBoolE rD "MD.rD")
            (← parseBoolE rS "MD.rS")
            (ext.map fun (t, a) => (t, a, 0))
            tiles
            (← parseBoolE hq "MD.hq"))
        | [] => throw "MD missing nTile"
      | "MD2" :: opS :: cwm :: wD :: wS :: foC :: foD :: foS :: rD :: rS :: hq :: nExtS :: restToks =>
        let nExt ← parseNatE nExtS "MD2.nExt"
        let (ext, afterExt) ← takeTriplesExact nExt restToks "MD2.ext"
        match afterExt with
        | nTileS :: restTile =>
          let nTile ← parseNatE nTileS "MD2.nTile"
          if restTile.length < nTile + 1 then throw "MD2 truncated after nTile"
          let tiles ← parseNatList (restTile.take nTile) "MD2.tiles"
          let afterTile := restTile.drop nTile
          match afterTile with
          | nStiS :: stiToks =>
            let nSti ← parseNatE nStiS "MD2.nSti"
            let (sti, rem) ← takePairsExact nSti stiToks "MD2.sti"
            if !rem.isEmpty then throw "extra tokens in MD2 line"
            m4 := m4.push (.draw
              (← parseNatE opS "MD2.op")
              (← parseNatE cwm "MD2.cwm")
              (← parseBoolE wD "MD2.wD")
              (← parseBoolE wS "MD2.wS")
              (← parseNatE foC "MD2.foC")
              (← parseBoolE foD "MD2.foD")
              (← parseBoolE foS "MD2.foS")
              (← parseBoolE rD "MD2.rD")
              (← parseBoolE rS "MD2.rS")
              ext tiles
              (← parseBoolE hq "MD2.hq")
              (some sti))
          | [] => throw "MD2 missing nSti"
        | [] => throw "MD2 missing nTile"
      | ["MPC", opS, asp, ct, zt, st] =>
        m4 := m4.push (.partialClear
          (← parseNatE opS "MPC.op")
          (← parseNatE asp "MPC.asp")
          (← parseNatE ct "MPC.ct")
          (← parseNatE zt "MPC.zt")
          (← parseNatE st "MPC.st")
          false)
      | ["MPC", opS, asp, ct, zt, st, fcS] =>
        m4 := m4.push (.partialClear
          (← parseNatE opS "MPC.op")
          (← parseNatE asp "MPC.asp")
          (← parseNatE ct "MPC.ct")
          (← parseNatE zt "MPC.zt")
          (← parseNatE st "MPC.st")
          (← parseBoolE fcS "MPC.fc"))
      | "MX" :: fd :: fs :: nFcS :: fcToks =>
        let nFc ← parseNatE nFcS "MX.nFc"
        if fcToks.length != nFc then throw "MX finalColors count mismatch"
        m4 := m4.push (.closePass
          (← parseNatList fcToks "MX.fc")
          (← parseNatE fd "MX.fd")
          (← parseNatE fs "MX.fs"))
      | ["MXB", opS, st, sa, dt, da, fo, vt] =>
        m4 := m4.push (.computeBlit
          (← parseNatE opS "MXB.op")
          (← parseNatE st "MXB.st")
          (← parseNatE sa "MXB.sa")
          (← parseNatE dt "MXB.dt")
          (← parseNatE da "MXB.da")
          (← parseBoolE fo "MXB.fo")
          (← parseNatE vt "MXB.vt")
          1)
      | ["MXB", opS, st, sa, dt, da, fo, vt, sb] =>
        m4 := m4.push (.computeBlit
          (← parseNatE opS "MXB.op")
          (← parseNatE st "MXB.st")
          (← parseNatE sa "MXB.sa")
          (← parseNatE dt "MXB.dt")
          (← parseNatE da "MXB.da")
          (← parseBoolE fo "MXB.fo")
          (← parseNatE vt "MXB.vt")
          (← parseNatE sb "MXB.sb"))
      | ["MXB", opS, st, sa, dt, da, fo, vt, sb, ssm, dsm] =>
        m4 := m4.push (.computeBlit
          (← parseNatE opS "MXB.op")
          (← parseNatE st "MXB.st")
          (← parseNatE sa "MXB.sa")
          (← parseNatE dt "MXB.dt")
          (← parseNatE da "MXB.da")
          (← parseBoolE fo "MXB.fo")
          (← parseNatE vt "MXB.vt")
          (← parseNatE sb "MXB.sb")
          (← parseNatE ssm "MXB.ssm")
          (← parseNatE dsm "MXB.dsm"))
      | ["MQ", opS] => m4 := m4.push (.query (← parseNatE opS "MQ.op"))
      | ["MR", opS, st] =>
        m4 := m4.push (.readback (← parseNatE opS "MR.op") (← parseNatE st "MR.st"))
      | ["MR", opS, st, ss, ssm] =>
        m4 := m4.push (.readback
          (← parseNatE opS "MR.op")
          (← parseNatE st "MR.st")
          (← parseNatE ss "MR.ss")
          (← parseNatE ssm "MR.ssm"))
      | ["MP", opS, st, ads, db, dd] =>
        m4 := m4.push (.present
          (← parseNatE opS "MP.op")
          (← parseNatE st "MP.st")
          (← parseNatE ads "MP.ads")
          (← parseBoolE db "MP.db")
          (← parseBoolE dd "MP.dd"))
      | ["MP", opS, st, ads, db, dd, ss, ssm] =>
        m4 := m4.push (.present
          (← parseNatE opS "MP.op")
          (← parseNatE st "MP.st")
          (← parseNatE ads "MP.ads")
          (← parseBoolE db "MP.db")
          (← parseBoolE dd "MP.dd")
          (← parseNatE ss "MP.ss")
          (← parseNatE ssm "MP.ssm"))
      | _ => throw s!"unexpected LOWERING line: {ln}"
    if pendingOpen then throw "unterminated MO (missing MC lines)"
    if !sawEnd then throw "missing LOWERING_END terminator"
    pure {
      initUndef := initUndef
      initMemoryless := initMl
      liveOut := liveOut
      d3d9Ops := d3d9.toList
      metal4Ops := m4.toList }
  | [] => throw "empty LOWERING trace"

end Dxmt9TbdrValidator
