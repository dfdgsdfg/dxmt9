import Dxmt9TbdrValidator.TbdrLang
import Dxmt9TbdrValidator.IslandComposeValidator
import Dxmt9TbdrValidator.EagerFallbackValidator
import Dxmt9TbdrValidator.GeomAlignValidator

/-!
# Line-Oriented Trace Parser (`Dxmt9TbdrValidator.Parser`)

Parses `DAG_TRACE_V1`, `REORDER_TRACE_V1`, `FUSION_TRACE_V1`, `PS_COORD_TRACE_V1`,
`ISLAND_COMPOSE_TRACE_V1`, `EAGER_FALLBACK_TRACE_V1`, and `GEOM_ALIGN_TRACE_V1`.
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
    for ln in rest do
      let toks := splitToks ln
      match toks with
      | [] => pure ()
      | ["T", hS, oS, mS] =>
        tracked := tracked.push {
          handle := ← parseNatE hS "T.h",
          owningId := ← parseNatE oS "T.o",
          crossFrameDiscardMask := ← parseNatE mS "T.m" }
      | "E" :: evToks =>
        events := events.push (← parseEventToks evToks)
      | _ => throw s!"unexpected DAG line: {ln}"
    pure { tracked := tracked.toList, events := events.toList }
  | [] => throw "empty DAG trace"

def parseReorderTraceV1 (lines : List String) : Except String ReorderTrace := do
  match lines with
  | hdr :: rest =>
    if hdr != "REORDER_TRACE_V1" then throw s!"expected REORDER_TRACE_V1, got '{hdr}'"
    let mut events : Array DagEventTrace := #[]
    let mut order : List Nat := []
    let mut sawOrder := false
    for ln in rest do
      let toks := splitToks ln
      match toks with
      | [] => pure ()
      | "E" :: evToks => events := events.push (← parseEventToks evToks)
      | "O" :: ordToks =>
        order := ← parseNatList ordToks "O"
        sawOrder := true
      | _ => throw s!"unexpected REORDER line: {ln}"
    if !sawOrder then throw "missing O line in REORDER_TRACE_V1"
    pure { events := events.toList, order := order }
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
    for ln in rest do
      let toks := splitToks ln
      match toks with
      | [] => pure ()
      | ["P", elS, warS, scS, pcS, consS, elidS] =>
        plan := {
          plan with
          eligible := ← parseBoolE elS "P.el"
          rejectedByWarAlias := ← parseBoolE warS "P.war"
          stageCount := ← parseNatE scS "P.sc"
          physicalColorCount := ← parseNatE pcS "P.pc"
          consumedViaTilePhysicalMask := ← parseNatE consS "P.cons"
          elidedStorePhysicalMask := ← parseNatE elidS "P.elid" }
        sawPlan := true
      | "PR" :: xs => plan := { plan with physicalRtHandles := ← parseNatList xs "PR" }
      | "PO" :: xs => plan := { plan with physicalOwningIds := ← parseNatList xs "PO" }
      | "PL" :: xs => plan := { plan with physicalLiveAfterChain := ← parseBoolList xs "PL" }
      | "TC" :: xs => plan := { plan with tileReadCount := ← parseNatList xs "TC" }
      | "LP" :: spS :: xs =>
        let sp ← parseNatE spS "LP.sp"
        if sp >= 4 || xs.length != 8 then throw "bad LP line"
        lp := lp.set! sp (← parseNatList xs "LP")
      | "TL" :: spS :: xs =>
        let sp ← parseNatE spS "TL.sp"
        if sp >= 4 || xs.length != 4 then throw "bad TL line"
        tl := tl.set! sp (← parseNatList xs "TL")
      | "S" :: caS :: r1S :: uvS :: ntS :: trToks =>
        let nt ← parseNatE ntS "S.nt"
        if trToks.length != nt then throw "S tileRead count mismatch"
        stages := stages.push {
          rts := List.replicate 4 {}
          clearAspects := ← parseNatE caS "S.ca"
          readsOnlyPixelAligned1To1 := ← parseBoolE r1S "S.r1"
          usesVertexSampleOnFused := ← parseBoolE uvS "S.uv"
          tileReadOwningIds := ← parseNatList trToks "S.tr" }
      | ["SM", idxS, hS, oS, wS, htS, scS, lvS] =>
        if stages.isEmpty then throw "SM before S"
        let sIdx ← parseNatE idxS "SM.idx"
        if sIdx >= 4 then throw "SM.idx out of range"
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
        if stages.isEmpty then throw "E before S in FUSION_TRACE_V1"
        let last := stages.size - 1
        stages := stages.set! last { stages[last]! with pass := ← parseEventToks evToks }
      | _ => throw s!"unexpected FUSION line: {ln}"
    if !sawPlan then throw "missing P line in FUSION_TRACE_V1"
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
    for ln in rest do
      let toks := splitToks ln
      match toks with
      | [] => pure ()
      | ["H", psS, majS] =>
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
      | _ => throw s!"unexpected PS_COORD line: {ln}"
    if !sawHeader then throw "missing H line in PS_COORD_TRACE_V1"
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
    for ln in rest do
      let toks := splitToks ln
      match toks with
      | [] => pure ()
      | ["B", pq, ub, ur, blk] =>
        tr := { tr with
          hasPrefixQuery := ← parseBoolE pq "B.pq"
          hasUmaBank := ← parseBoolE ub "B.ub"
          hasUmaRing := ← parseBoolE ur "B.ur"
          claimedBlockerOrd := ← parseNatE blk "B.blk" }
        sawB := true
      | ["C", po, op, hv, ed, hd, pd, cd, ec, hc, pc, cc] =>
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
        tr := { tr with order := ← parseNatList xs "O" }
        sawO := true
      | "LB" :: xs =>
        tr := { tr with baseLiveFlags := ← parseBoolList xs "LB" }
      | "LC" :: xs =>
        tr := { tr with claimedLiveFlags := ← parseBoolList xs "LC" }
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
    for ln in rest do
      let toks := splitToks ln
      match toks with
      | [] => pure ()
      | ["H", ds, pn, cd, rl, cm, cu] =>
        tr := { tr with
          openDs := ← parseNatE ds "H.ds"
          perNBlocked := ← parseBoolE pn "H.pn"
          chunkEndCanDefer := ← parseBoolE cd "H.cd"
          reachedLookaheadEnd := ← parseBoolE rl "H.rl"
          claimedDiscardMask := ← parseNatE cm "H.cm"
          claimedUndecided := ← parseBoolE cu "H.cu" }
        sawH := true
      | ["K", same, rc, vp, se, sc, pu, ra, ba] =>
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
        tr := { tr with steps := ← parseNatList xs "S" }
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
        tr := { tr with
          alphaTestEnable := ← parseNatE en "A.en"
          alphaFunc := ← parseNatE fn "A.fn"
          claimedAlphaAlways := ← parseBoolE clm "A.clm" }
        sawA := true
      | ["B", en, sb, db, bo, sep, sba, dba, boa, clm] =>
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

end Dxmt9TbdrValidator
