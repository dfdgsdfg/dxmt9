import Dxmt9AirValidator.Parser
import Dxmt9MslValidator.OptValidator
import Dxmt9MslValidator.AbiContract
import Dxmt9MslValidator.AbiValidator
import Dxmt9MslValidator.MslAbi
import Dxmt9MslValidator.MslLang
import Dxmt9MslValidator.MslValidator
import Dxmt9MslValidator.PpNarrowValidator

/-!
# Certified MSL & SSA Front-End Validator — `OPT_TRACE_V1`, `ABI_TRACE_V1`, `MSL_TRACE_V1` Parsers

Reuses `Dxmt9AirValidator.parseIrModuleLines` directly with zero parser duplication.
Fails closed on any malformed or out-of-range record.
-/

namespace Dxmt9MslValidator

open Dxmt9AirValidator

structure ParsedOptTrace where
  mode : MathMode
  preIr : IrModule
  postIr : IrModule
  witness : OptWitness
  deriving Repr

structure ParsedAbiTrace where
  mode : MathMode
  cfg : AbiInputConfig
  abi : AbiContractSummary
  preIr : IrModule
  midIr : IrModule
  postIr : IrModule
  abiWitness : AbiWitness
  optWitness : OptWitness
  deriving Repr

structure ParsedMslTrace where
  mode : MathMode
  ir : IrModule
  prog : MslProgram
  deriving Repr

structure ParsedPpTrace where
  mode : MathMode
  preIr : IrModule
  postIr : IrModule
  witness : PpWitness
  deriving Repr

private def parseModeLine (ln : String) : Except String MathMode :=
  match splitToks ln with
  | ["MODE", "strict"] => .ok .strict
  | ["MODE", "fastMath"] => .ok .fastMath
  | other => .error s!"expected MODE strict|fastMath, got {other}"

private def parseOptWitnessLines (lines : List String) : Except String (OptWitness × List String) := do
  let mut postToPreBlock : Array Nat := #[]
  let mut postToPreVal : Array (Option Nat) := #[]
  let mut demandedPost : Array Nat := #[]
  let mut domPre : Array (List Nat) := #[]
  let mut preSplitIr : Option IrModule := none
  let mut demandedPreSplit : Option (Array Nat) := none
  let mut splitSteps : List (Nat × Nat × Nat) := []
  let mut rem := lines
  let mut done := false
  while !done do
    match rem with
    | [] => throw "missing END_OPT_WITNESS"
    | ln :: tl =>
      rem := tl
      match splitToks ln with
      | ["END_OPT_WITNESS"] => done := true
      | "POST_TO_PRE_BLOCK" :: nTok :: toks =>
        let n ← parseNatTok nTok
        if toks.length != n then throw "POST_TO_PRE_BLOCK length mismatch"
        postToPreBlock ← parseNatArray toks
      | "POST_TO_PRE_VAL" :: nTok :: toks =>
        let n ← parseNatTok nTok
        if toks.length != n then throw "POST_TO_PRE_VAL length mismatch"
        postToPreVal ← parseOptNatArray toks
      | "DEMANDED_POST" :: nTok :: toks =>
        let n ← parseNatTok nTok
        if toks.length != n then throw "DEMANDED_POST length mismatch"
        demandedPost ← parseNatArray toks
      | ["DOM_PRE", nTok] =>
        let n ← parseNatTok nTok
        let mut arr : Array (List Nat) := #[]
        for _ in List.range n do
          match rem with
          | [] => throw "truncated DOM_PRE"
          | dln :: dtl =>
            rem := dtl
            match splitToks dln with
            | "DOM" :: _ :: kTok :: dtoks =>
              let k ← parseNatTok kTok
              if dtoks.length != k then throw "DOM entry length mismatch"
              let ds ← parseNatArray dtoks
              arr := arr.push ds.toList
            | other => throw s!"expected DOM line, got {other}"
        domPre := arr
      | ["PRE_SPLIT_IR"] =>
        let (midIr, rem') ← parseIrModuleLines rem
        preSplitIr := some midIr
        rem := rem'
      | "DEMANDED_PRE_SPLIT" :: nTok :: toks =>
        let n ← parseNatTok nTok
        if toks.length != n then throw "DEMANDED_PRE_SPLIT length mismatch"
        let arr ← parseNatArray toks
        demandedPreSplit := some arr
      | ["SPLIT_STEPS", nTok] =>
        let n ← parseNatTok nTok
        let mut stepsRev : List (Nat × Nat × Nat) := []
        for _ in List.range n do
          match rem with
          | [] => throw "truncated SPLIT_STEPS"
          | sln :: stl =>
            rem := stl
            match splitToks sln with
            | ["SPLIT_STEP", cTok, tTok, pTok] =>
              let c ← parseNatTok cTok
              let t ← parseNatTok tTok
              let p ← parseNatTok pTok
              stepsRev := (c, t, p) :: stepsRev
            | other => throw s!"expected SPLIT_STEP line, got {other}"
        splitSteps := stepsRev.reverse
      | other => throw s!"invalid OPT_WITNESS line: {other}"
  return ({ postToPreBlock, postToPreVal, demandedPost, domPre, preSplitIr, demandedPreSplit, splitSteps }, rem)

def parseOptTraceV1 (rawLines : List String) : Except String ParsedOptTrace := do
  let lines := rawLines.filter (fun s => !s.trimAscii.toString.isEmpty)
  match lines with
  | "OPT_TRACE_V1" :: modeLn :: "PRE_IR" :: rest0 =>
    let mode ← parseModeLine modeLn
    let (preIr, rest1) ← parseIrModuleLines rest0
    match rest1 with
    | "POST_IR" :: rest2 =>
      let (postIr, rest3) ← parseIrModuleLines rest2
      match rest3 with
      | "OPT_WITNESS" :: rest4 =>
        let (witness, rest5) ← parseOptWitnessLines rest4
        if !rest5.isEmpty then throw s!"unexpected trailing lines after END_OPT_WITNESS: {rest5.length}"
        return { mode, preIr, postIr, witness }
      | _ => throw "expected OPT_WITNESS section"
    | _ => throw "expected POST_IR section"
  | _ => throw "expected OPT_TRACE_V1 header"

private def parseAbiWitnessLines (lines : List String) : Except String (AbiWitness × List String) := do
  let mut midToPreVal : Array (Option Nat) := #[]
  let mut midToPreBlock : Array (Option Nat) := #[]
  let mut rem := lines
  let mut done := false
  while !done do
    match rem with
    | [] => throw "missing END_ABI_WITNESS"
    | ln :: tl =>
      rem := tl
      match splitToks ln with
      | ["END_ABI_WITNESS"] => done := true
      | "MID_TO_PRE_VAL" :: nTok :: toks =>
        let n ← parseNatTok nTok
        if toks.length != n then throw "MID_TO_PRE_VAL length mismatch"
        midToPreVal ← parseOptNatArray toks
      | "MID_TO_PRE_BLOCK" :: nTok :: toks =>
        let n ← parseNatTok nTok
        if toks.length != n then throw "MID_TO_PRE_BLOCK length mismatch"
        midToPreBlock ← parseOptNatArray toks
      | other => throw s!"invalid ABI_WITNESS line: {other}"
  return ({ midToPreVal, midToPreBlock }, rem)

def parseAbiTraceV1 (rawLines : List String) : Except String ParsedAbiTrace := do
  let lines := rawLines.filter (fun s => !s.trimAscii.toString.isEmpty)
  match lines with
  | "ABI_TRACE_V1" :: modeLn :: inLn :: tilesLn :: contractLn :: "PRE_ABI_IR" :: rest0 =>
    let mode ← parseModeLine modeLn
    let fusedTilePairs ← match splitToks tilesLn with
      | "ABI_INPUT_TILES" :: cntTok :: pToks => do
        let cnt ← parseNatTok cntTok
        parsePairs cnt pToks
      | other => throw s!"expected ABI_INPUT_TILES line, got {other}"
    let cfg ← match splitToks inLn with
      | ["ABI_INPUT", a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14,
         a15, a16, a17, a18, a19, a20, a21, a22, a23, a24, a25, a26, a27, a28, a29] =>
        pure {
          isVs := ← parseBoolTok a1, major := ← parseNatTok a2,
          isRawBufferPull := ← parseBoolTok a3, useDirectBanks := ← parseBoolTok a4,
          useCompactInt := ← parseBoolTok a5, useFunctionConstants := ← parseBoolTok a6,
          forceWhiteSamplerMask := ← parseNatTok a7, boundTextureMask := ← parseNatTok a8,
          sampledDepthMask := ← parseNatTok a9, shadowCompareMask := ← parseNatTok a10,
          halfSampleSafeMask := ← parseNatTok a11, fetch4SamplerMask := ← parseNatTok a12,
          x8AlphaOneMask := ← parseNatTok a13, floatRtOneFillPacked := ← parseNatTok a14,
          flipSample2D := ← parseBoolTok a15,
          samplerLodBias := ← parseBoolTok a16, fusedTileInputCount := ← parseNatTok a17,
          fusedTilePairs,
          flipY := ← parseBoolTok a18, halfPixelFixup := ← parseBoolTok a19,
          clipPlaneMask := ← parseNatTok a20, clampPointSize := ← parseBoolTok a21,
          alphaTestActive := ← parseBoolTok a22, fogActive := ← parseBoolTok a23,
          fogMode := ← parseNatTok a24, colorOutputCount := ← parseNatTok a25,
          halfColorOutputMask := ← parseNatTok a26, writesDepth := ← parseBoolTok a27,
          multisampleMaskActive := ← parseBoolTok a28, hasPointCoordInput := ← parseBoolTok a29,
          ditherTargetPacked := 0 }
      | ["ABI_INPUT", a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14,
         a15, a16, a17, a18, a19, a20, a21, a22, a23, a24, a25, a26, a27, a28, a29, a30] =>
        pure {
          isVs := ← parseBoolTok a1, major := ← parseNatTok a2,
          isRawBufferPull := ← parseBoolTok a3, useDirectBanks := ← parseBoolTok a4,
          useCompactInt := ← parseBoolTok a5, useFunctionConstants := ← parseBoolTok a6,
          forceWhiteSamplerMask := ← parseNatTok a7, boundTextureMask := ← parseNatTok a8,
          sampledDepthMask := ← parseNatTok a9, shadowCompareMask := ← parseNatTok a10,
          halfSampleSafeMask := ← parseNatTok a11, fetch4SamplerMask := ← parseNatTok a12,
          x8AlphaOneMask := ← parseNatTok a13, floatRtOneFillPacked := ← parseNatTok a14,
          flipSample2D := ← parseBoolTok a15,
          samplerLodBias := ← parseBoolTok a16, fusedTileInputCount := ← parseNatTok a17,
          fusedTilePairs,
          flipY := ← parseBoolTok a18, halfPixelFixup := ← parseBoolTok a19,
          clipPlaneMask := ← parseNatTok a20, clampPointSize := ← parseBoolTok a21,
          alphaTestActive := ← parseBoolTok a22, fogActive := ← parseBoolTok a23,
          fogMode := ← parseNatTok a24, colorOutputCount := ← parseNatTok a25,
          halfColorOutputMask := ← parseNatTok a26, writesDepth := ← parseBoolTok a27,
          multisampleMaskActive := ← parseBoolTok a28, hasPointCoordInput := ← parseBoolTok a29,
          ditherTargetPacked := ← parseNatTok a30 }
      | other => throw s!"invalid ABI_INPUT line: {other}"
    let abi ← match splitToks contractLn with
      | ["ABI_CONTRACT", c1, c2, c3, c4, c5, c6, c7, c8, c9, c10, c11, c12, c13, c14, c15] =>
        pure {
          usedSamplerMask := ← parseNatTok c1, sampledDepthUsedMask := ← parseNatTok c2,
          shadowCompareUsedMask := ← parseNatTok c3, fetch4SamplerMask := ← parseNatTok c4,
          halfSampleSafeMask := ← parseNatTok c5, usedVsBankMask := ← parseNatTok c6,
          usedPsBankMask := ← parseNatTok c7, usesFsVolatile := ← parseBoolTok c8,
          usesDrawVolatile := ← parseBoolTok c9, usesSamplerLodBias := ← parseBoolTok c10,
          useFunctionConstants := ← parseBoolTok c11, writesDepth := ← parseBoolTok c12,
          multisampleMaskActive := ← parseBoolTok c13, colorOutputCount := ← parseNatTok c14,
          halfColorOutputMask := ← parseNatTok c15 }
      | other => throw s!"invalid ABI_CONTRACT line: {other}"
    let (preIr, rest1) ← parseIrModuleLines rest0
    match rest1 with
    | "MID_ABI_IR" :: rest2 =>
      let (midIr, rest3) ← parseIrModuleLines rest2
      match rest3 with
      | "POST_ABI_IR" :: rest4 =>
        let (postIr, rest5) ← parseIrModuleLines rest4
        match rest5 with
        | "ABI_WITNESS" :: rest6 =>
          let (abiWitness, rest7) ← parseAbiWitnessLines rest6
          match rest7 with
          | "OPT_WITNESS" :: rest8 =>
            let (optWitness, rest9) ← parseOptWitnessLines rest8
            if !rest9.isEmpty then throw s!"unexpected trailing lines after ABI END_OPT_WITNESS: {rest9.length}"
            return { mode, cfg, abi, preIr, midIr, postIr, abiWitness, optWitness }
          | _ => throw "expected OPT_WITNESS section in ABI trace"
        | _ => throw "expected ABI_WITNESS section"
      | _ => throw "expected POST_ABI_IR section"
    | _ => throw "expected MID_ABI_IR section"
  | _ => throw "expected ABI_TRACE_V1 header"

private def parseMslBufRole (tok : String) : Except String MslBufferRole := do
  let n ← parseNatTok tok
  match MslBufferRole.ofNat? n with
  | some r => .ok r
  | none => .error s!"invalid MslBufferRole {n}"

private def parseMslUnaryOp : List String → Except String (MslUnaryOp × Nat)
  | ["IR", op, src] => return (.ir (← parseUnaryKind op), ← parseNatTok src)
  | ["RCP_FAST", src] => return (.rcpFast, ← parseNatTok src)
  | ["RCP_SAFE", src] => return (.rcpSafe, ← parseNatTok src)
  | ["F2I_RAW", src] => return (.floatToIntRaw, ← parseNatTok src)
  | ["F2I_RND", src] => return (.floatToIntRound, ← parseNatTok src)
  | other => .error s!"invalid MSL unary op: {other}"

private def parseMslBinaryOp : List String → Except String (MslBinaryOp × Nat × Nat)
  | ["IR", op, l, r] => return (.ir (← parseBinaryKind op), ← parseNatTok l, ← parseNatTok r)
  | ["POW_HALF", l, r] => return (.powHalf, ← parseNatTok l, ← parseNatTok r)
  | ["POW_NEG_HALF", l, r] => return (.powNegHalf, ← parseNatTok l, ← parseNatTok r)
  | ["POW_NEG_THREE_HALVES", l, r] => return (.powNegThreeHalves, ← parseNatTok l, ← parseNatTok r)
  | ["POW_NOZ", l, r] => return (.powNoZeroGuard, ← parseNatTok l, ← parseNatTok r)
  | ["POW_SAFE", l, r] => return (.powSafe, ← parseNatTok l, ← parseNatTok r)
  | other => .error s!"invalid MSL binary op: {other}"

private def parseMslExpr : List String → Except String MslExpr
  | ["CONST_F", b] => return .constFloat (← parseU32Tok b)
  | ["CONST_F4", b0, b1, b2, b3] =>
    return .constFloat4 (← parseU32Tok b0) (← parseU32Tok b1) (← parseU32Tok b2) (← parseU32Tok b3)
  | ["CONST_I", w] => return .constInt (← parseU32Tok w)
  | ["CONST_U", w] => return .constUInt (← parseU32Tok w)
  | ["CONST_B", b] => return .constBool (← parseBoolTok b)
  | ["LOAD_IN", iid] => return .loadInput (← parseNatTok iid)
  | ["LOAD_CF", idx, rel, bk, off] =>
    return .loadConstFloat (← parseNatTok idx) (← parseOptNatTok rel)
                           (← parseOptNatTok bk) (← parseOptNatTok off)
  | ["LOAD_CI", idx] => return .loadConstInt (← parseNatTok idx)
  | ["LOAD_CB", idx] => return .loadConstBool (← parseNatTok idx)
  | ["LOAD_SCR", sid, idx] => return .loadScratch (← parseNatTok sid) (← parseNatTok idx)
  | "UN" :: rest => do
    let (op, src) ← parseMslUnaryOp rest
    return .unaryOp op src
  | "BIN" :: rest => do
    let (op, l, r) ← parseMslBinaryOp rest
    return .binaryOp op l r
  | ["TRI", op, a, b, c] =>
    return .ternaryOp (← parseTernaryKind op) (← parseNatTok a) (← parseNatTok b) (← parseNatTok c)
  | ["SWZ", src, l0, l1, l2, l3, ol] =>
    return .swizzle (← parseNatTok src) (← parseNatTok l0) (← parseNatTok l1)
                    (← parseNatTok l2) (← parseNatTok l3) (← parseNatTok ol)
  | ["EXT", src, lane] => return .extractLane (← parseNatTok src) (← parseNatTok lane)
  | ["VEC", e0, e1, e2, e3, cnt] =>
    return .constructVec (← parseNatTok e0) (← parseNatTok e1) (← parseNatTok e2)
                         (← parseNatTok e3) (← parseNatTok cnt)
  | ["WMM", b, v, m] => return .writeMaskMerge (← parseNatTok b) (← parseNatTok v) (← parseNatTok m)
  | ["SMP", sid, kind, coord, bias, ddx, ddy, proj, flip] =>
    return .sampleTex (← parseNatTok sid) (← parseSampleKind kind) (← parseNatTok coord)
                      (← parseOptNatTok bias) (← parseOptNatTok ddx) (← parseOptNatTok ddy)
                      (← parseBoolTok proj) (← parseBoolTok flip)
  | ["LOAD_RU", src, field, idx] =>
    return .loadRuntimeUniform (← parseRuSource src) (← parseRuField field) (← parseNatTok idx)
  | ["LOAD_FC", fc] => return .loadFunctionConstant (← parseFuncConstId fc)
  | ["LOAD_VS", s, off, dt, str, iid] =>
    return .loadVertexStream (← parseNatTok s) (← parseNatTok off) (← parseNatTok dt)
                             (← parseNatTok str) (← parseNatTok iid)
  | other => .error s!"invalid MSL expr: {other}"

private def parseMslAction (line : String) : Except String MslAction :=
  match splitToks line with
  | "ASSIGN" :: dst :: sc :: ln :: pr :: eToks => do
    return .assign (← parseNatTok dst) ⟨← parseScalarType sc, ← parseNatTok ln⟩
                   (← parseBoolTok pr) (← parseMslExpr eToks)
  | ["SINCOS", sd, cd, sc, ln, sp, cp, arg] => do
    return .sincosPair (← parseNatTok sd) (← parseNatTok cd)
                       ⟨← parseScalarType sc, ← parseNatTok ln⟩
                       (← parseBoolTok sp) (← parseBoolTok cp) (← parseNatTok arg)
  | ["STORE_SCR", sid, idx, val, mask] => do
    return .storeScratch (← parseNatTok sid) (← parseNatTok idx) (← parseNatTok val) (← parseNatTok mask)
  | ["DISC", c] => return .discard (← parseOptNatTok c)
  | ["STORE_OUT", oid, vid] => return .storeOutput (← parseNatTok oid) (← parseNatTok vid)
  | "PHI_COPIES" :: kTok :: rest => do
    let k ← parseNatTok kTok
    return .phiCopies (← parsePairs k rest)
  | other => .error s!"invalid MSL action: {other}"

private def parseMslActions (count : Nat) (lines : List String) :
    Except String (List MslAction × List String) := do
  let mut rem := lines
  let mut out : Array MslAction := #[]
  for _ in List.range count do
    match rem with
    | [] => throw "truncated MSL action list"
    | ln :: tl =>
      rem := tl
      out := out.push (← parseMslAction ln)
  return (out.toList, rem)

private def parseMslStmtsFuel : Nat → Nat → List String → Except String (List MslStmt × List String)
  | _, 0, lines => .ok ([], lines)
  | 0, _, _ => .error "MSL statement parser nesting limit exceeded"
  | fuel + 1, count + 1, [] =>
    let _ := fuel; let _ := count; .error "truncated MSL stmt list"
  | fuel + 1, count + 1, ln :: tl => do
    let (stmt, rem1) ← match splitToks ln with
      | ["BLOCK", bid, ac] => do
        let (acts, r) ← parseMslActions (← parseNatTok ac) tl
        match r with
        | endLn :: r2 =>
          if splitToks endLn != ["END_BLOCK"] then throw "expected END_BLOCK"
          pure (MslStmt.block (← parseNatTok bid) acts, r2)
        | [] => throw "missing END_BLOCK"
      | ["IF", cv, tc, ec, epc] => do
        let (tBody, r1) ← parseMslStmtsFuel fuel (← parseNatTok tc) tl
        let (eBody, r2) ← parseMslStmtsFuel fuel (← parseNatTok ec) r1
        let epCnt ← parseNatTok epc
        let (elsePhis, r3) ←
          if epCnt == 0 then pure ([], r2)
          else match r2 with
            | pLn :: r2b =>
              match splitToks pLn with
              | "ELSE_PHIS" :: kTok :: rest => do
                let k ← parseNatTok kTok
                if k != epCnt then throw "ELSE_PHIS count mismatch"
                pure (← parsePairs k rest, r2b)
              | other => throw s!"expected ELSE_PHIS, got {other}"
            | [] => throw "missing ELSE_PHIS"
        match r3 with
        | endLn :: r4 =>
          if splitToks endLn != ["END_IF"] then throw "expected END_IF"
          pure (MslStmt.ifStmt (← parseNatTok cv) tBody eBody elsePhis, r4)
        | [] => throw "missing END_IF"
      | ["LOOP", hb, exb, hac, cc, epc, bc] => do
        let (hActs, r1) ← parseMslActions (← parseNatTok hac) tl
        let epCnt ← parseNatTok epc
        let (exitPhis, r2) ←
          if epCnt == 0 then pure ([], r1)
          else match r1 with
            | pLn :: r1b =>
              match splitToks pLn with
              | "EXIT_PHIS" :: kTok :: rest => do
                let k ← parseNatTok kTok
                if k != epCnt then throw "EXIT_PHIS count mismatch"
                pure (← parsePairs k rest, r1b)
              | other => throw s!"expected EXIT_PHIS, got {other}"
            | [] => throw "missing EXIT_PHIS"
        let (body, r3) ← parseMslStmtsFuel fuel (← parseNatTok bc) r2
        match r3 with
        | endLn :: r4 =>
          if splitToks endLn != ["END_LOOP"] then throw "expected END_LOOP"
          pure (MslStmt.loopStmt (← parseNatTok hb) (← parseNatTok exb) hActs
                  (← parseOptNatTok cc) exitPhis body, r4)
        | [] => throw "missing END_LOOP"
      | "BREAK" :: cv :: kTok :: rest => do
        let k ← parseNatTok kTok
        let phis ← parsePairs k rest
        pure (MslStmt.breakStmt (← parseOptNatTok cv) phis, tl)
      | ["CALL", cid, exb, rf, bc] => do
        let (body, r1) ← parseMslStmtsFuel fuel (← parseNatTok bc) tl
        match r1 with
        | endLn :: r2 =>
          if splitToks endLn != ["END_CALL"] then throw "expected END_CALL"
          pure (MslStmt.callStmt (← parseNatTok cid) (← parseNatTok exb) (← parseBoolTok rf) body, r2)
        | [] => throw "missing END_CALL"
      | ["CALL_RET", il] =>
        pure (MslStmt.callRetStmt (← parseBoolTok il), tl)
      | ["RETURN"] =>
        pure (MslStmt.returnStmt, tl)
      | other => throw s!"invalid MSL stmt: {other}"
    let (rest, rem2) ← parseMslStmtsFuel fuel count rem1
    return (stmt :: rest, rem2)

private def parseMslAbiLines (lines : List String) : Except String (MslAbiDecl × List String) := do
  match lines with
  | [] => .error "unexpected EOF in MSL_ABI"
  | hdr :: rest0 =>
    let mut isVs := false
    let mut colorOutputCount := 0
    let mut halfColorOutputMask := 0
    let mut writesDepth := false
    let mut multisampleMaskActive := false
    let mut hasPointCoord := false
    let mut hasVFace := false
    let mut useFunctionConstants := false
    let mut usesDirectBanks := false
    let mut usesCompactInt := false
    match splitToks hdr with
    | ["MSL_ABI", a1, a2, a3, a4, a5, a6, a7, a8, a9, a10] =>
      isVs ← parseBoolTok a1
      colorOutputCount ← parseNatTok a2
      halfColorOutputMask ← parseNatTok a3
      writesDepth ← parseBoolTok a4
      multisampleMaskActive ← parseBoolTok a5
      hasPointCoord ← parseBoolTok a6
      hasVFace ← parseBoolTok a7
      useFunctionConstants ← parseBoolTok a8
      usesDirectBanks ← parseBoolTok a9
      usesCompactInt ← parseBoolTok a10
    | other => throw s!"invalid MSL_ABI header: {other}"
    let mut params : Array MslParamBinding := #[]
    let mut outFields : Array MslOutputField := #[]
    let mut predeclared : List Nat := []
    let mut rem := rest0
    let mut done := false
    while !done do
      match rem with
      | [] => throw "missing END_MSL_ABI"
      | ln :: tl =>
        rem := tl
        match splitToks ln with
        | ["END_MSL_ABI"] => done := true
        | ["PARAM", "BUF", r, idx, slot] =>
          params := params.push (.buf (← parseMslBufRole r) (← parseNatTok idx) (← parseNatTok slot))
        | ["PARAM", "TEX", stg, isD, isSh, isH, tt] =>
          params := params.push (.tex (← parseNatTok stg) (← parseBoolTok isD)
            (← parseBoolTok isSh) (← parseBoolTok isH) (← parseTexType tt))
        | ["PARAM", "SMP", stg] =>
          params := params.push (.smp (← parseNatTok stg))
        | ["PARAM", "TILE", smp, slot] =>
          params := params.push (.tile (← parseNatTok smp) (← parseNatTok slot))
        | ["PARAM", "FC", fc] =>
          params := params.push (.fc (← parseFuncConstId fc))
        | ["OUT_FIELD", idx, sc, ln'] =>
          outFields := outFields.push { idx := ← parseNatTok idx,
                                        ty := ⟨← parseScalarType sc, ← parseNatTok ln'⟩ }
        | "PREDECL" :: nTok :: toks =>
          let n ← parseNatTok nTok
          if toks.length != n then throw "PREDECL length mismatch"
          predeclared := (← parseNatArray toks).toList
        | other => throw s!"invalid MSL_ABI line: {other}"
    return ({ isVs, colorOutputCount, halfColorOutputMask, writesDepth,
              multisampleMaskActive, hasPointCoord, hasVFace, useFunctionConstants,
              usesDirectBanks, usesCompactInt, params, outFields, predeclared }, rem)

def parseMslTraceV1 (rawLines : List String) : Except String ParsedMslTrace := do
  let lines := rawLines.filter (fun s => !s.trimAscii.toString.isEmpty)
  match lines with
  | "MSL_TRACE_V1" :: modeLn :: "IR" :: rest0 =>
    let mode ← parseModeLine modeLn
    let (ir, rest1) ← parseIrModuleLines rest0
    let (abi, rest2) ← parseMslAbiLines rest1
    match rest2 with
    | bodyHdr :: rest3 =>
      let cnt ← match splitToks bodyHdr with
        | ["MSL_BODY", nTok] => parseNatTok nTok
        | other => throw s!"expected MSL_BODY line, got {other}"
      let (body, rest4) ← parseMslStmtsFuel 128 cnt rest3
      match rest4 with
      | ["END_MSL_BODY"] => return { mode, ir, prog := { abi, body } }
      | other => throw s!"expected END_MSL_BODY, got {other.length} lines"
    | [] => throw "missing MSL_BODY"
  | _ => throw "expected MSL_TRACE_V1 header"

private def parseBoolArray (toks : List String) : Except String (Array Bool) := do
  let mut out : Array Bool := #[]
  for t in toks do
    out := out.push (← parseBoolTok t)
  return out

private def parsePpWitnessLines (lines : List String) : Except String (PpWitness × List String) := do
  let mut ppHints : Array Bool := #[]
  let mut narrowedPre : Array Bool := #[]
  let mut postToPreVal : Array (Option Nat) := #[]
  let mut rem := lines
  let mut done := false
  while !done do
    match rem with
    | [] => throw "missing END_PP_WITNESS"
    | ln :: tl =>
      rem := tl
      match splitToks ln with
      | ["END_PP_WITNESS"] => done := true
      | "PP_HINTS" :: nTok :: toks =>
        let n ← parseNatTok nTok
        if toks.length != n then throw "PP_HINTS length mismatch"
        ppHints ← parseBoolArray toks
      | "NARROWED_PRE" :: nTok :: toks =>
        let n ← parseNatTok nTok
        if toks.length != n then throw "NARROWED_PRE length mismatch"
        narrowedPre ← parseBoolArray toks
      | "POST_TO_PRE_VAL" :: nTok :: toks =>
        let n ← parseNatTok nTok
        if toks.length != n then throw "POST_TO_PRE_VAL length mismatch"
        postToPreVal ← parseOptNatArray toks
      | other => throw s!"invalid PP_WITNESS line: {other}"
  return ({ ppHints, narrowedPre, postToPreVal }, rem)

def parsePpTraceV1 (rawLines : List String) : Except String ParsedPpTrace := do
  let lines := rawLines.filter (fun s => !s.trimAscii.toString.isEmpty)
  match lines with
  | "PP_TRACE_V1" :: modeLn :: "PRE_IR" :: rest0 =>
    let mode ← parseModeLine modeLn
    let (preIr, rest1) ← parseIrModuleLines rest0
    match rest1 with
    | "POST_IR" :: rest2 =>
      let (postIr, rest3) ← parseIrModuleLines rest2
      match rest3 with
      | "PP_WITNESS" :: rest4 =>
        let (witness, rest5) ← parsePpWitnessLines rest4
        if !rest5.isEmpty then throw s!"unexpected trailing lines after END_PP_WITNESS: {rest5.length}"
        return { mode, preIr, postIr, witness }
      | _ => throw "expected PP_WITNESS section"
    | _ => throw "expected POST_IR section"
  | _ => throw "expected PP_TRACE_V1 header"

end Dxmt9MslValidator
