import Dxmt9Semantics.ApiConstants
import Dxmt9Semantics.D3dbcSemantics

/-!
# Certified D3DBC Front-End — Independent Raw `u32[]` Decoder (`F-SHADER-5.2`)

Pure core-only Lean 4 re-decoder mirroring `decodeD3DBytecode` in
`src/dxmt9/shader/dxmt9_shader_decoder.cpp` using `Dxmt9Semantics.D3dbc` SSOT
bitfield and framing functions. All loops use structural fuel recursion.
-/

namespace Dxmt9D3dbcValidator

open Dxmt9Semantics.ApiConstants
open Dxmt9Semantics.D3dbc

abbrev kD3DSIO_CALL : Nat := Dxmt9Semantics.ApiConstants.kD3DSIO_CALL
abbrev kD3DSIO_CALLNZ : Nat := Dxmt9Semantics.ApiConstants.kD3DSIO_CALLNZ
abbrev kD3DSIO_LOOP : Nat := Dxmt9Semantics.ApiConstants.kD3DSIO_LOOP
abbrev kD3DSIO_RET : Nat := Dxmt9Semantics.ApiConstants.kD3DSIO_RET
abbrev kD3DSIO_ENDLOOP : Nat := Dxmt9Semantics.ApiConstants.kD3DSIO_ENDLOOP
abbrev kD3DSIO_LABEL : Nat := Dxmt9Semantics.ApiConstants.kD3DSIO_LABEL
abbrev kD3DSIO_DCL : Nat := Dxmt9Semantics.ApiConstants.kD3DSIO_DCL
abbrev kD3DSIO_REP : Nat := Dxmt9Semantics.ApiConstants.kD3DSIO_REP
abbrev kD3DSIO_ENDREP : Nat := Dxmt9Semantics.ApiConstants.kD3DSIO_ENDREP
abbrev kD3DSIO_IF : Nat := Dxmt9Semantics.ApiConstants.kD3DSIO_IF
abbrev kD3DSIO_IFC : Nat := Dxmt9Semantics.ApiConstants.kD3DSIO_IFC
abbrev kD3DSIO_ELSE : Nat := Dxmt9Semantics.ApiConstants.kD3DSIO_ELSE
abbrev kD3DSIO_ENDIF : Nat := Dxmt9Semantics.ApiConstants.kD3DSIO_ENDIF
abbrev kD3DSIO_SETP : Nat := Dxmt9Semantics.ApiConstants.kD3DSIO_SETP
abbrev kD3DSIO_BREAKP : Nat := Dxmt9Semantics.ApiConstants.kD3DSIO_BREAKP
abbrev kD3DSIO_PHASE : Nat := Dxmt9Semantics.ApiConstants.kD3DSIO_PHASE
abbrev kD3DSIO_COMMENT : Nat := Dxmt9Semantics.ApiConstants.kD3DSIO_COMMENT
abbrev kD3DSIO_END : Nat := Dxmt9Semantics.ApiConstants.kD3DSIO_END

abbrev kInternalCallBegin : Nat := Dxmt9Semantics.ApiConstants.kDXMT9_INTERNAL_CALL_BEGIN
abbrev kInternalCallEnd : Nat := Dxmt9Semantics.ApiConstants.kDXMT9_INTERNAL_CALL_END
abbrev kInternalCallRet : Nat := Dxmt9Semantics.ApiConstants.kDXMT9_INTERNAL_CALL_RET

def kImplicitVs11AddrXToken : UInt32 := 0xB0000000

structure D3dbcInst where
  opcode : Nat
  controls : Nat
  predicated : Bool
  coissue : Bool
  predicateToken : UInt32
  operands : Array UInt32
  relAddrTokens : Array UInt32
  deriving DecidableEq, Repr, BEq, Inhabited

structure DecodedD3dbc where
  isVs : Bool
  major : Nat
  minor : Nat
  usesTexture : Bool
  samplerTexTypes : Array Nat
  insts : Array D3dbcInst
  deriving DecidableEq, Repr, BEq, Inhabited

private structure OpAcc where
  offset : Nat
  predTok : UInt32
  operands : Array UInt32
  relAddrs : Array UInt32

private def consumeOneOperand (words : Array UInt32) (isVs hasExplicitRelAddr allowPred : Bool)
    (opcode : Nat) (limit : Nat) (opTok : UInt32) (acc : OpAcc) : Except String OpAcc :=
  let logicalIdx := acc.operands.size
  let rKind := d3dbcDecodeRegisterKindOrd (d3dbcDecodeRegisterType opTok.toNat) isVs
  if allowPred && acc.predTok == 0 && opcode != kD3DSIO_SETP && opcode != kD3DSIO_BREAKP &&
     rKind == kRegKindPredicate then
    .ok { acc with predTok := opTok }
  else
    let operands' := acc.operands.push opTok
    if !d3dbcOperandIsRegister opcode logicalIdx then
      .ok { acc with operands := operands', relAddrs := acc.relAddrs.push 0 }
    else if rKind == kRegKindTempFloat16Ord then
      .error "TempFloat16Unsupported"
    else if rKind == kRegKindLabelOrd then
      .error "LabelUnsupported"
    else if d3dbcHasRelAddrBit opTok.toNat then
      if hasExplicitRelAddr then
        if acc.offset >= limit then
          .error "Truncated"
        else
          match words[acc.offset]? with
          | none => .error "Truncated"
          | some relTok =>
            .ok { acc with offset := acc.offset + 1, operands := operands',
                           relAddrs := acc.relAddrs.push relTok }
      else
        .ok { acc with operands := operands',
                       relAddrs := acc.relAddrs.push kImplicitVs11AddrXToken }
    else
      .ok { acc with operands := operands', relAddrs := acc.relAddrs.push 0 }

private def decodeSm2Ops (words : Array UInt32) (isVs hasExplicitRelAddr predicated : Bool)
    (opcode : Nat) (extendForSyntheticRelAddr : Bool) :
    Nat → Nat → OpAcc → Except String OpAcc
  | 0, _, _ => .error "OperandBudgetExceeded"
  | fuel + 1, instEnd, acc =>
    if acc.offset >= instEnd then
      .ok acc
    else
      match words[acc.offset]? with
      | none => .error "Truncated"
      | some opTok =>
        let off1 := acc.offset + 1
        let canExtend :=
          extendForSyntheticRelAddr &&
          match words[off1]? with
          | some nw => (nw &&& 0x80000000) != 0
          | none => false
        let limit := if canExtend then off1 + 1 else instEnd
        match consumeOneOperand words isVs hasExplicitRelAddr predicated opcode limit opTok
                { acc with offset := off1 } with
        | .error e => .error e
        | .ok acc' =>
          let instEnd' :=
            if extendForSyntheticRelAddr && (acc'.offset - acc.offset) > 1 then
              instEnd + (acc'.offset - acc.offset - 1)
            else instEnd
          if instEnd' > words.size then
            .error "Truncated"
          else
            decodeSm2Ops words isVs hasExplicitRelAddr predicated opcode
              extendForSyntheticRelAddr fuel instEnd' acc'

private def decodeSm1Ops (words : Array UInt32) (isVs hasExplicitRelAddr hasExplicitPred : Bool)
    (opcode : Nat) : Nat → OpAcc → Except String OpAcc
  | 0, acc => .ok acc
  | k + 1, acc =>
    match words[acc.offset]? with
    | none => .error "Truncated"
    | some opTok =>
      match consumeOneOperand words isVs hasExplicitRelAddr hasExplicitPred opcode words.size opTok
              { acc with offset := acc.offset + 1 } with
      | .error e => .error e
      | .ok acc' => decodeSm1Ops words isVs hasExplicitRelAddr hasExplicitPred opcode k acc'

private def decodeStream (words : Array UInt32) (isVs : Bool) (major minor : Nat) :
    Nat → Nat → Bool → Array Nat → Array D3dbcInst → Except String DecodedD3dbc
  | 0, _, usesTex, sampTT, insts =>
    .ok { isVs := isVs, major := major, minor := minor,
          usesTexture := usesTex, samplerTexTypes := sampTT, insts := insts }
  | fuel + 1, off, usesTex, sampTT, insts =>
    if off >= words.size then
      .ok { isVs := isVs, major := major, minor := minor,
            usesTexture := usesTex, samplerTexTypes := sampTT, insts := insts }
    else
      match words[off]? with
      | none =>
        .ok { isVs := isVs, major := major, minor := minor,
              usesTexture := usesTex, samplerTexTypes := sampTT, insts := insts }
      | some tokW =>
        let tok := tokW.toNat
        let off1 := off + 1
        let opcode := tok &&& 0xffff
        if opcode == kD3DSIO_END then
          .ok { isVs := isVs, major := major, minor := minor,
                usesTexture := usesTex, samplerTexTypes := sampTT, insts := insts }
        else if opcode == kD3DSIO_COMMENT then
          let commentWords := (tok >>> 16) &&& 0x7fff
          if off1 + commentWords > words.size then
            .error "Truncated"
          else
            decodeStream words isVs major minor fuel (off1 + commentWords) usesTex sampTT insts
        else if opcode == kD3DSIO_PHASE then
          decodeStream words isVs major minor fuel off1 usesTex sampTT insts
        else
          let encodedInstLen := (tok >>> 24) &&& 0xf
          let predicated := ((tok >>> 28) &&& 0x1) != 0
          let coissue := (tok &&& 0x40000000) != 0
          let controls := (tok >>> 16) &&& 0xff
          let hasExplicitRelAddr := d3dbcHasExplicitRelAddrToken major
          let initAcc : OpAcc := { offset := off1, predTok := 0, operands := #[], relAddrs := #[] }
          let opsRes : Except String OpAcc :=
            if d3dbcUsesSm2WordBudget major encodedInstLen then
              if off1 + encodedInstLen > words.size then
                .error "Truncated"
              else
                let extend := match d3dbcFixedOperandCount opcode with
                  | some n => encodedInstLen == n
                  | none => false
                decodeSm2Ops words isVs hasExplicitRelAddr predicated opcode extend
                  (words.size + 1) (off1 + encodedInstLen) initAcc
            else
              let baseOpt := d3dbcResolveLogicalOperandCount opcode isVs major minor encodedInstLen
              let resOpt :=
                d3dbcResolveLogicalOperandCountEx opcode isVs major minor encodedInstLen predicated
              match resOpt with
              | none => .error "InvalidOpcode"
              | some opCount =>
                let hasExplicitPred :=
                  predicated &&
                  match baseOpt with
                  | some b => opCount == b + 1
                  | none => false
                decodeSm1Ops words isVs hasExplicitRelAddr hasExplicitPred opcode opCount initAcc
          match opsRes with
          | .error e => .error e
          | .ok acc =>
            let usesTex' := usesTex || d3dbcIsTextureSampleOpcode opcode ||
                            d3dbcIsLegacyTextureSampleOpcode opcode
            let dclRes : Except String (Array Nat) :=
              if opcode == kD3DSIO_DCL && acc.operands.size >= 2 then
                let op0 := (acc.operands.getD 0 0).toNat
                let op1 := (acc.operands.getD 1 0).toNat
                let rKind := d3dbcDecodeRegisterKindOrd (d3dbcDecodeRegisterType op1) isVs
                if rKind == kRegKindTempFloat16Ord then .error "TempFloat16Unsupported"
                else if rKind == kRegKindLabelOrd then .error "LabelUnsupported"
                else if rKind == kRegKindSampler then
                  let idx := d3dbcDecodeRegisterIndex op1
                  let tt := d3dbcDecodeDclTextureTypeOrd op0
                  .ok (if idx < sampTT.size then sampTT.setIfInBounds idx tt else sampTT)
                else if isVs && rKind == kRegKindInput then
                  if (op0 &&& 0xf) > kD3DDECLUSAGE_SAMPLE then .error "DeclUsageUnsupported"
                  else .ok sampTT
                else .ok sampTT
              else .ok sampTT
            match dclRes with
            | .error e => .error e
            | .ok sampTT' =>
              let inst : D3dbcInst := {
                opcode := opcode,
                controls := controls,
                predicated := predicated,
                coissue := coissue,
                predicateToken := acc.predTok,
                operands := acc.operands,
                relAddrTokens := acc.relAddrs
              }
              decodeStream words isVs major minor fuel acc.offset usesTex' sampTT' (insts.push inst)

/-- Independent total raw `u32[]` D3DBC decoder mirroring `decodeD3DBytecode`. -/
def decodeD3dbcWords (words : Array UInt32) : Except String DecodedD3dbc :=
  match words[0]? with
  | none => .error "Truncated"
  | some verW =>
    let ver := verW.toNat
    let shaderType := ver >>> 16
    let isVsRes : Except String Bool :=
      if shaderType == 0xfffe then .ok true
      else if shaderType == 0xffff then .ok false
      else .error "UnsupportedVersion"
    match isVsRes with
    | .error e => .error e
    | .ok isVs =>
      let major := (ver >>> 8) &&& 0xff
      let minor := ver &&& 0xff
      if !d3dbcDecodeVersionSupported isVs major minor then
        .error "UnsupportedVersion"
      else
        decodeStream words isVs major minor (words.size + 1) 1 false (Array.replicate 16 0) #[]

theorem decodeD3dbcWords_deterministic (words : Array UInt32) (a b : DecodedD3dbc)
    (ha : decodeD3dbcWords words = .ok a) (hb : decodeD3dbcWords words = .ok b) : a = b := by
  rw [ha] at hb
  exact Except.ok.inj hb

theorem decodeD3dbcWords_empty_err :
    decodeD3dbcWords #[] = .error "Truncated" := by
  rfl

theorem decodeD3dbcWords_invalid_version_err :
    decodeD3dbcWords #[0xfffe0100, 0x0000ffff] = .error "UnsupportedVersion" ∧
    decodeD3dbcWords #[0xfffe0400, 0x0000ffff] = .error "UnsupportedVersion" ∧
    decodeD3dbcWords #[0x12340200, 0x0000ffff] = .error "UnsupportedVersion" :=
  ⟨rfl, rfl, rfl⟩

theorem decodeD3dbcWords_end_stops_before_trailing :
    decodeD3dbcWords #[0xfffe0200, 0x0000ffff, 0x00000001] =
      decodeD3dbcWords #[0xfffe0200, 0x0000ffff] :=
  rfl

theorem decodeD3dbcWords_comment_skip_preserves_rest :
    decodeD3dbcWords #[0xffff0200, 0x0002fffe, 0xdeadbeef, 0xcafebabe, 0x0000ffff] =
      decodeD3dbcWords #[0xffff0200, 0x0000ffff] :=
  rfl

theorem decodeD3dbcWords_rejects_tempfloat16 :
    -- ps_3_0: mov r0, tempfloat16_0 (type 16 = 0<<28 | 2<<11 = 0x80001000)
    decodeD3dbcWords #[0xffff0300, 0x02000001, 0x800f0000, 0x80e41000, 0x0000ffff] =
      .error "TempFloat16Unsupported" :=
  rfl

theorem decodeD3dbcWords_rejects_label_reg :
    -- ps_3_0: mov r0, label_0 (type 18 = 2<<28 | 2<<11 = 0xa0001000)
    decodeD3dbcWords #[0xffff0300, 0x02000001, 0x800f0000, 0xa0e41000, 0x0000ffff] =
      .error "LabelUnsupported" :=
  rfl

theorem decodeD3dbcWords_vs11_implicit_reladdr_no_extra_word :
    -- vs_1_1: mov oPos, c0[a0.x] (bit 13 set on src token, NO extra stream word)
    (match decodeD3dbcWords #[0xfffe0101, 0x00000001, 0xc00f0000, 0xa0e42000, 0x0000ffff] with
     | .ok dec => dec.insts.size == 1 && (dec.insts.getD 0 default).relAddrTokens == #[0, 0xB0000000]
     | .error _ => false) = true :=
  rfl

end Dxmt9D3dbcValidator
