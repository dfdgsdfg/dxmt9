import Dxmt9D3dbcValidator

/-!
# Pinned Headline Theorem Signatures for `Dxmt9D3dbcValidator` (`R-VERIF-17.4`)
-/

open Dxmt9AirValidator
open Dxmt9D3dbcValidator

-- ── Bytecode Decode & Subroutine Inlining ───────────────────────────────────

example : ∀ (words : Array UInt32) (a b : DecodedD3dbc),
    decodeD3dbcWords words = .ok a →
    decodeD3dbcWords words = .ok b →
    a = b :=
  Dxmt9D3dbcValidator.decodeD3dbcWords_deterministic

example : ∀ (prog : DecodedD3dbc),
    prog.insts.toList.any (fun inst => inst.opcode == kD3DSIO_LABEL) = false →
    inlineD3dbcSubroutines prog = .ok prog :=
  Dxmt9D3dbcValidator.inlineD3dbcSubroutines_no_labels_id

example : ∀ (prog : DecodedD3dbc) (a b : DecodedD3dbc),
    inlineD3dbcSubroutines prog = .ok a →
    inlineD3dbcSubroutines prog = .ok b →
    a = b :=
  Dxmt9D3dbcValidator.inlineD3dbcSubroutines_deterministic

-- ── D3DBC Operational Semantics ─────────────────────────────────────────────

example : ∀ (O : ExtOracle) (strictFloat : Bool) (prog : DecodedD3dbc)
    (st : D3dbcState) (pc f1 f2 : Nat) (obs : FinalObs),
    f1 ≤ f2 →
    evalD3dbc O strictFloat prog st pc f1 = .done obs →
    evalD3dbc O strictFloat prog st pc f2 = .done obs :=
  Dxmt9D3dbcValidator.evalD3dbc_fuel_mono

example : ∀ (O : ExtOracle) (strictFloat : Bool) (prog : DecodedD3dbc)
    (st : D3dbcState) (pc fuel : Nat) (o1 o2 : FinalObs),
    evalD3dbc O strictFloat prog st pc fuel = .done o1 →
    evalD3dbc O strictFloat prog st pc fuel = .done o2 →
    o1 = o2 :=
  Dxmt9D3dbcValidator.evalD3dbc_deterministic

example : ∀ (O : ExtOracle) (a b : F32Bits),
    (O.fcmp .oeq a bitsZeroF32 = true ∨ O.fcmp .oeq b bitsZeroF32 = true) →
    d3dStrictMulLane O a b = bitsZeroF32 :=
  Dxmt9D3dbcValidator.evalD3dbcStrictMul_zero_absorbs

-- ── Symbolic Normalization Equivalence ──────────────────────────────────────

example : ∀ (O : ExtOracle) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (s : SymS),
    evalSymS O mm env irE scAt (normLowerSymS s) = evalSymS O mm env irE scAt s :=
  Dxmt9D3dbcValidator.evalSymS_normLowerSymS

example : ∀ (O : ExtOracle) (mm : MathMode)
    (env : RuntimeEnv) (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal)
    (a b : SymS) (xa xb : F32Bits),
    evalSymS O mm env irE scAt a = .vF32 xa →
    evalSymS O mm env irE scAt b = .vF32 xb →
    evalSymS O mm env irE scAt
      (.tri .select
        (.bin .bOr (.bin (.fcmp .oeq) a (.leaf (.f32 bitsZeroF32)))
                   (.bin (.fcmp .oeq) b (.leaf (.f32 bitsZeroF32))))
        (.leaf (.f32 bitsZeroF32))
        (.bin (.fbin .mul false) a b)) =
      .vF32 (d3dStrictMulLane O xa xb) :=
  Dxmt9D3dbcValidator.evalSymS_strictMul_eq_select

-- ── End-to-End D3DBC-to-IR Lowering Validator Soundness ─────────────────────

example : ∀ (tr : LowerTrace),
    validateD3dbcToIr tr = true ↔ validateD3dbcToIrWithReason tr = .ok () :=
  Dxmt9D3dbcValidator.validateD3dbcToIr_ok_iff

example : ∀ (tr : LowerTrace),
    validateD3dbcToIr tr = true →
    ∃ dec, decodeD3dbcWords tr.rawWords = .ok dec ∧
           inlineD3dbcSubroutines dec = .ok tr.cppDecoded :=
  Dxmt9D3dbcValidator.validateD3dbcToIr_decode_exact

example : ∀ (tr : LowerTrace),
    validateD3dbcToIr tr = true →
    validateLowerDecls tr.cppDecoded tr.decls tr.ir = .ok () :=
  Dxmt9D3dbcValidator.validateD3dbcToIr_decls_sound

example : ∀ (O : ExtOracle) (env : RuntimeEnv)
    (irE : Nat → VecVal) (scAt : Nat → Nat → Nat → VecVal) (exp act : SymS),
    lowerSymEquiv exp act = true →
    evalSymS O .strict env irE scAt exp = evalSymS O .strict env irE scAt act :=
  Dxmt9D3dbcValidator.validateD3dbcToIr_step_lane_sound

example : ∀ (tr : LowerTrace),
    validateD3dbcToIr tr = true →
    (∃ dec, decodeD3dbcWords tr.rawWords = .ok dec ∧
            inlineD3dbcSubroutines dec = .ok tr.cppDecoded) ∧
    validateLowerDecls tr.cppDecoded tr.decls tr.ir = .ok () ∧
    validateD3dbcToIrWithReason tr = .ok () :=
  Dxmt9D3dbcValidator.validateD3dbcToIr_checks_hold

example : ∀ (O : ExtOracle) (mm : MathMode)
    (ir : IrModule) (env : RuntimeEnv) (fuel : Nat) (o1 o2 : FinalObs),
    evalIr O mm ir env fuel = .done o1 →
    evalIr O mm ir env fuel = .done o2 →
    o1 = o2 :=
  Dxmt9D3dbcValidator.validateD3dbcToIr_ir_deterministic

example : ∀ (O : ExtOracle) (strictFloat : Bool)
    (prog : DecodedD3dbc) (st : D3dbcState) (pc fuel : Nat) (o1 o2 : FinalObs),
    evalD3dbc O strictFloat prog st pc fuel = .done o1 →
    evalD3dbc O strictFloat prog st pc fuel = .done o2 →
    o1 = o2 :=
  Dxmt9D3dbcValidator.validateD3dbcToIr_d3dbc_deterministic

-- ── Required Negative Control ───────────────────────────────────────────────

example :
    let raw := #[0xffff0300, 0x03000001, 0x800f0000, 0x80e40000, 0x0000ffff]
    let dec : DecodedD3dbc := {
      isVs := false, major := 3, minor := 0, usesTexture := false,
      samplerTexTypes := Array.replicate 16 0,
      insts := #[{ opcode := 1, controls := 0, predicated := false, coissue := false,
                   predicateToken := 0, operands := #[0x800f0000, 0x80e40000],
                   relAddrTokens := #[0, 0] }]
    }
    let ir : IrModule := {
      isVs := false, major := 3, minor := 0,
      inputs := #[], outputs := #[], samplers := #[],
      scratchCounts := #[], defFloats := [],
      blocks := #[{ id := 0, insts := [], term := .ret }], insts := #[],
      extraVsPosField := none, extraFsColorField := none,
      outFieldCount := 0, maxConstIdx := 255, hasRuntimeConstWrites := false,
      useDirectBanks := false, useCompactInt := false, isRawBufferPull := false,
      vertexDefaultStride := 0, vertexStreamStrides := #[]
    }
    let tr : LowerTrace := {
      strictFloat := false, rawWords := raw, cppDecoded := dec,
      decls := { defInts := [], defBools := [], scratchKinds := [],
                 inputMeta := [], outputMeta := [], samplerMeta := [] },
      ir := ir,
      body := [.block 0 [], .retNode 1 0 false 0]
    }
    validateD3dbcToIr tr = false :=
  Dxmt9D3dbcValidator.nc_f25_uncovered_d3dbc_inst_rejected
