import Dxmt9D3dbcValidator.D3dbcDecode

/-!
# Certified D3DBC Front-End — Acyclic Subroutine Inliner (`F-SHADER-5.2`)

Pure core-only Lean 4 implementation mirroring `discoverLabelRanges` and
`inlineShaderSubroutines` in `src/dxmt9/shader/dxmt9_shader_decoder.cpp`.
All loops use structural fuel recursion.
-/

namespace Dxmt9D3dbcValidator

open Dxmt9Semantics.D3dbc

structure LabelRange where
  label : Nat
  labelInst : Nat
  bodyBegin : Nat
  retInst : Nat
  deriving DecidableEq, Repr, BEq, Inhabited

def decodeLabelIdx (tok : UInt32) : Nat :=
  d3dbcDecodeRegisterIndex tok.toNat

private def findLabelRange? (labels : List LabelRange) (label : Nat) : Option LabelRange :=
  labels.find? fun r => r.label == label

private def insideLabelRange (labels : List LabelRange) (idx : Nat) : Bool :=
  labels.any fun r => idx >= r.labelInst && idx <= r.retInst

private def collectAliases (insts : Array D3dbcInst) :
    Nat → Nat → List Nat → Except String (Nat × List Nat)
  | 0, pos, acc => .ok (pos, acc.reverse)
  | fuel + 1, pos, acc =>
    match insts[pos]? with
    | some inst =>
      if inst.opcode == kD3DSIO_LABEL then
        match inst.operands[0]? with
        | none => .error "InvalidOpcode"
        | some tok => collectAliases insts fuel (pos + 1) (decodeLabelIdx tok :: acc)
      else .ok (pos, acc.reverse)
    | none => .ok (pos, acc.reverse)

private def hasDupNat : List Nat → Bool
  | [] => false
  | x :: xs => xs.contains x || hasDupNat xs

private def findLabelRet (insts : Array D3dbcInst) :
    Nat → Nat → Nat → Except String Nat
  | 0, _, _ => .error "InvalidOpcode"
  | fuel + 1, j, depth =>
    match insts[j]? with
    | none => .error "InvalidOpcode"
    | some inst =>
      let op := inst.opcode
      if op == kD3DSIO_LABEL then
        .error "InvalidOpcode"
      else if op == kD3DSIO_IF || op == kD3DSIO_IFC || op == kD3DSIO_LOOP || op == kD3DSIO_REP then
        findLabelRet insts fuel (j + 1) (depth + 1)
      else if op == kD3DSIO_ENDIF || op == kD3DSIO_ENDLOOP || op == kD3DSIO_ENDREP then
        if depth == 0 then .error "InvalidOpcode"
        else findLabelRet insts fuel (j + 1) (depth - 1)
      else if op == kD3DSIO_RET && depth == 0 then
        .ok j
      else
        findLabelRet insts fuel (j + 1) depth

private def discoverLabelsAux (insts : Array D3dbcInst) :
    Nat → Nat → List LabelRange → Except String (List LabelRange)
  | 0, _, acc => .ok acc
  | fuel + 1, i, acc =>
    match insts[i]? with
    | none => .ok acc
    | some inst =>
      if inst.opcode != kD3DSIO_LABEL then
        discoverLabelsAux insts fuel (i + 1) acc
      else
        match collectAliases insts (insts.size + 1) i [] with
        | .error e => .error e
        | .ok (bodyBegin, aliases) =>
          if hasDupNat aliases || aliases.any (fun a => (findLabelRange? acc a).isSome) then
            .error "InvalidOpcode"
          else
            match findLabelRet insts (insts.size + 1) bodyBegin 0 with
            | .error e => .error e
            | .ok retIdx =>
              let added := aliases.map fun a =>
                { label := a, labelInst := i, bodyBegin := bodyBegin, retInst := retIdx }
              discoverLabelsAux insts fuel (retIdx + 1) (acc ++ added)

def discoverLabelRanges (insts : Array D3dbcInst) : Except String (List LabelRange) :=
  discoverLabelsAux insts (insts.size + 1) 0 []

private def mkInternalInst (op : Nat) (ctrl : Nat := 0) : D3dbcInst :=
  { opcode := op, controls := ctrl, predicated := false, coissue := false,
    predicateToken := 0, operands := #[], relAddrTokens := #[] }

private def mkPredIfInst (predTok : UInt32) : D3dbcInst :=
  let tok : UInt32 :=
    if predTok != 0 then predTok
    else UInt32.ofNat (0x80000000 ||| ((19 &&& 7) <<< 28) ||| (((19 >>> 3) &&& 3) <<< 11))
  { opcode := kD3DSIO_IF, controls := 0, predicated := false, coissue := false,
    predicateToken := 0, operands := #[tok], relAddrTokens := #[0] }

private def expandRange (insts : Array D3dbcInst) (labels : List LabelRange) :
    Nat → Nat → Nat → List Nat → Nat → Array D3dbcInst →
    Except String (Nat × Array D3dbcInst)
  | 0, _, _, _, _, _ => .error "CallDepthExceeded"
  | fuel + 1, i, stop, active, nextFrame, out =>
    if i >= stop then
      .ok (nextFrame, out)
    else
      match insts[i]? with
      | none => .ok (nextFrame, out)
      | some inst =>
        if inst.opcode == kD3DSIO_LABEL then
          match inst.operands[0]? with
          | none => .error "InvalidOpcode"
          | some tok =>
            let nextI := match findLabelRange? labels (decodeLabelIdx tok) with
              | some r => r.retInst + 1
              | none => i + 1
            expandRange insts labels fuel nextI stop active nextFrame out
        else if inst.opcode == kD3DSIO_RET then
          expandRange insts labels fuel (i + 1) stop active nextFrame
            (out.push (mkInternalInst kInternalCallRet))
        else if inst.opcode == kD3DSIO_CALL || inst.opcode == kD3DSIO_CALLNZ then
          match inst.operands[0]? with
          | none => .error "InvalidOpcode"
          | some lblTok =>
            let lbl := decodeLabelIdx lblTok
            match findLabelRange? labels lbl with
            | none => .error "InvalidOpcode"
            | some range =>
              if active.contains lbl then
                .error "InvalidOpcode"
              else
                let preOutRes : Except String (Array D3dbcInst) :=
                  if inst.opcode == kD3DSIO_CALLNZ then
                    match inst.operands[1]? with
                    | none => .error "InvalidOpcode"
                    | some bTok =>
                      let bRel := inst.relAddrTokens.getD 1 0
                      .ok (out.push {
                        opcode := kD3DSIO_IF, controls := 0,
                        predicated := inst.predicated, coissue := false,
                        predicateToken := inst.predicateToken,
                        operands := #[bTok], relAddrTokens := #[bRel]
                      })
                  else if inst.predicated then
                    .ok (out.push (mkPredIfInst inst.predicateToken))
                  else .ok out
                match preOutRes with
                | .error e => .error e
                | .ok out1 =>
                  let frameId := nextFrame
                  let out2 := out1.push (mkInternalInst kInternalCallBegin frameId)
                  match expandRange insts labels fuel range.bodyBegin (range.retInst + 1)
                          (lbl :: active) (nextFrame + 1) out2 with
                  | .error e => .error e
                  | .ok (nextFrame', out3) =>
                    let out4 := out3.push (mkInternalInst kInternalCallEnd frameId)
                    let out5 :=
                      if inst.opcode == kD3DSIO_CALLNZ || inst.predicated then
                        out4.push (mkInternalInst kD3DSIO_ENDIF)
                      else out4
                    expandRange insts labels fuel (i + 1) stop active nextFrame' out5
        else
          expandRange insts labels fuel (i + 1) stop active nextFrame (out.push inst)

private def inlineTop (insts : Array D3dbcInst) (labels : List LabelRange) :
    Nat → Nat → Nat → Array D3dbcInst → Except String (Array D3dbcInst)
  | 0, _, _, out => .ok out
  | fuel + 1, i, nextFrame, out =>
    if i >= insts.size then .ok out
    else if insideLabelRange labels i then
      inlineTop insts labels fuel (i + 1) nextFrame out
    else
      match expandRange insts labels (insts.size * 4 + 16) i (i + 1) [] nextFrame out with
      | .error e => .error e
      | .ok (nextFrame', out') =>
        inlineTop insts labels fuel (i + 1) nextFrame' out'

/-- Total acyclic subroutine inliner mirroring `inlineShaderSubroutines`. -/
def inlineD3dbcSubroutines (prog : DecodedD3dbc) : Except String DecodedD3dbc :=
  if !(prog.insts.toList.any fun inst => inst.opcode == kD3DSIO_LABEL) then
    .ok prog
  else
    match discoverLabelRanges prog.insts with
    | .error e => .error e
    | .ok labels =>
      match inlineTop prog.insts labels (prog.insts.size + 1) 0 0 #[] with
      | .error e => .error e
      | .ok expanded => .ok { prog with insts := expanded }

theorem inlineD3dbcSubroutines_no_labels_id (prog : DecodedD3dbc)
    (h : prog.insts.toList.any (fun inst => inst.opcode == kD3DSIO_LABEL) = false) :
    inlineD3dbcSubroutines prog = .ok prog := by
  simp [inlineD3dbcSubroutines, h]

theorem inlineD3dbcSubroutines_deterministic (prog : DecodedD3dbc) (a b : DecodedD3dbc)
    (ha : inlineD3dbcSubroutines prog = .ok a) (hb : inlineD3dbcSubroutines prog = .ok b) :
    a = b := by
  rw [ha] at hb
  exact Except.ok.inj hb

theorem inlineD3dbcSubroutines_rejects_recursive_call :
    let prog : DecodedD3dbc := {
      isVs := false, major := 3, minor := 0, usesTexture := false,
      samplerTexTypes := Array.replicate 16 0,
      insts := #[
        { opcode := kD3DSIO_CALL, controls := 0, predicated := false, coissue := false,
          predicateToken := 0, operands := #[0], relAddrTokens := #[0] },
        { opcode := kD3DSIO_RET, controls := 0, predicated := false, coissue := false,
          predicateToken := 0, operands := #[], relAddrTokens := #[] },
        { opcode := kD3DSIO_LABEL, controls := 0, predicated := false, coissue := false,
          predicateToken := 0, operands := #[0], relAddrTokens := #[0] },
        { opcode := kD3DSIO_CALL, controls := 0, predicated := false, coissue := false,
          predicateToken := 0, operands := #[0], relAddrTokens := #[0] },
        { opcode := kD3DSIO_RET, controls := 0, predicated := false, coissue := false,
          predicateToken := 0, operands := #[], relAddrTokens := #[] }
      ]
    }
    inlineD3dbcSubroutines prog = .error "InvalidOpcode" := rfl

theorem inlineD3dbcSubroutines_rejects_duplicate_label :
    let prog : DecodedD3dbc := {
      isVs := false, major := 3, minor := 0, usesTexture := false,
      samplerTexTypes := Array.replicate 16 0,
      insts := #[
        { opcode := kD3DSIO_LABEL, controls := 0, predicated := false, coissue := false,
          predicateToken := 0, operands := #[5], relAddrTokens := #[0] },
        { opcode := kD3DSIO_RET, controls := 0, predicated := false, coissue := false,
          predicateToken := 0, operands := #[], relAddrTokens := #[] },
        { opcode := kD3DSIO_LABEL, controls := 0, predicated := false, coissue := false,
          predicateToken := 0, operands := #[5], relAddrTokens := #[0] },
        { opcode := kD3DSIO_RET, controls := 0, predicated := false, coissue := false,
          predicateToken := 0, operands := #[], relAddrTokens := #[] }
      ]
    }
    inlineD3dbcSubroutines prog = .error "InvalidOpcode" := rfl

theorem inlineD3dbcSubroutines_rejects_missing_ret :
    let prog : DecodedD3dbc := {
      isVs := false, major := 3, minor := 0, usesTexture := false,
      samplerTexTypes := Array.replicate 16 0,
      insts := #[
        { opcode := kD3DSIO_LABEL, controls := 0, predicated := false, coissue := false,
          predicateToken := 0, operands := #[1], relAddrTokens := #[0] },
        { opcode := 1, controls := 0, predicated := false, coissue := false,
          predicateToken := 0, operands := #[0x800f0000, 0x80e40000], relAddrTokens := #[0, 0] }
      ]
    }
    inlineD3dbcSubroutines prog = .error "InvalidOpcode" := rfl

theorem inlineD3dbcSubroutines_eliminates_labels_and_calls :
    let prog : DecodedD3dbc := {
      isVs := false, major := 3, minor := 0, usesTexture := false,
      samplerTexTypes := Array.replicate 16 0,
      insts := #[
        { opcode := kD3DSIO_CALL, controls := 0, predicated := false, coissue := false,
          predicateToken := 0, operands := #[2], relAddrTokens := #[0] },
        { opcode := kD3DSIO_RET, controls := 0, predicated := false, coissue := false,
          predicateToken := 0, operands := #[], relAddrTokens := #[] },
        { opcode := kD3DSIO_LABEL, controls := 0, predicated := false, coissue := false,
          predicateToken := 0, operands := #[2], relAddrTokens := #[0] },
        { opcode := 1, controls := 0, predicated := false, coissue := false,
          predicateToken := 0, operands := #[0x800f0000, 0x80e40000], relAddrTokens := #[0, 0] },
        { opcode := kD3DSIO_RET, controls := 0, predicated := false, coissue := false,
          predicateToken := 0, operands := #[], relAddrTokens := #[] }
      ]
    }
    (match inlineD3dbcSubroutines prog with
     | .ok out => out.insts.toList.all fun i =>
         i.opcode != kD3DSIO_LABEL && i.opcode != kD3DSIO_CALL && i.opcode != kD3DSIO_CALLNZ
     | .error _ => false) = true := rfl

end Dxmt9D3dbcValidator
