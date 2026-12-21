import Dxmt9AirValidator.Parser
import Dxmt9D3dbcValidator.LowerValidator

/-!
# Certified D3DBC Front-End — Total `LOWER_TRACE_V1` Protocol Parser (`F-SHADER-5.4`)

Reuses `Dxmt9AirValidator.parseIrModuleLines` and primitive token parsers verbatim.
-/

namespace Dxmt9D3dbcValidator

open Dxmt9AirValidator

private def parseU32Array (toks : List String) : Except String (Array UInt32) := do
  let mut out := #[]
  for t in toks do
    out := out.push (← parseU32Tok t)
  .ok out

private def parseTriples : Nat → List String → Except String (List (Nat × Nat × Nat))
  | 0, [] => .ok []
  | 0, rest => .error s!"unexpected trailing triple tokens: {rest}"
  | k + 1, a :: b :: c :: rest => do
    let x ← parseNatTok a
    let y ← parseNatTok b
    let z ← parseNatTok c
    let tl ← parseTriples k rest
    .ok ((x, y, z) :: tl)
  | _ + 1, _ => .error "truncated triple list"

private def parseRegMapLine (tag : String) (lines : List String) :
    Except String (List (Nat × Nat × Nat) × List String) := do
  match lines with
  | [] => .error s!"expected {tag}, got EOF"
  | ln :: rest =>
    match splitToks ln with
    | t :: cntTok :: toks =>
      if t != tag then .error s!"expected {tag}, got '{t}'"
      else
        let cnt ← parseNatTok cntTok
        let list ← parseTriples cnt toks
        .ok (list, rest)
    | other => .error s!"invalid {tag} line: {other}"

private def parseDecodedD3dbc (lines : List String) : Except String (DecodedD3dbc × List String) := do
  match lines with
  | [] => .error "missing DECODED_SHADER_IR"
  | hdr :: rest0 =>
    let mut isVs := false
    let mut major := 0
    let mut minor := 0
    let mut usesTex := false
    let mut sampTT : Array Nat := Array.replicate 16 0
    let mut instCnt := 0
    match splitToks hdr with
    | "DECODED_SHADER_IR" :: v :: mj :: mn :: ut :: tail =>
      isVs ← parseBoolTok v
      major ← parseNatTok mj
      minor ← parseNatTok mn
      usesTex ← parseBoolTok ut
      if tail.length != 17 then throw "DECODED_SHADER_IR sampler/count mismatch"
      sampTT ← parseNatArray (tail.take 16)
      instCnt ← parseNatTok (tail.getD 16 "0")
    | other => throw s!"invalid DECODED_SHADER_IR header: {other}"
    let mut insts : Array D3dbcInst := #[]
    let mut rem := rest0
    for _ in List.range instCnt do
      match rem with
      | [] => throw "truncated DINST list"
      | ln :: tl =>
        rem := tl
        match splitToks ln with
        | "DINST" :: opT :: ctrlT :: prT :: coT :: ptokT :: opCntT :: after =>
          let op ← parseNatTok opT
          let ctrl ← parseNatTok ctrlT
          let pr ← parseBoolTok prT
          let co ← parseBoolTok coT
          let ptok ← parseU32Tok ptokT
          let opCnt ← parseNatTok opCntT
          if after.length < opCnt + 1 then throw "truncated DINST operands"
          let ops ← parseU32Array (after.take opCnt)
          let relPart := after.drop opCnt
          match relPart with
          | relCntT :: relToks =>
            let relCnt ← parseNatTok relCntT
            if relToks.length != relCnt then throw "DINST relAddr count mismatch"
            let rels ← parseU32Array relToks
            insts := insts.push {
              opcode := op, controls := ctrl, predicated := pr, coissue := co,
              predicateToken := ptok, operands := ops, relAddrTokens := rels
            }
          | [] => throw "missing DINST relAddr count"
        | other => throw s!"expected DINST, got {other}"
    match rem with
    | endLn :: tl =>
      if (splitToks endLn) != ["END_DECODED_SHADER_IR"] then
        throw s!"expected END_DECODED_SHADER_IR, got '{endLn}'"
      .ok ({ isVs := isVs, major := major, minor := minor,
             usesTexture := usesTex, samplerTexTypes := sampTT, insts := insts }, tl)
    | [] => throw "missing END_DECODED_SHADER_IR"

private def parseLowerDecls (lines : List String) : Except String (LowerDecls × List String) := do
  match lines with
  | [] => .error "missing LOWER_DECLS"
  | hdr :: rest0 =>
    if (splitToks hdr) != ["LOWER_DECLS"] then
      throw s!"expected LOWER_DECLS, got '{hdr}'"
    let mut defInts : List (Nat × UInt32 × UInt32 × UInt32 × UInt32) := []
    let mut defBools : List (Nat × Bool) := []
    let mut scratchKinds : List (Nat × Nat × Nat) := []
    let mut inputMeta : List LowerInputMeta := []
    let mut outputMeta : List LowerOutputMeta := []
    let mut samplerMeta : List LowerSamplerMeta := []
    let mut rem := rest0
    let mut done := false
    while !done do
      match rem with
      | [] => throw "missing END_LOWER_DECLS"
      | ln :: tl =>
        rem := tl
        match splitToks ln with
        | ["END_LOWER_DECLS"] => done := true
        | ["DEF_I", idx, x, y, z, w] =>
          defInts := defInts ++ [(← parseNatTok idx, ← parseU32Tok x, ← parseU32Tok y,
                                  ← parseU32Tok z, ← parseU32Tok w)]
        | ["DEF_B", idx, b] =>
          defBools := defBools ++ [(← parseNatTok idx, ← parseBoolTok b)]
        | ["SCRATCH_KIND", sid, rk, cnt] =>
          scratchKinds := scratchKinds ++ [(← parseNatTok sid, ← parseNatTok rk, ← parseNatTok cnt)]
        | ["IN_META", iid, ri, sem, u, ui, loc, cent] =>
          inputMeta := inputMeta ++ [{
            inId := ← parseNatTok iid, regIdx := ← parseNatTok ri,
            semanticOrd := ← parseNatTok sem, usage := ← parseNatTok u,
            usageIdx := ← parseNatTok ui, locationIdx := ← parseNatTok loc,
            centroid := ← parseBoolTok cent
          }]
        | ["OUT_META", oid, ri, sem, u, ui, loc, ok, lns] =>
          outputMeta := outputMeta ++ [{
            outId := ← parseNatTok oid, regIdx := ← parseNatTok ri,
            semanticOrd := ← parseNatTok sem, usage := ← parseNatTok u,
            usageIdx := ← parseNatTok ui, locationIdx := ← parseNatTok loc,
            originKindOrd := ← parseNatTok ok, lanes := ← parseNatTok lns
          }]
        | ["SMP_META", sid, ri, tt] =>
          samplerMeta := samplerMeta ++ [{
            smpId := ← parseNatTok sid, regIdx := ← parseNatTok ri,
            texTypeOrd := ← parseNatTok tt
          }]
        | other => throw s!"invalid LOWER_DECLS line: {other}"
    .ok ({ defInts := defInts, defBools := defBools, scratchKinds := scratchKinds,
           inputMeta := inputMeta, outputMeta := outputMeta, samplerMeta := samplerMeta }, rem)

partial def parseLowerNodes (count : Nat) (lines : List String) :
    Except String (List LowerTraceNode × List String) := do
  let mut out : List LowerTraceNode := []
  let mut rem := lines
  for _ in List.range count do
    match rem with
    | [] => throw "unexpected EOF in LOWER_BODY"
    | ln :: tl =>
      rem := tl
      match splitToks ln with
      | ["BLOCK", bidT, stepCntT] =>
        let bid ← parseNatTok bidT
        let scnt ← parseNatTok stepCntT
        let mut steps : List LowerStep := []
        for _ in List.range scnt do
          match rem with
          | [] => throw "truncated STEP list"
          | sln :: stl =>
            rem := stl
            match splitToks sln with
            | ["STEP", pcT, ibT, ieT, drkT, driT, wvT, ltT, padT] =>
              let pc ← parseNatTok pcT
              let ib ← parseNatTok ibT
              let ie ← parseNatTok ieT
              let drk ← parseOptNatTok drkT
              let dri ← parseNatTok driT
              let wv ← parseOptNatTok wvT
              let lt ← parseOptNatTok ltT
              let pad ← parseNatTok padT
              steps := steps ++ [{
                pc := pc, instBegin := ib, instEnd := ie,
                dstReg := drk.map (fun k => (k, dri)),
                writtenVal := wv, legacyTexm := lt, padCount := pad
              }]
            | other => throw s!"expected STEP, got {other}"
        match rem with
        | eln :: etl =>
          if (splitToks eln) != ["END_BLOCK"] then throw s!"expected END_BLOCK, got '{eln}'"
          rem := etl
        | [] => throw "missing END_BLOCK"
        out := out ++ [.block bid steps]
      | ["IF", pcT, cbT, cvT, cibT, mbT, teT, eiT, ttT, etT, pgT, tcT, ecT] =>
        let pc ← parseNatTok pcT
        let cb ← parseNatTok cbT
        let cv ← parseNatTok cvT
        let cib ← parseNatTok cibT
        let mb ← parseOptNatTok mbT
        let te ← parseOptNatTok teT
        let ei ← parseOptNatTok eiT
        let tt ← parseBoolTok ttT
        let et ← parseBoolTok etT
        let pg ← parseBoolTok pgT
        let tc ← parseNatTok tcT
        let ec ← parseNatTok ecT
        let (mmap, rem1) ← parseRegMapLine "MERGE_MAP" rem
        let (tbody, rem2) ← parseLowerNodes tc rem1
        let (ebody, rem3) ← parseLowerNodes ec rem2
        match rem3 with
        | eln :: etl =>
          if (splitToks eln) != ["END_IF"] then throw s!"expected END_IF, got '{eln}'"
          rem := etl
        | [] => throw "missing END_IF"
        out := out ++ [.ifNode pc cb cv cib mb te ei tt et pg tbody ebody mmap]
      | ["LOOP", pcT, phT, hdT, exT, ipT, alT, cvT, cibT, ilT, laT, bcT] =>
        let pc ← parseNatTok pcT
        let ph ← parseNatTok phT
        let hd ← parseNatTok hdT
        let ex ← parseNatTok exT
        let ip ← parseNatTok ipT
        let al ← parseOptNatTok alT
        let cv ← parseNatTok cvT
        let cib ← parseNatTok cibT
        let il ← parseBoolTok ilT
        let la ← parseOptNatTok laT
        let bc ← parseNatTok bcT
        let (dirty, rem1) ← parseRegMapLine "DIRTY_PHIS" rem
        let (emap, rem2) ← parseRegMapLine "EXIT_MAP" rem1
        let (lbody, rem3) ← parseLowerNodes bc rem2
        match rem3 with
        | eln :: etl =>
          if (splitToks eln) != ["END_LOOP"] then throw s!"expected END_LOOP, got '{eln}'"
          rem := etl
        | [] => throw "missing END_LOOP"
        out := out ++ [.loopNode pc ph hd ex ip al cv cib il la dirty emap lbody]
      | ["BREAK", pcT, pbT, exT, cvT, cbT, cibT] =>
        out := out ++ [.breakNode (← parseNatTok pcT) (← parseNatTok pbT) (← parseNatTok exT)
                                  (← parseOptNatTok cvT) (← parseOptNatTok cbT)
                                  (← parseNatTok cibT)]
      | ["CALL", cidT, enT, cbT, exT, bcT] =>
        let cid ← parseNatTok cidT
        let en ← parseNatTok enT
        let cb ← parseNatTok cbT
        let ex ← parseOptNatTok exT
        let bc ← parseNatTok bcT
        let (emap, rem1) ← parseRegMapLine "EXIT_MAP" rem
        let (cbody, rem2) ← parseLowerNodes bc rem1
        match rem2 with
        | eln :: etl =>
          if (splitToks eln) != ["END_CALL"] then throw s!"expected END_CALL, got '{eln}'"
          rem := etl
        | [] => throw "missing END_CALL"
        out := out ++ [.callNode cid en cb ex emap cbody]
      | ["CALL_RET", pcT, pbT, exT] =>
        out := out ++ [.callRetNode (← parseNatTok pcT) (← parseNatTok pbT) (← parseNatTok exT)]
      | ["RET", pcT, blkT, epT, eibT] =>
        out := out ++ [.retNode (← parseNatTok pcT) (← parseNatTok blkT)
                                (← parseBoolTok epT) (← parseNatTok eibT)]
      | ["DEAD_SKIP", bT, eT] =>
        out := out ++ [.deadSkip (← parseNatTok bT) (← parseNatTok eT)]
      | other => throw s!"invalid LOWER_BODY node: {other}"
  .ok (out, rem)

def parseLowerTraceV1 (lines : List String) : Except String LowerTrace := do
  match lines with
  | hdr :: modeLn :: rawLn :: rest0 =>
    if hdr.trimAscii.toString != "LOWER_TRACE_V1" then
      throw s!"expected LOWER_TRACE_V1, got '{hdr}'"
    let strict ← match splitToks modeLn with
      | ["MODE", "strict"] => .ok true
      | ["MODE", "relaxed"] => .ok false
      | other => .error s!"expected MODE strict|relaxed, got {other}"
    let rawWords ← match splitToks rawLn with
      | "RAW_WORDS" :: nT :: wToks =>
        let n ← parseNatTok nT
        if wToks.length != n then .error "RAW_WORDS length mismatch"
        else parseU32Array wToks
      | other => .error s!"expected RAW_WORDS, got {other}"
    let (cppDec, rest1) ← parseDecodedD3dbc rest0
    let (decls, rest2) ← parseLowerDecls rest1
    match rest2 with
    | irHdr :: rest3 =>
      if (splitToks irHdr) != ["IR"] then throw s!"expected IR, got '{irHdr}'"
      let (ir, rest4) ← parseIrModuleLines rest3
      match rest4 with
      | bodyHdr :: rest5 =>
        match splitToks bodyHdr with
        | ["LOWER_BODY", nT] =>
          let n ← parseNatTok nT
          let (nodes, rest6) ← parseLowerNodes n rest5
          match rest6 with
          | endLn :: _ =>
            if (splitToks endLn) != ["END_LOWER_BODY"] then
              throw s!"expected END_LOWER_BODY, got '{endLn}'"
            .ok { strictFloat := strict, rawWords := rawWords, cppDecoded := cppDec,
                  decls := decls, ir := ir, body := nodes }
          | [] => throw "missing END_LOWER_BODY"
        | other => throw s!"expected LOWER_BODY <n>, got {other}"
      | [] => throw "missing LOWER_BODY"
    | [] => throw "missing IR"
  | _ => .error "truncated LOWER_TRACE_V1"

end Dxmt9D3dbcValidator
