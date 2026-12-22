import Dxmt9Semantics.ApiConstants
import Dxmt9TbdrValidator.TbdrLang

/-!
# Certified Validator for `PsSamplerTileCoordProof` (`Dxmt9TbdrValidator.PsCoordValidator`)

Independently runs a fail-closed static affine abstract interpreter over
`r0..r31`, `def`, `dcl`, control-flow invalidation, `mov`/`add`/`sub`/`mul`/`mad`,
`texld`/`texldp`/`texldl`/`texldd`, and multi-tap consistency using exact
reduced rationals (`PsRat`).
-/

namespace Dxmt9TbdrValidator

open Dxmt9Semantics.ApiConstants

def psRatTolDen : Nat := 1048576

def ratNorm (num : Int) (den : Nat) : PsRat :=
  if den == 0 then { num := 0, den := 0 }
  else if num == 0 then { num := 0, den := 1 }
  else
    let g := Nat.gcd num.natAbs den
    if g <= 1 then { num := num, den := den }
    else { num := num / (g : Int), den := den / g }

def ratIsFinite (r : PsRat) : Bool := r.den > 0
def ratIsZero (r : PsRat) : Bool := r.den > 0 && r.num == 0
def ratIsOne (r : PsRat) : Bool := r.den > 0 && r.num == (r.den : Int)

def ratNeg (r : PsRat) : PsRat :=
  if r.den == 0 then r else { num := -r.num, den := r.den }

def ratAdd (a b : PsRat) : PsRat :=
  if a.den == 0 || b.den == 0 then { num := 0, den := 0 }
  else ratNorm (a.num * (b.den : Int) + b.num * (a.den : Int)) (a.den * b.den)

def ratMul (a b : PsRat) : PsRat :=
  if a.den == 0 || b.den == 0 then { num := 0, den := 0 }
  else ratNorm (a.num * b.num) (a.den * b.den)

def ratEqWithin (a b : PsRat) (tolDen : Nat := psRatTolDen) : Bool :=
  a.den > 0 && b.den > 0 &&
  (a.num * (b.den : Int) - b.num * (a.den : Int)).natAbs * tolDen <= a.den * b.den

def constInvalid : PsAffineConstTrace :=
  { kind := .invalid, val := { num := 0, den := 1 } }

def constLit (r : PsRat) : PsAffineConstTrace :=
  if ratIsFinite r then { kind := .literal, val := ratNorm r.num r.den } else constInvalid

def constHost (reg lane : Nat) (mult : PsRat) : PsAffineConstTrace :=
  if ratIsFinite mult then
    { kind := .hostConst, constReg := reg, constLane := lane, val := ratNorm mult.num mult.den }
  else constInvalid

def constIsValid (c : PsAffineConstTrace) : Bool :=
  c.kind != .invalid && ratIsFinite c.val

def constIsZeroLit (c : PsAffineConstTrace) : Bool :=
  c.kind == .literal && ratIsZero c.val

def constIsOneLit (c : PsAffineConstTrace) : Bool :=
  c.kind == .literal && ratIsOne c.val

def constNeg (c : PsAffineConstTrace) : PsAffineConstTrace :=
  if !constIsValid c then constInvalid
  else { c with val := ratNeg c.val }

def constAdd (a b : PsAffineConstTrace) : PsAffineConstTrace :=
  if !constIsValid a || !constIsValid b then constInvalid
  else if constIsZeroLit a then b
  else if constIsZeroLit b then a
  else match a.kind, b.kind with
    | .literal, .literal =>
      let s := ratAdd a.val b.val
      if ratIsFinite s then constLit s else constInvalid
    | .hostConst, .hostConst =>
      if a.constReg == b.constReg && a.constLane == b.constLane then
        let m := ratAdd a.val b.val
        if !ratIsFinite m then constInvalid
        else if ratIsZero m then constLit { num := 0, den := 1 }
        else constHost a.constReg a.constLane m
      else constInvalid
    | _, _ => constInvalid

def constMul (a b : PsAffineConstTrace) : PsAffineConstTrace :=
  if !constIsValid a || !constIsValid b then constInvalid
  else if constIsZeroLit a || constIsZeroLit b then constLit { num := 0, den := 1 }
  else if constIsOneLit a then b
  else if constIsOneLit b then a
  else match a.kind, b.kind with
    | .literal, .literal => constLit (ratMul a.val b.val)
    | .literal, .hostConst => constHost b.constReg b.constLane (ratMul a.val b.val)
    | .hostConst, .literal => constHost a.constReg a.constLane (ratMul a.val b.val)
    | _, _ => constInvalid

def constEqWithin (a b : PsAffineConstTrace) : Bool :=
  if a.kind != b.kind then false
  else match a.kind with
    | .invalid => true
    | .literal => ratEqWithin a.val b.val
    | .hostConst => a.constReg == b.constReg && a.constLane == b.constLane && ratEqWithin a.val b.val

def proofEqWithin (a b : PsSamplerProofTrace) : Bool :=
  a.kind == b.kind &&
  a.tcIndex == b.tcIndex &&
  a.requiresProjWOne == b.requiresProjWOne &&
  constEqWithin a.scaleU b.scaleU &&
  constEqWithin a.biasU b.biasU &&
  constEqWithin a.scaleV b.scaleV &&
  constEqWithin a.biasV b.biasV &&
  constEqWithin a.projW b.projW

inductive PsLaneOrigin where
  | unknown
  | const
  | texcoord
  | vpos
  deriving Repr, DecidableEq, Inhabited

structure PsAffineLane where
  origin : PsLaneOrigin := .unknown
  tcIndex : Nat := 0
  baseLane : Nat := 0
  scale : PsAffineConstTrace := { kind := .literal, val := { num := 1, den := 1 } }
  bias : PsAffineConstTrace := { kind := .literal, val := { num := 0, den := 1 } }
  deriving Repr, DecidableEq, Inhabited

private def laneUnknown : PsAffineLane := {}
private def laneConst (c : PsAffineConstTrace) : PsAffineLane :=
  if !constIsValid c then laneUnknown
  else { origin := .const, scale := constLit { num := 0, den := 1 }, bias := c }
private def laneTexcoord (tc lane : Nat) : PsAffineLane :=
  { origin := .texcoord, tcIndex := tc, baseLane := lane,
    scale := constLit { num := 1, den := 1 }, bias := constLit { num := 0, den := 1 } }
private def laneVPos (lane : Nat) : PsAffineLane :=
  { origin := .vpos, scale := constLit { num := 1, den := 1 }, bias := constLit { num := 0, den := 1 },
    baseLane := lane }

private def laneNeg (l : PsAffineLane) : PsAffineLane :=
  if l.origin == .unknown then laneUnknown
  else
    let ns := constNeg l.scale
    let nb := constNeg l.bias
    if constIsValid ns && constIsValid nb then { l with scale := ns, bias := nb } else laneUnknown

private def laneAdd (a b : PsAffineLane) : PsAffineLane :=
  match a.origin, b.origin with
  | .unknown, _ => laneUnknown
  | _, .unknown => laneUnknown
  | .const, .const => laneConst (constAdd a.bias b.bias)
  | _, .const =>
    let nb := constAdd a.bias b.bias
    if constIsValid nb then { a with bias := nb } else laneUnknown
  | .const, _ =>
    let nb := constAdd a.bias b.bias
    if constIsValid nb then { b with bias := nb } else laneUnknown
  | _, _ => laneUnknown

private def laneMul (a b : PsAffineLane) : PsAffineLane :=
  match a.origin, b.origin with
  | .unknown, _ => laneUnknown
  | _, .unknown => laneUnknown
  | .const, .const => laneConst (constMul a.bias b.bias)
  | _, .const =>
    if constIsZeroLit b.bias then laneConst (constLit { num := 0, den := 1 })
    else
      let ns := constMul a.scale b.bias
      let nb := constMul a.bias b.bias
      if constIsValid ns && constIsValid nb then { a with scale := ns, bias := nb } else laneUnknown
  | .const, _ =>
    if constIsZeroLit a.bias then laneConst (constLit { num := 0, den := 1 })
    else
      let ns := constMul b.scale a.bias
      let nb := constMul b.bias a.bias
      if constIsValid ns && constIsValid nb then { b with scale := ns, bias := nb } else laneUnknown
  | _, _ => laneUnknown

private def isControlFlowOp (op : Nat) : Bool :=
  op == kD3DSIO_IF || op == kD3DSIO_IFC || op == kD3DSIO_ELSE || op == kD3DSIO_ENDIF ||
  op == kD3DSIO_LOOP || op == kD3DSIO_ENDLOOP || op == kD3DSIO_REP || op == kD3DSIO_ENDREP ||
  op == kD3DSIO_CALL || op == kD3DSIO_CALLNZ || op == kD3DSIO_LABEL || op == kD3DSIO_RET ||
  op == kD3DSIO_BREAK || op == kD3DSIO_BREAKC || op == kD3DSIO_BREAKP

private def getOpAt (xs : List PsOperandTrace) (i : Nat) : Option PsOperandTrace :=
  match xs.drop i with
  | x :: _ => some x
  | [] => none

private def getSwz (op : PsOperandTrace) (lane : Nat) : Nat :=
  match lane &&& 3 with
  | 0 => op.swz0
  | 1 => op.swz1
  | 2 => op.swz2
  | _ => op.swz3

private def setLane (reg : Array PsAffineLane) (c : Nat) (v : PsAffineLane) : Array PsAffineLane :=
  if c < reg.size then reg.set! c v else reg

private def setTempUnknown (temps : Array (Array PsAffineLane)) (idx mask : Nat) :
    Array (Array PsAffineLane) :=
  if idx < temps.size then
    let r0 := temps[idx]!
    let r1 := (List.range 4).foldl (fun r c => if hasBit mask c then setLane r c laneUnknown else r) r0
    temps.set! idx r1
  else temps

private structure PsInterpState where
  samplerIs2D : Array Bool
  psInputTc : Array (Option Nat)
  samplerState : Array Nat  -- 0=unseen, 1=proven, 2=disqualified
  proofs : Array PsSamplerProofTrace
  defVals : Array (Option (List PsRat))
  temps : Array (Array PsAffineLane)

private def readSrcLane (major : Nat) (st : PsInterpState) (inst : PsInstTrace) (opIdx outLane : Nat) :
    PsAffineLane :=
  match getOpAt inst.operands opIdx with
  | none => laneUnknown
  | some op =>
    if op.hasRel || (op.srcMod != 0 && op.srcMod != 1) then laneUnknown
    else
      let lane := getSwz op outLane
      let base :=
        if op.regType == kD3DSPR_TEMP && op.regIdx < 32 then
          ((st.temps[op.regIdx]!)[lane]?) |>.getD laneUnknown
        else if major == 2 && op.regType == kD3DSPR_TEXTURE && op.regIdx < 8 then
          laneTexcoord op.regIdx lane
        else if major >= 3 && op.regType == kD3DSPR_INPUT && op.regIdx < 16 then
          match st.psInputTc[op.regIdx]! with
          | some tc => laneTexcoord tc lane
          | none => laneUnknown
        else if major >= 3 && op.regType == kD3DSPR_MISCTYPE && op.regIdx == 0 && lane < 2 then
          laneVPos lane
        else if (op.regType == kD3DSPR_CONST || op.regType == kD3DSPR_CONST2 ||
                 op.regType == kD3DSPR_CONST3 || op.regType == kD3DSPR_CONST4) &&
                op.regIdx < 224 then
          match st.defVals[op.regIdx]! with
          | some ds =>
            match ds.drop lane with
            | r :: _ => laneConst (constLit r)
            | [] => laneUnknown
          | none =>
            laneConst (constHost op.regIdx lane { num := 1, den := 1 })
        else laneUnknown
      if op.srcMod == 1 then laneNeg base else base

private def stepPsInst (major : Nat) (st : PsInterpState) (inst : PsInstTrace) : PsInterpState :=
  if inst.opcode == kD3DSIO_DCL && inst.operands.length >= 2 then
    match getOpAt inst.operands 1 with
    | none => st
    | some dst =>
      if dst.regType == kD3DSPR_SAMPLER && dst.regIdx < 16 then
        { st with samplerIs2D := st.samplerIs2D.set! dst.regIdx inst.dclSamplerIs2D }
      else if major >= 3 && dst.regType == kD3DSPR_INPUT && dst.regIdx < 16 &&
              inst.dclIsTexcoordInput && inst.dclTexcoordIdx < 8 then
        { st with psInputTc := st.psInputTc.set! dst.regIdx (some inst.dclTexcoordIdx) }
      else st
  else if inst.opcode == kD3DSIO_DEF && inst.defVals.length >= 4 then
    match getOpAt inst.operands 0 with
    | some dst =>
      if dst.regType == kD3DSPR_CONST && dst.regIdx < 224 then
        { st with defVals := st.defVals.set! dst.regIdx (some (inst.defVals.take 4)) }
      else st
    | none => st
  else if isControlFlowOp inst.opcode then
    let cleared := Array.replicate 32 (Array.replicate 4 laneUnknown)
    { st with temps := cleared }
  else
    let st1 :=
      if inst.isTexSample && inst.samplerIndex < 16 then
        let s := inst.samplerIndex
        let isStd := inst.opcode == kD3DSIO_TEX && inst.controls == 0
        let isProj := inst.opcode == kD3DSIO_TEX && inst.controls == kD3DSI_TEXLD_PROJECT
        let isLodGrad := inst.opcode == kD3DSIO_TEXLDL || inst.opcode == kD3DSIO_TEXLDD
        let site : PsSamplerProofTrace :=
          match getOpAt inst.operands 1 with
          | none => {}
          | some src1 =>
            if !(isStd || isProj || isLodGrad) || inst.operands.length < 3 ||
               !st.samplerIs2D[s]! || src1.hasRel || src1.srcMod != 0 then {}
            else
              let laneU := readSrcLane major st inst 1 0
              let laneV := readSrcLane major st inst 1 1
              let (projOk, projW) :=
                if isProj then
                  let laneW := readSrcLane major st inst 1 3
                  if laneW.origin == .const && constIsValid laneW.bias then (true, laneW.bias)
                  else (false, constLit { num := 1, den := 1 })
                else (true, constLit { num := 1, den := 1 })
              if !projOk then {}
              else if laneU.origin == .texcoord && laneV.origin == .texcoord &&
                      laneU.tcIndex == laneV.tcIndex && laneU.tcIndex < 8 &&
                      ((laneU.baseLane == 0 && laneV.baseLane == 1) ||
                       (laneU.baseLane == 2 && laneV.baseLane == 3)) then
                { kind := if laneU.baseLane == 0 then .texcoordXY else .texcoordZW,
                  tcIndex := laneU.tcIndex,
                  requiresProjWOne := isProj,
                  scaleU := laneU.scale,
                  biasU := laneU.bias,
                  scaleV := laneV.scale,
                  biasV := laneV.bias,
                  projW := projW }
              else if laneU.origin == .vpos && laneV.origin == .vpos &&
                      laneU.baseLane == 0 && laneV.baseLane == 1 then
                { kind := .vpos,
                  requiresProjWOne := isProj,
                  scaleU := laneU.scale,
                  biasU := laneU.bias,
                  scaleV := laneV.scale,
                  biasV := laneV.bias,
                  projW := projW }
              else {}
        if site.kind == .disqualified then
          { st with samplerState := st.samplerState.set! s 2, proofs := st.proofs.set! s {} }
        else if st.samplerState[s]! == 0 then
          { st with samplerState := st.samplerState.set! s 1, proofs := st.proofs.set! s site }
        else if st.samplerState[s]! == 1 && !proofEqWithin st.proofs[s]! site then
          { st with samplerState := st.samplerState.set! s 2, proofs := st.proofs.set! s {} }
        else st
      else st
    if inst.writesFirstOp then
      match getOpAt inst.operands 0 with
      | some dst =>
        if dst.regType == kD3DSPR_TEMP && dst.regIdx < 32 then
          let wmask := inst.dstWriteMask &&& 0xf
          let cleanDst := !inst.predicated && !dst.hasRel && inst.dstMod == 0
          if !cleanDst then
            { st1 with temps := setTempUnknown st1.temps dst.regIdx wmask }
          else
            let cur := st1.temps[dst.regIdx]!
            let next := (List.range 4).foldl (fun r c =>
              if !hasBit wmask c then r
              else
                let v :=
                  if inst.opcode == kD3DSIO_MOV && inst.operands.length >= 2 then
                    readSrcLane major st1 inst 1 c
                  else if inst.opcode == kD3DSIO_ADD && inst.operands.length >= 3 then
                    laneAdd (readSrcLane major st1 inst 1 c) (readSrcLane major st1 inst 2 c)
                  else if inst.opcode == kD3DSIO_SUB && inst.operands.length >= 3 then
                    laneAdd (readSrcLane major st1 inst 1 c) (laneNeg (readSrcLane major st1 inst 2 c))
                  else if inst.opcode == kD3DSIO_MUL && inst.operands.length >= 3 then
                    laneMul (readSrcLane major st1 inst 1 c) (readSrcLane major st1 inst 2 c)
                  else if inst.opcode == kD3DSIO_MAD && inst.operands.length >= 4 then
                    laneAdd (laneMul (readSrcLane major st1 inst 1 c) (readSrcLane major st1 inst 2 c))
                            (readSrcLane major st1 inst 3 c)
                  else laneUnknown
                setLane r c v) cur
            { st1 with temps := st1.temps.set! dst.regIdx next }
        else st1
      | none => st1
    else st1

def refAnalyzePsTileCoords (tr : PsCoordTrace) : List PsSamplerProofTrace :=
  if !tr.isPixelShader || tr.major < 2 then
    List.replicate 16 {}
  else
    let init : PsInterpState := {
      samplerIs2D := Array.replicate 16 true
      psInputTc := Array.replicate 16 none
      samplerState := Array.replicate 16 0
      proofs := Array.replicate 16 {}
      defVals := Array.replicate 224 none
      temps := Array.replicate 32 (Array.replicate 4 laneUnknown)
    }
    let final := tr.insts.foldl (stepPsInst tr.major) init
    final.proofs.toList

private def checkPsSampler (s : Nat) (claimed ref : PsSamplerProofTrace) : Except String Unit :=
  if claimed.kind == .disqualified then
    .ok ()
  else if ref.kind == .disqualified then
    .error s!"ps_coord[s{s}]: claimed {repr claimed.kind} but reference disqualified sampler"
  else if !proofEqWithin claimed ref then
    .error s!"ps_coord[s{s}]: proof mismatch against reference affine interpreter"
  else
    .ok ()

private def checkAllPsSamplers : List ((PsSamplerProofTrace × PsSamplerProofTrace) × Nat) → Except String Unit
  | [] => .ok ()
  | ((c, r), s) :: rest =>
    match checkPsSampler s c r with
    | .error e => .error e
    | .ok () => checkAllPsSamplers rest

def validatePsCoordWithReason (tr : PsCoordTrace) : Except String Unit :=
  if tr.claimed.length != 16 then
    .error s!"ps_coord: expected 16 sampler proofs, got {tr.claimed.length}"
  else
    let ref := refAnalyzePsTileCoords tr
    checkAllPsSamplers ((tr.claimed.zip ref).zipIdx)

private theorem checkAllPsSamplers_sound
    (items : List ((PsSamplerProofTrace × PsSamplerProofTrace) × Nat))
    (h : checkAllPsSamplers items = .ok ()) :
    items.all (fun ((c, r), _) => c.kind == .disqualified || (r.kind != .disqualified && proofEqWithin c r)) = true := by
  induction items with
  | nil => rfl
  | cons hd tl ih =>
    rcases hd with ⟨⟨c, r⟩, s⟩
    unfold checkAllPsSamplers at h
    cases hc : checkPsSampler s c r with
    | error e => simp [hc] at h
    | ok u =>
      simp [hc] at h
      have hhd : (c.kind == .disqualified || (r.kind != .disqualified && proofEqWithin c r)) = true := by
        unfold checkPsSampler at hc
        cases hck : c.kind == .disqualified with
        | true => simp
        | false =>
          rw [ite_eq_right (by simp [hck])] at hc
          cases hrk : r.kind == .disqualified with
          | true =>
            rw [ite_eq_left hrk] at hc
            cases hc
          | false =>
            rw [ite_eq_right (by simp [hrk])] at hc
            cases hpe : proofEqWithin c r with
            | false => simp [hpe] at hc
            | true =>
              have hrne : (r.kind != .disqualified) = true := by
                cases h : r.kind <;> simp_all
              simp [hrne]
      simp [hhd, ih h]

/-- Soundness 1: an accepted claim never marks a disqualified sampler as valid. -/
theorem validatePsCoord_never_accepts_disqualified (tr : PsCoordTrace)
    (h : validatePsCoordWithReason tr = .ok ()) :
    ((tr.claimed.zip (refAnalyzePsTileCoords tr)).zipIdx).all
      (fun ((c, r), _) => c.kind == .disqualified || (r.kind != .disqualified && proofEqWithin c r)) = true := by
  unfold validatePsCoordWithReason at h
  split at h
  · contradiction
  · exact checkAllPsSamplers_sound _ h

/-- Soundness 2: a disqualified claim is always fail-closed safe for every sampler. -/
theorem validatePsCoord_disqualified_claim_always_safe (s : Nat) (ref : PsSamplerProofTrace) :
    checkPsSampler s { kind := .disqualified } ref = .ok () := by
  rfl

end Dxmt9TbdrValidator
