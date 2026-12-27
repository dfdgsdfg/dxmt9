import Dxmt9D3d8

/-!
# Executable Lean 4 Differential Oracle (`dxmt9-d3d8-lean-oracle`)

Commands:
- `ping` -> `pong`
- `SDK_VER <u32>` -> `0|1`
- `WHQL <u32>` -> `<u32>`
- `TSS_SAMP <u32>` -> `none | <samp>`
- `RS_CLASS <u32>` -> `forward | zbias | swvp | npatch | noop`
- `PP8 <swapEffect> <win01> <flags> <interval>` -> `<se9> <msq> <win01> <flags> <pi9>`
- `CAPS8 <caps2> <vsVer> <psVer> <maxConst>` -> `<caps2> <vsVer> <psVer> <maxConst>`
- `COPY_POOL <src012> <dst012>` -> `update | stretch | getrt | cpu`
- `SET_RT <curRt> <hasNew01> <newRt>` -> `<rt>`
- `VSH_IS <handle>` -> `0|1`
- `VSH_ALLOC <slot>` -> `<handle>`
- `VSD_PARSE <tok0> <tok1> ...` -> `ok <elemCount> <constCount> | err <reason>`
- `WRAP_STEP <base> <inner> <ext> <alive01> <cached01> <get|add|rel>` -> `<inner> <ext> <alive01> <cached01>`
- `quit` -> exits loop
-/

open Dxmt9D3d8

private def bool01 (b : Bool) : String := if b then "1" else "0"

private def parseNat? (s : String) : Option Nat := s.toNat?

private def rsClassStr : StateTranslate.D3d8RsAction → String
  | .forwardToD3d9 => "forward"
  | .mapZBiasToDepthBias => "zbias"
  | .routeSwvpMethod => "swvp"
  | .routeNPatchMode => "npatch"
  | .shadowNoOp => "noop"

private def poolOfNat? : Nat → Option StateTranslate.PoolKind
  | 0 => some .defaultPool
  | 1 => some .managed
  | 2 => some .systemMem
  | _ => none

private def copyPathStr : StateTranslate.CopyRectsPath → String
  | .updateSurface => "update"
  | .stretchRectNone => "stretch"
  | .getRenderTargetData => "getrt"
  | .cpuLockRectCopy => "cpu"

private def declErrStr : Decl.DeclError → String
  | .missingEnd => "missing_end"
  | .streamTessUnsupported => "stream_tess"
  | .tessellatorUnsupported => "tessellator"
  | .reservedToken => "reserved"
  | .badRegister => "bad_reg"
  | .badDataType => "bad_type"
  | .truncatedConst => "trunc_const"
  | .truncatedExt => "trunc_ext"
  | .offsetOverflow => "offset_overflow"

private def parseNatList (xs : List String) : Option (List Nat) :=
  xs.mapM parseNat?

private def handleLine (line : String) : String :=
  let toks := line.trimAscii.toString.splitOn " " |>.filter (· != "") |>.toArray
  if toks.isEmpty then ""
  else
    match toks.toList with
    | ["ping"] => "pong"
    | ["quit"] => ""
    | ["SDK_VER", v] =>
      match parseNat? v with
      | some n => bool01 (StateTranslate.validateSdkVersion n)
      | none => "ERR"
    | ["WHQL", f] =>
      match parseNat? f with
      | some n => toString (StateTranslate.translateWhqlFlags n)
      | none => "ERR"
    | ["TSS_SAMP", t] =>
      match parseNat? t with
      | some n =>
        match StateTranslate.translateTssToSampler n with
        | some s => toString s
        | none => "none"
      | none => "ERR"
    | ["RS_CLASS", r] =>
      match parseNat? r with
      | some n => rsClassStr (StateTranslate.classifyD3d8RenderState n)
      | none => "ERR"
    | ["PP8", se, w, fl, pi] =>
      match parseNat? se, parseNat? w, parseNat? fl, parseNat? pi with
      | some seN, some wN, some flN, some piN =>
        let res := StateTranslate.translatePresentParams8To9
          { swapEffect := seN, windowed := wN != 0, flags := flN, fullscreenInterval := piN }
        s!"{res.swapEffect} {res.multiSampleQuality} {bool01 res.windowed} {res.flags} {res.presentationInterval}"
      | _, _, _, _ => "ERR"
    | ["CAPS8", c2, vs, ps, mc] =>
      match parseNat? c2, parseNat? vs, parseNat? ps, parseNat? mc with
      | some c2N, some vsN, some psN, some mcN =>
        let res := StateTranslate.clampCaps9To8
          { caps2 := c2N, vsVersion := vsN, psVersion := psN, maxVsConst := mcN }
        s!"{res.caps2} {res.vsVersion} {res.psVersion} {res.maxVsConst}"
      | _, _, _, _ => "ERR"
    | ["COPY_POOL", s, d] =>
      match parseNat? s >>= poolOfNat?, parseNat? d >>= poolOfNat? with
      | some sP, some dP => copyPathStr (StateTranslate.dispatchCopyRectsPool sP dP)
      | _, _ => "ERR"
    | ["SET_RT", cur, hasNew, nw] =>
      match parseNat? cur, parseNat? hasNew, parseNat? nw with
      | some curN, some hnN, some nwN =>
        toString (StateTranslate.planSetRenderTarget curN (hnN != 0) nwN)
      | _, _, _ => "ERR"
    | ["VSH_IS", h] =>
      match parseNat? h with
      | some n => bool01 (HandleStateBlock.isVertexShaderHandle n)
      | none => "ERR"
    | ["VSH_ALLOC", s] =>
      match parseNat? s with
      | some n => toString (HandleStateBlock.allocVsHandle n)
      | none => "ERR"
    | "VSD_PARSE" :: rest =>
      match parseNatList rest with
      | some words =>
        match Decl.parseD3dvsd words with
        | .ok st => s!"ok {st.elements.length} {st.consts.length}"
        | .error e => s!"err {declErrStr e}"
      | none => "ERR"
    | ["WRAP_STEP", base, inner, ext, alive, cached, op] =>
      match parseNat? base, parseNat? inner, parseNat? ext, parseNat? alive, parseNat? cached with
      | some bN, some iN, some eN, some aN, some cN =>
        let st : WrapperCache.State :=
          { innerBaseRefs := bN, innerRefs := iN, extRefs := eN
          , wrapperAlive := aN != 0, cached := cN != 0 }
        let out? := match op with
          | "get" => some (WrapperCache.wrapGet st)
          | "add" => WrapperCache.addRef st
          | "rel" => WrapperCache.release st
          | _ => none
        match out? with
        | some o => s!"{o.innerRefs} {o.extRefs} {bool01 o.wrapperAlive} {bool01 o.cached}"
        | none => "none"
      | _, _, _, _, _ => "ERR"
    | _ => "ERR"

partial def loop (stdin stdout : IO.FS.Stream) : IO Unit := do
  let line ← stdin.getLine
  if line.isEmpty then
    pure ()
  else
    let trimmed := line.trimAscii.toString
    if trimmed == "quit" then
      pure ()
    else
      let resp := handleLine trimmed
      if !resp.isEmpty then
        stdout.putStrLn resp
        stdout.flush
      loop stdin stdout

def main : IO Unit := do
  let stdin ← IO.getStdin
  let stdout ← IO.getStdout
  loop stdin stdout
