import Dxmt9State

/-!
# Executable Lean 4 Differential Oracle (`dxmt9-state-lean-oracle`, R-VERIF-11)

Line-oriented stdin/stdout protocol used by `dxmt9-state-lean-differential-spec`
to cross-check `DirectBindingShadow`, `DirectPsoMemo`, and `ConstShadow`
step-by-step against the proved Lean 4 models.
-/

open Dxmt9State

private def parseNat? (s : String) : Option Nat := s.toNat?
private def bool01 (b : Bool) : String := if b then "1" else "0"

private structure MemoKey where
  setBucket : Nat
  keyId : Nat
  deriving DecidableEq, BEq

private structure Session where
  sh : BindingShadow.Shadow := {}
  memo : PsoMemo.Memo MemoKey := PsoMemo.Memo.empty { setBucket := 0, keyId := 0 }
  cd : ConstDirty.DirtyShadow := {}

private def handleLine (st : Session) (line : String) : Session × Option String :=
  let toks := (line.trimAscii.toString.splitOn " ").filter (· ≠ "") |>.toArray
  if toks.isEmpty then
    (st, some "")
  else
    match toks[0]! with
    | "quit" => (st, none)
    | "ping" => (st, some "pong")
    -- BindingShadow commands
    | "sh_reset" => ({ st with sh := BindingShadow.resetPass }, some "ok")
    | "sh_reset_m4" =>
      ({ st with sh := BindingShadow.resetPassPreserveMetal4Tables st.sh }, some "ok")
    | "sh_inv_consts" =>
      ({ st with sh := BindingShadow.invalidateAllConsts st.sh }, some "ok")
    | "sh_inv_aux" =>
      match toks[1]? >>= parseNat? with
      | some t => ({ st with sh := BindingShadow.invalidateAuxFsSlot0 st.sh (t != 0) }, some "ok")
      | none => (st, some "error bad_args")
    | "sh_inv_tex" => ({ st with sh := BindingShadow.invalidateAllTextures st.sh }, some "ok")
    | "sh_inv_streams" => ({ st with sh := BindingShadow.invalidateAllStreams st.sh }, some "ok")
    | "sh_pso" =>
      match toks[1]? >>= parseNat? with
      | some h =>
        let (sh', emit) := BindingShadow.decidePsoBind st.sh h
        ({ st with sh := sh' }, some (bool01 emit))
      | none => (st, some "error bad_args")
    | "sh_const" =>
      if toks.size == 4 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]! with
        | some s, some h, some off =>
          let (sh', act) := BindingShadow.decideConstBind st.sh s h off
          ({ st with sh := sh' }, some s!"{act.toNat}")
        | _, _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "sh_stream" =>
      if toks.size == 5 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!, parseNat? toks[4]! with
        | some slot, some h, some off, some str =>
          let (sh', act) := BindingShadow.decideStreamBind st.sh slot h off str
          ({ st with sh := sh' }, some s!"{act.toNat}")
        | _, _, _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "sh_vsbank" =>
      if toks.size == 3 then
        match parseNat? toks[1]!, parseNat? toks[2]! with
        | some b, some addr =>
          let (sh', emit) := BindingShadow.decideVsBankBind st.sh b addr
          ({ st with sh := sh' }, some (bool01 emit))
        | _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "sh_psbank" =>
      if toks.size == 3 then
        match parseNat? toks[1]!, parseNat? toks[2]! with
        | some b, some addr =>
          let (sh', emit) := BindingShadow.decidePsBankBind st.sh b addr
          ({ st with sh := sh' }, some (bool01 emit))
        | _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "sh_ftex" =>
      if toks.size == 3 then
        match parseNat? toks[1]!, parseNat? toks[2]! with
        | some s, some h =>
          let (sh', emit) := BindingShadow.decideFragTexBind st.sh s h
          ({ st with sh := sh' }, some (bool01 emit))
        | _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "sh_fsamp" =>
      if toks.size == 3 then
        match parseNat? toks[1]!, parseNat? toks[2]! with
        | some s, some h =>
          let (sh', emit) := BindingShadow.decideFragSampBind st.sh s h
          ({ st with sh := sh' }, some (bool01 emit))
        | _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "sh_rast" =>
      if toks.size == 6 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!, parseNat? toks[4]!,
              parseNat? toks[5]! with
        | some fm, some cm, some db, some sb, some dc =>
          let (sh', d) := BindingShadow.decideRasterizerBindDelta st.sh
            { fillMode := fm, cullMode := cm, depthBiasBits := db, slopeBiasBits := sb,
              depthClipMode := dc }
          ({ st with sh := sh' },
           some s!"{bool01 d.initClipWinding} {bool01 d.fillChanged} {bool01 d.cullChanged} {bool01 d.biasChanged} {bool01 d.depthClipChanged}")
        | _, _, _, _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    -- DirectPsoMemo commands
    | "memo_clear" =>
      ({ st with memo := PsoMemo.Memo.clear st.memo }, some "ok")
    | "memo_find" =>
      if toks.size == 3 then
        match parseNat? toks[1]!, parseNat? toks[2]! with
        | some setB, some kid =>
          match PsoMemo.Memo.find MemoKey.setBucket st.memo { setBucket := setB, keyId := kid } with
          | none => (st, some "none")
          | some r => (st, some s!"some {r.handle} {bool01 r.samplerLodBias}")
        | _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "memo_find_ex" =>
      if toks.size == 3 then
        match parseNat? toks[1]!, parseNat? toks[2]! with
        | some setB, some kid =>
          match PsoMemo.Memo.find MemoKey.setBucket st.memo { setBucket := setB, keyId := kid } with
          | none => (st, some "none")
          | some r =>
            (st, some s!"some {r.handle} {bool01 r.samplerLodBias} {bool01 r.fragmentlessDepthOnly}")
        | _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "memo_insert" =>
      if toks.size == 5 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!, parseNat? toks[4]! with
        | some setB, some kid, some handle, some lod =>
          let m' := PsoMemo.Memo.insert MemoKey.setBucket st.memo
            { setBucket := setB, keyId := kid }
            { handle := handle, samplerLodBias := lod != 0 }
          ({ st with memo := m' }, some "ok")
        | _, _, _, _ => (st, some "error bad_args")
      else if toks.size == 6 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!,
              parseNat? toks[4]!, parseNat? toks[5]! with
        | some setB, some kid, some handle, some lod, some fragless =>
          let m' := PsoMemo.Memo.insert MemoKey.setBucket st.memo
            { setBucket := setB, keyId := kid }
            { handle := handle, samplerLodBias := lod != 0, fragmentlessDepthOnly := fragless != 0 }
          ({ st with memo := m' }, some "ok")
        | _, _, _, _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    -- ConstDirty commands
    | "cd_clear" => ({ st with cd := {} }, some "0 0")
    | "cd_mark" =>
      if toks.size == 3 then
        match parseNat? toks[1]!, parseNat? toks[2]! with
        | some s, some e =>
          let cd' := ConstDirty.markDirtyRange st.cd s e
          ({ st with cd := cd' }, some s!"{cd'.dirtyStart} {cd'.dirtyEnd}")
        | _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "cd_clear_range" =>
      if toks.size == 3 then
        match parseNat? toks[1]!, parseNat? toks[2]! with
        | some s, some e =>
          let cd' := ConstDirty.clearDirtyRange st.cd s e
          ({ st with cd := cd' }, some s!"{cd'.dirtyStart} {cd'.dirtyEnd}")
        | _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "cd_below" =>
      match toks[1]? >>= parseNat? with
      | some lim =>
        match ConstDirty.dirtyRangeBelow st.cd lim with
        | none => (st, some "none")
        | some (lo, hi) => (st, some s!"some {lo} {hi}")
      | none => (st, some "error bad_args")
    | "cd_is" =>
      match toks[1]? >>= parseNat? with
      | some r => (st, some (bool01 (r < ConstDirty.kMaxRegisters && st.cd.bits r)))
      | none => (st, some "error bad_args")
    | _ => (st, some "error unknown_cmd")

def main : IO Unit := do
  let stdin ← IO.getStdin
  let stdout ← IO.getStdout
  let mut st : Session := {}
  repeat do
    let line ← stdin.getLine
    if line.isEmpty then break
    let (st', respOpt) := handleLine st line
    st := st'
    match respOpt with
    | none => break
    | some "" => pure ()
    | some resp =>
      stdout.putStrLn resp
      stdout.flush
