import Dxmt9Formal

/-!
# Executable Lean 4 Differential Oracle (`dxmt9-formal-lean-oracle`, R-VERIF-12..16)

Line-oriented stdin/stdout oracle for Tier 1b, Tier 2a–2c, and Tier 3
differential C++ specs (`dxmt9-formal-lean-differential-spec`).
-/

private def parseNat? (s : String) : Option Nat := s.toNat?
private def bool01 (b : Bool) : String := if b then "1" else "0"

private def handleLine (wl : Dxmt9Lifetime.WaterlineState) (line : String) :
    Dxmt9Lifetime.WaterlineState × Option String :=
  let toks := (line.trimAscii.toString.splitOn " ").filter (· ≠ "") |>.toArray
  if toks.isEmpty then
    (wl, some "")
  else
    match toks[0]! with
    | "quit" => (wl, none)
    | "ping" => (wl, some "pong")
    -- Tier 1b: TBDR subresource mask
    | "tbdr_subres" =>
      if toks.size == 3 then
        match parseNat? toks[1]!, parseNat? toks[2]! with
        | some mip, some sl => (wl, some s!"{Dxmt9Pass.subresourceMask mip sl}")
        | _, _ => (wl, some "error bad_args")
      else (wl, some "error bad_args")
    -- Tier 2a: mark/reclaim + stateful ReplayWaterlineTracker
    | "life_reclaim" =>
      if toks.size == 4 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]! with
        | some dp, some lu, some comp =>
          (wl, some (bool01 (Dxmt9Lifetime.canReclaimRecord (dp != 0) lu comp)))
        | _, _, _ => (wl, some "error bad_args")
      else (wl, some "error bad_args")
    | "life_stamp" =>
      if toks.size == 3 then
        match parseNat? toks[1]!, parseNat? toks[2]! with
        | some cur, some st => (wl, some s!"{Dxmt9Lifetime.markStampUpper cur st}")
        | _, _ => (wl, some "error bad_args")
      else (wl, some "error bad_args")
    | "wl_reset" => ({}, some "0")
    | "wl_begin" =>
      let (wl', tok) := Dxmt9Lifetime.beginToken wl
      (wl', some s!"{tok} {wl'.completedWaterline}")
    | "wl_end" =>
      match toks[1]? >>= parseNat? with
      | some tok =>
        let wl' := Dxmt9Lifetime.endToken wl tok
        (wl', some s!"{wl'.completedWaterline}")
      | none => (wl, some "error bad_args")
    | "wl_resident" =>
      match toks[1]? >>= parseNat? with
      | some seq => (wl, some (bool01 (Dxmt9Lifetime.isResident wl seq)))
      | none => (wl, some "error bad_args")
    -- Tier 2b: Query replay receipt
    | "qry_receipt" =>
      if toks.size == 5 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!, parseNat? toks[4]! with
        | some cap, some adm, some rep, some term =>
          let st := Dxmt9Query.classifyReplayReceipt cap adm rep (term != 0)
          (wl, some s!"{st.toNat}")
        | _, _, _, _ => (wl, some "error bad_args")
      else (wl, some "error bad_args")
    -- Tier 2c: Wire V2 chunk geometry
    | "wire_geom" =>
      if toks.size == 12 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!, parseNat? toks[4]!,
              parseNat? toks[5]!, parseNat? toks[6]!, parseNat? toks[7]!, parseNat? toks[8]!,
              parseNat? toks[9]!, parseNat? toks[10]!, parseNat? toks[11]! with
        | some blobSz, some ver, some hdrB, some recS, some hdlS, some rtOff, some rCnt,
          some htOff, some hCnt, some paOff, some paB =>
          let hdr : Dxmt9Wire.ChunkHeader :=
            { version := ver, headerBytes := hdrB, recordStride := recS, handleStride := hdlS
            , recordTableOffset := rtOff, recordCount := rCnt, handleTableOffset := htOff
            , handleCount := hCnt, payloadArenaOffset := paOff, payloadArenaBytes := paB }
          (wl, some (bool01 (Dxmt9Wire.validateChunkGeometry blobSz hdr)))
        | _, _, _, _, _, _, _, _, _, _, _ => (wl, some "error bad_args")
      else (wl, some "error bad_args")
    -- Tier 3: AIR sampler cache axes & VS direct constant banks
    | "air_axes" =>
      if toks.size == 11 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!, parseNat? toks[4]!,
              parseNat? toks[5]!, parseNat? toks[6]!, parseNat? toks[7]!, parseNat? toks[8]!,
              parseNat? toks[9]!, parseNat? toks[10]! with
        | some boundM, some halfM, some f4M, some x8M, some depM, some shM,
          some unb, some samp, some decl, some ps1 =>
          let ctx : Dxmt9ShaderPolicy.AirSamplerContext :=
            { boundTexMask := boundM, halfSampleSafeMask := halfM, fetch4SamplerMask := f4M
            , x8AlphaOneTextureMask := x8M, sampledDepthTextureMask := depM
            , shadowCompareMask := shM, unboundTextureFallback := unb != 0
            , textureTypes := fun s => (s % 4) + 1 }
          let ax := Dxmt9ShaderPolicy.makeAirSamplerCacheAxes ctx samp decl (ps1 != 0)
          (wl, some s!"{ax.sampledSamplers} {ax.declaredSamplers} {ax.boundTextureMask} {ax.halfSampleSafeMask} {ax.fetch4SamplerMask} {ax.x8AlphaOneTextureMask} {ax.sampledDepthTextureMask} {ax.shadowCompareMask} {bool01 ax.unboundTextureFallback}")
        | _, _, _, _, _, _, _, _, _, _ => (wl, some "error bad_args")
      else (wl, some "error bad_args")
    | "vs_bank_reg" =>
      match toks[1]? >>= parseNat? with
      | some reg =>
        let b := Dxmt9ShaderPolicy.vsDirectBankForReg reg
        let sr := Dxmt9ShaderPolicy.vsDirectBankStartReg b
        let rc := Dxmt9ShaderPolicy.vsDirectBankRegCount b
        let loc := Dxmt9ShaderPolicy.vsDirectBankLocalOffset reg
        let slot := Dxmt9ShaderPolicy.vsDirectBankMetalSlot b
        (wl, some s!"{b} {sr} {rc} {loc} {slot}")
      | none => (wl, some "error bad_args")
    | "vs_bank_upload" =>
      if toks.size == 7 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!,
              parseNat? toks[4]!, parseNat? toks[5]!, parseNat? toks[6]! with
        | some usedM, some staleM, some idx, some ever, some val, some upB =>
          let d := Dxmt9ShaderPolicy.decideVsBankUpload usedM staleM (idx != 0) (ever != 0)
            (val != 0) upB
          (wl, some s!"{bool01 d.useDummy} {bool01 d.needUpload} {d.floatCount} {d.uploadBytes}")
        | _, _, _, _, _, _ => (wl, some "error bad_args")
      else (wl, some "error bad_args")
    | _ => (wl, some "error unknown_cmd")

def main : IO Unit := do
  let stdin ← IO.getStdin
  let stdout ← IO.getStdout
  let mut wl : Dxmt9Lifetime.WaterlineState := {}
  repeat do
    let line ← stdin.getLine
    if line.isEmpty then break
    let (wl', respOpt) := handleLine wl line
    wl := wl'
    match respOpt with
    | none => break
    | some "" => pure ()
    | some resp =>
      stdout.putStrLn resp
      stdout.flush
