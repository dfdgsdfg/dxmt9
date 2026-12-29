import Dxmt9AirValidator.Validator

/-!
# Certified AIR Validator — Total `TRACE_V1` Protocol Parser (`F-SHADER-3.1`)

Pure `Init`/`Std` line-oriented parser for the `TRACE_V1` protocol emitted by
`src/dxmt9/shader/dxmt9_shader_air_trace.cpp`. Fails closed with a single-line
error string on any malformed or out-of-range record.
-/

namespace Dxmt9AirValidator

structure ParsedTrace where
  mode : MathMode
  preIr : IrModule
  expIr : IrModule
  air : AirModule
  witness : TranslationWitness
  mtlbHex : Option String := none
  deriving Repr

def parseNatTok (tok : String) : Except String Nat :=
  match tok.toNat? with
  | some n => .ok n
  | none => .error s!"expected natural number, got '{tok}'"

def parseU32Tok (tok : String) : Except String UInt32 := do
  let n ← parseNatTok tok
  if n < 4294967296 then .ok (UInt32.ofNat n)
  else .error s!"uint32 out of range: '{tok}'"

def parseBoolTok (tok : String) : Except String Bool :=
  if tok == "0" then .ok false
  else if tok == "1" then .ok true
  else .error s!"expected 0|1, got '{tok}'"

def parseOptNatTok (tok : String) : Except String (Option Nat) :=
  if tok == "-" then .ok none
  else do
    let n ← parseNatTok tok
    .ok (some n)

def parseOptNatArray (toks : List String) : Except String (Array (Option Nat)) := do
  let mut out := #[]
  for t in toks do
    let v ← parseOptNatTok t
    out := out.push v
  .ok out

def parseNatArray (toks : List String) : Except String (Array Nat) := do
  let mut out := #[]
  for t in toks do
    let v ← parseNatTok t
    out := out.push v
  .ok out

def parseScalarType (tok : String) : Except String ScalarType := do
  let n ← parseNatTok tok
  match ScalarType.ofNat? n with
  | some s => .ok s
  | none => .error s!"invalid ScalarType {n}"

def parseUnaryKind (tok : String) : Except String UnaryKind := do
  let n ← parseNatTok tok
  match UnaryKind.ofNat? n with
  | some u => .ok u
  | none => .error s!"invalid UnaryKind {n}"

def parseBinaryKind (tok : String) : Except String BinaryKind := do
  let n ← parseNatTok tok
  match BinaryKind.ofNat? n with
  | some b => .ok b
  | none => .error s!"invalid BinaryKind {n}"

def parseTernaryKind (tok : String) : Except String TernaryKind := do
  let n ← parseNatTok tok
  match TernaryKind.ofNat? n with
  | some t => .ok t
  | none => .error s!"invalid TernaryKind {n}"

def parseTexType (tok : String) : Except String TexType := do
  let n ← parseNatTok tok
  match TexType.ofNat? n with
  | some tt => .ok tt
  | none => .error s!"invalid TexType {n}"

def parseSampleKind (tok : String) : Except String SampleKind := do
  let n ← parseNatTok tok
  match SampleKind.ofNat? n with
  | some sk => .ok sk
  | none => .error s!"invalid SampleKind {n}"

def parseRuSource (tok : String) : Except String RuntimeUniformSource := do
  let n ← parseNatTok tok
  match RuntimeUniformSource.ofNat? n with
  | some s => .ok s
  | none => .error s!"invalid RuntimeUniformSource {n}"

def parseRuField (tok : String) : Except String RuntimeUniformField := do
  let n ← parseNatTok tok
  match RuntimeUniformField.ofNat? n with
  | some f => .ok f
  | none => .error s!"invalid RuntimeUniformField {n}"

def parseFuncConstId (tok : String) : Except String FunctionConstantId := do
  let n ← parseNatTok tok
  match FunctionConstantId.ofNat? n with
  | some fc => .ok fc
  | none => .error s!"invalid FunctionConstantId {n}"

private def parseOptFuncConstId (tok : String) : Except String (Option FunctionConstantId) :=
  if tok == "-" then .ok none
  else do
    let fc ← parseFuncConstId tok
    .ok (some fc)

def splitToks (line : String) : List String :=
  (line.trimAscii.toString.splitOn " ").filter (fun s => !s.isEmpty)

def parsePairs : Nat → List String → Except String (List (Nat × Nat))
  | 0, [] => .ok []
  | 0, rest => .error s!"unexpected trailing pair tokens: {rest}"
  | k + 1, a :: b :: rest => do
    let x ← parseNatTok a
    let y ← parseNatTok b
    let tl ← parsePairs k rest
    .ok ((x, y) :: tl)
  | _ + 1, _ => .error "truncated pair list"

private def parseIrPayload : List String → Except String IrPayload
  | ["CONST_F", b] => return .constFloat (← parseU32Tok b)
  | ["CONST_F4", b0, b1, b2, b3] =>
    return .constFloat4 (← parseU32Tok b0) (← parseU32Tok b1) (← parseU32Tok b2) (← parseU32Tok b3)
  | ["CONST_I", w] => return .constInt (← parseU32Tok w)
  | ["CONST_U", w] => return .constUInt (← parseU32Tok w)
  | ["CONST_B", b] => return .constBool (← parseBoolTok b)
  | ["LOAD_IN", iid] => return .loadInput (← parseNatTok iid)
  | ["LOAD_CF", idx, rel] => return .loadConstFloat (← parseNatTok idx) (← parseOptNatTok rel)
  | ["LOAD_CI", idx] => return .loadConstInt (← parseNatTok idx)
  | ["LOAD_CB", idx] => return .loadConstBool (← parseNatTok idx)
  | ["LOAD_SCR", sid, idx] => return .loadScratch (← parseNatTok sid) (← parseNatTok idx)
  | ["STORE_SCR", sid, idx, val, mask] =>
    return .storeScratch (← parseNatTok sid) (← parseNatTok idx) (← parseNatTok val) (← parseNatTok mask)
  | ["UN", op, src] => return .unaryOp (← parseUnaryKind op) (← parseNatTok src)
  | ["BIN", op, l, r] => return .binaryOp (← parseBinaryKind op) (← parseNatTok l) (← parseNatTok r)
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
                      (← parseBoolTok proj) (← parseBoolTok flip) false none
  | ["SMP", sid, kind, coord, bias, ddx, ddy, proj, flip, ps1Proj, bumpDelta] =>
    return .sampleTex (← parseNatTok sid) (← parseSampleKind kind) (← parseNatTok coord)
                      (← parseOptNatTok bias) (← parseOptNatTok ddx) (← parseOptNatTok ddy)
                      (← parseBoolTok proj) (← parseBoolTok flip)
                      (← parseBoolTok ps1Proj) (← parseOptNatTok bumpDelta)
  | ["DISC", c] => return .discard (← parseOptNatTok c)
  | ["STORE_OUT", oid, vid] => return .storeOutput (← parseNatTok oid) (← parseNatTok vid)
  | ["LOAD_RU", src, field, idx] =>
    return .loadRuntimeUniform (← parseRuSource src) (← parseRuField field) (← parseNatTok idx)
  | ["LOAD_FC", fc] => return .loadFunctionConstant (← parseFuncConstId fc)
  | ["LOAD_VS", s, off, dt, str, iid] =>
    return .loadVertexStream (← parseNatTok s) (← parseNatTok off) (← parseNatTok dt)
                             (← parseNatTok str) (← parseNatTok iid)
  | "PHI" :: nTok :: rest => do
    let n ← parseNatTok nTok
    let pairs ← parsePairs n rest
    return .phi pairs
  | other => .error s!"invalid IR payload: {other}"

def parseIrModuleLines (lines : List String) : Except String (IrModule × List String) := do
  match lines with
  | [] => .error "unexpected EOF in IR module"
  | cfgLine :: rest0 =>
    let mut isVs := false
    let mut major := 0
    let mut minor := 0
    let mut maxConstIdx := 0
    let mut hasRtcw := false
    let mut useDirectBanks := false
    let mut useCompactInt := false
    let mut isRawBufferPull := false
    let mut vertexDefaultStride := 0
    let mut outFieldCount := 0
    let mut extraVsPos : Option Nat := none
    let mut extraFsColor : Option Nat := none
    match splitToks cfgLine with
    | ["CFG", a, b, c, d, e, f, g, h, i, j, k, l] =>
      isVs ← parseBoolTok a
      major ← parseNatTok b
      minor ← parseNatTok c
      maxConstIdx ← parseNatTok d
      hasRtcw ← parseBoolTok e
      useDirectBanks ← parseBoolTok f
      useCompactInt ← parseBoolTok g
      isRawBufferPull ← parseBoolTok h
      vertexDefaultStride ← parseNatTok i
      outFieldCount ← parseNatTok j
      extraVsPos ← parseOptNatTok k
      extraFsColor ← parseOptNatTok l
    | other => throw s!"expected CFG line, got {other}"
    let mut scratchCounts : Array Nat := #[]
    let mut streamStrides : Array Nat := #[]
    let mut defFloats : List (Nat × F32Bits × F32Bits × F32Bits × F32Bits) := []
    let mut inputs : Array IrInputInfo := #[]
    let mut outputs : Array IrOutputInfo := #[]
    let mut samplers : Array IrSamplerInfo := #[]
    let mut insts : Array IrInst := #[]
    let mut blocks : Array IrBlock := #[]
    let mut rem := rest0
    let mut done := false
    while !done do
      match rem with
      | [] => throw "missing END_IR"
      | ln :: tl =>
        rem := tl
        match splitToks ln with
        | ["END_IR"] => done := true
        | "SCRATCH_COUNTS" :: nTok :: toks =>
          let n ← parseNatTok nTok
          if toks.length != n then throw "SCRATCH_COUNTS length mismatch"
          scratchCounts ← parseNatArray toks
        | "STREAM_STRIDES" :: nTok :: toks =>
          let n ← parseNatTok nTok
          if toks.length != n then throw "STREAM_STRIDES length mismatch"
          streamStrides ← parseNatArray toks
        | ["DEF_FLOAT", idx, b0, b1, b2, b3] =>
          let d := (← parseNatTok idx, ← parseU32Tok b0, ← parseU32Tok b1, ← parseU32Tok b2, ← parseU32Tok b3)
          defFloats := defFloats ++ [d]
        | ["INPUT", id, reg, sc, ln', kt, dt] =>
          inputs := inputs.push {
            id := ← parseNatTok id, regIdx := ← parseNatTok reg,
            ty := ⟨← parseScalarType sc, ← parseNatTok ln'⟩,
            kindTag := ← parseNatTok kt, d3dType := ← parseOptNatTok dt }
        | ["OUTPUT", id, sc, ln', fi] =>
          outputs := outputs.push {
            id := ← parseNatTok id, ty := ⟨← parseScalarType sc, ← parseNatTok ln'⟩,
            outFieldIdx := ← parseNatTok fi }
        | ["OUTPUT", id, sc, ln', fi, st, si] =>
          outputs := outputs.push {
            id := ← parseNatTok id, ty := ⟨← parseScalarType sc, ← parseNatTok ln'⟩,
            outFieldIdx := ← parseNatTok fi,
            semTag := ← parseNatTok st, semIdx := ← parseNatTok si }
        | ["SAMPLER", idx, tt, isD, isSh, isHf, fused] =>
          samplers := samplers.push {
            index := ← parseNatTok idx, texType := ← parseTexType tt,
            isDepth := ← parseBoolTok isD, isShadow := ← parseBoolTok isSh,
            isHalf := ← parseBoolTok isHf, fusedTileSlot := ← parseOptNatTok fused }
        | "INST" :: res :: sc :: ln' :: dead :: payToks =>
          insts := insts.push {
            result := ← parseNatTok res,
            ty := ⟨← parseScalarType sc, ← parseNatTok ln'⟩,
            dead := ← parseBoolTok dead,
            payload := ← parseIrPayload payToks }
        | "BLOCK" :: idTok :: nTok :: restToks =>
          let bid ← parseNatTok idTok
          let n ← parseNatTok nTok
          if restToks.length < n then throw "BLOCK inst count mismatch"
          let iToks := restToks.take n
          let tToks := restToks.drop n
          let iArr ← parseNatArray iToks
          let term ← match tToks with
            | ["TERM_RET"] => pure IrTerm.ret
            | ["TERM_BR", tgt] => pure (IrTerm.br (← parseNatTok tgt))
            | ["TERM_CBR", c, t, e] =>
              pure (IrTerm.condBr (← parseNatTok c) (← parseNatTok t) (← parseNatTok e))
            | other => throw s!"invalid block terminator: {other}"
          blocks := blocks.push { id := bid, insts := iArr.toList, term := term }
        | other => throw s!"invalid IR line: {other}"
    let mod : IrModule := {
      isVs, major, minor, inputs, outputs, samplers, scratchCounts, defFloats, blocks, insts,
      extraVsPosField := extraVsPos, extraFsColorField := extraFsColor, outFieldCount,
      maxConstIdx, hasRuntimeConstWrites := hasRtcw, useDirectBanks, useCompactInt,
      isRawBufferPull, vertexDefaultStride, vertexStreamStrides := streamStrides }
    return (mod, rem)

private def parseAirInstLine (toks : List String) : Except String AirInst :=
  match toks with
  | resTok :: opTok :: args => do
    let res ← parseOptNatTok resTok
    let op ← match opTok, args with
      | "BINOP", [c, l, r, fmf] =>
        pure (AirOp.binop (← parseNatTok c) (← parseNatTok l) (← parseNatTok r) (← parseNatTok fmf))
      | "CAST", [s, co, ds, dl] =>
        pure (AirOp.cast (← parseNatTok s) (← parseNatTok co) (← parseNatTok ds) (← parseNatTok dl))
      | "EXTELT", [v, i] => pure (AirOp.extractElt (← parseNatTok v) (← parseNatTok i))
      | "INSELT", [v, e, i] =>
        pure (AirOp.insertElt (← parseNatTok v) (← parseNatTok e) (← parseNatTok i))
      | "SHUF", [v1, v2, m] =>
        pure (AirOp.shuffleVec (← parseNatTok v1) (← parseNatTok v2) (← parseNatTok m))
      | "RET", [a] => pure (AirOp.ret (← parseNatTok a))
      | "BR", [t] => pure (AirOp.br (← parseNatTok t))
      | "CBR", [c, t, e] =>
        pure (AirOp.condBr (← parseNatTok c) (← parseNatTok t) (← parseNatTok e))
      | "PHI", nTok :: rest => do
        let n ← parseNatTok nTok
        let pairs ← parsePairs n rest
        pure (AirOp.phi pairs)
      | "ALLOCA", [sid, cnt] => pure (AirOp.alloca (← parseNatTok sid) (← parseNatTok cnt))
      | "LOAD", [p, isSc, tag] =>
        pure (AirOp.load (← parseNatTok p) (← parseBoolTok isSc) (← parseNatTok tag))
      | "EXTVAL", [a, f] => pure (AirOp.extractVal (← parseNatTok a) (← parseNatTok f))
      | "INSVAL", [a, e, f] =>
        pure (AirOp.insertVal (← parseNatTok a) (← parseNatTok e) (← parseNatTok f))
      | "CMP2", [l, r, p] =>
        pure (AirOp.cmp2 (← parseNatTok l) (← parseNatTok r) (← parseNatTok p))
      | "VSEL", [t, f, c] =>
        pure (AirOp.vselect (← parseNatTok t) (← parseNatTok f) (← parseNatTok c))
      | "CALL", fnName :: pvTok :: nTok :: rest => do
        let pv ← parseBoolTok pvTok
        let n ← parseNatTok nTok
        if rest.length != n then throw "CALL arg count mismatch"
        let aArr ← parseNatArray rest
        pure (AirOp.call fnName aArr.toList pv)
      | "GEP", [b, i, isB, isAE] =>
        pure (AirOp.gep (← parseNatTok b) (← parseNatTok i) (← parseBoolTok isB) (← parseBoolTok isAE))
      | "STORE", [p, v] => pure (AirOp.store (← parseNatTok p) (← parseNatTok v))
      | _, _ => throw s!"invalid AIR op: {opTok} {args}"
    return { result := res, op := op }
  | other => .error s!"invalid AIR inst line: {other}"

private def parseAirModuleLines (lines : List String) : Except String (AirModule × List String) := do
  match lines with
  | [] => .error "unexpected EOF in AIR module"
  | cfgLine :: rest0 =>
    let mut isVs := false
    let mut numGlobals := 0
    let mut numFunctions := 0
    let mut outFieldCount := 0
    match splitToks cfgLine with
    | ["AIR_CFG", a, b, c, d] =>
      isVs ← parseBoolTok a
      numGlobals ← parseNatTok b
      numFunctions ← parseNatTok c
      outFieldCount ← parseNatTok d
    | other => throw s!"expected AIR_CFG line, got {other}"
    let mut globals : Array (Option FunctionConstantId) := #[]
    let mut constants : Array AirConst := #[]
    let mut params : Array AirParamRole := #[]
    let mut blocks : Array (List AirInst) := #[]
    let mut rem := rest0
    let mut done := false
    while !done do
      match rem with
      | [] => throw "missing END_AIR"
      | ln :: tl =>
        rem := tl
        match splitToks ln with
        | ["END_AIR"] => done := true
        | ["GLOBAL", fc] => globals := globals.push (← parseOptFuncConstId fc)
        | ["CONST", "NULL"] => constants := constants.push .cNull
        | ["CONST", "UNDEF", l] => constants := constants.push (.cUndef (← parseNatTok l))
        | ["CONST", "INT", w, ib] => constants := constants.push (.cInt (← parseU32Tok w) (← parseBoolTok ib))
        | ["CONST", "F32", b] => constants := constants.push (.cF32 (← parseU32Tok b))
        | ["CONST", "F16", b] =>
          let n ← parseNatTok b
          if n > 65535 then throw s!"CONST F16 out of range: {n}"
          constants := constants.push (.cF16 (UInt16.ofNat n))
        | "CONST" :: "AGG" :: nTok :: toks =>
          let n ← parseNatTok nTok
          if toks.length != n then throw "CONST AGG length mismatch"
          let elems ← parseNatArray toks
          constants := constants.push (.cAgg elems.toList)
        | ["PARAM", "IN", iid, kt, l, dt] =>
          params := params.push (.input (← parseNatTok iid) (← parseNatTok kt) (← parseNatTok l) (← parseOptNatTok dt))
        | ["PARAM", "TILE", s] => params := params.push (.tileColor (← parseNatTok s))
        | ["PARAM", "STREAM", s] => params := params.push (.rawStream (← parseNatTok s))
        | ["PARAM", "VID"] => params := params.push .vertexId
        | ["PARAM", "IID"] => params := params.push .instanceId
        | ["PARAM", "CBUF"] => params := params.push .constBuf
        | ["PARAM", "CBANK", bi] => params := params.push (.constBank (← parseNatTok bi))
        | ["PARAM", "RU", src] => params := params.push (.runtimeUniform (← parseRuSource src))
        | ["PARAM", "TEX", sid, isD, isSh, isHf, tt] =>
          params := params.push (.texture (← parseNatTok sid) (← parseBoolTok isD)
            (← parseBoolTok isSh) (← parseBoolTok isHf) (← parseTexType tt))
        | ["PARAM", "SMP", sid] => params := params.push (.sampler (← parseNatTok sid))
        | ["AIR_BLOCK", nTok] =>
          let n ← parseNatTok nTok
          let mut bInsts : List AirInst := []
          for _ in List.range n do
            match rem with
            | [] => throw "truncated AIR_BLOCK"
            | iln :: itl =>
              rem := itl
              bInsts := bInsts ++ [← parseAirInstLine (splitToks iln)]
          match rem with
          | endLn :: endTl =>
            if splitToks endLn != ["END_AIR_BLOCK"] then throw "expected END_AIR_BLOCK"
            rem := endTl
          | [] => throw "missing END_AIR_BLOCK"
          blocks := blocks.push bInsts
        | other => throw s!"invalid AIR line: {other}"
    let mod : AirModule := { isVs, numGlobals, numFunctions, globals, constants, params, outFieldCount, blocks }
    return (mod, rem)

private def parseWitnessLines (lines : List String) : Except String (TranslationWitness × List String) := do
  let mut irToEmitBb : Array (Option Nat) := #[]
  let mut valMap : Array (Option Nat) := #[]
  let mut narrowMask : Array Nat := #[]
  let mut scratchAllocaIds : Array (Option Nat) := #[]
  let mut rawStreamBaseIds : Array (Option Nat) := #[]
  let mut fetch4OfsIds : Array (Option Nat) := #[]
  let mut rem := lines
  let mut done := false
  while !done do
    match rem with
    | [] => throw "missing END_WITNESS"
    | ln :: tl =>
      rem := tl
      match splitToks ln with
      | ["END_WITNESS"] => done := true
      | "IR_TO_EMIT_BB" :: nTok :: toks =>
        let n ← parseNatTok nTok
        if toks.length != n then throw "IR_TO_EMIT_BB length mismatch"
        irToEmitBb ← parseOptNatArray toks
      | "VAL_MAP" :: nTok :: toks =>
        let n ← parseNatTok nTok
        if toks.length != n then throw "VAL_MAP length mismatch"
        valMap ← parseOptNatArray toks
      | "NARROW_MASK" :: nTok :: toks =>
        let n ← parseNatTok nTok
        if toks.length != n then throw "NARROW_MASK length mismatch"
        narrowMask ← parseNatArray toks
      | "SCRATCH_ALLOCA" :: nTok :: toks =>
        let n ← parseNatTok nTok
        if toks.length != n then throw "SCRATCH_ALLOCA length mismatch"
        scratchAllocaIds ← parseOptNatArray toks
      | "RAW_STREAM_BASE" :: nTok :: toks =>
        let n ← parseNatTok nTok
        if toks.length != n then throw "RAW_STREAM_BASE length mismatch"
        rawStreamBaseIds ← parseOptNatArray toks
      | "FETCH4_OFS" :: nTok :: toks =>
        let n ← parseNatTok nTok
        if toks.length != n then throw "FETCH4_OFS length mismatch"
        fetch4OfsIds ← parseOptNatArray toks
      | other => throw s!"invalid WITNESS line: {other}"
  return ({ irToEmitBb, valMap, narrowMask, scratchAllocaIds, rawStreamBaseIds, fetch4OfsIds }, rem)

def parseTraceV1 (rawLines : List String) : Except String ParsedTrace := do
  let lines := rawLines.filter (fun s => !s.trimAscii.toString.isEmpty)
  match lines with
  | "TRACE_V1" :: modeLn :: "PRE_IR" :: rest0 =>
    let mode ← match splitToks modeLn with
      | ["MODE", "strict"] => pure MathMode.strict
      | ["MODE", "fastMath"] => pure MathMode.fastMath
      | other => throw s!"expected MODE strict|fastMath, got {other}"
    let (preIr, rest1) ← parseIrModuleLines rest0
    match rest1 with
    | "EXP_IR" :: rest2 =>
      let (expIr, rest3) ← parseIrModuleLines rest2
      match rest3 with
      | "AIR" :: rest4 =>
        let (air, rest5) ← parseAirModuleLines rest4
        match rest5 with
        | "WITNESS" :: rest6 =>
          let (witness, rest7) ← parseWitnessLines rest6
          let mtlbHex ← match rest7 with
            | [] => pure none
            | [ln] =>
              match splitToks ln with
              | ["MTLB_HEX", hex] => pure (some hex)
              | other => throw s!"expected MTLB_HEX line after END_WITNESS, got {other}"
            | _ => throw s!"unexpected trailing lines after END_WITNESS: {rest7.length}"
          return { mode, preIr, expIr, air, witness, mtlbHex }
        | _ => throw "expected WITNESS section"
      | _ => throw "expected AIR section"
    | _ => throw "expected EXP_IR section"
  | _ => throw "expected TRACE_V1 header"

end Dxmt9AirValidator
