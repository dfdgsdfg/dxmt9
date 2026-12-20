import Dxmt9Semantics.Rat

/-!
# Phase B.4: D3DBC Source Modifiers, `ps_1_x` Result Shift & Special Opcode Soundness (`R-VERIF-26`)

Exact rational and algebraic proofs over:
- All 14 `D3DSPSM_*` source modifiers (`0..13`)
- All 16 `ps_1_x` 4-bit signed `resultShift` codes (`Fin 16`)
- `kD3DSIO_TEXKILL` SM 1.x (`.xyz`-only) vs SM 2.0+ (writemask) component selection
- `kD3DSIO_LIT` specular gating (`src.x > 0 ∧ src.y > 0`, preventing `pow(0, ≤0)` NaN/Inf)
-/

namespace Dxmt9Semantics.D3dbc

open RatQ

-- ============================================================================
-- 14 D3DBC Source Modifiers (`D3DSPSM_* 0..13`, `R-VERIF-26.1`)
-- ============================================================================

inductive D3dSrcMod where
  | none     -- 0
  | neg      -- 1
  | bias     -- 2
  | biasNeg  -- 3
  | sign     -- 4
  | signNeg  -- 5
  | comp     -- 6
  | x2       -- 7
  | x2Neg    -- 8
  | dz       -- 9
  | dw       -- 10
  | abs      -- 11
  | absNeg   -- 12
  | not      -- 13
  deriving DecidableEq, Repr

def d3dSrcModOfNat? : Nat → Option D3dSrcMod
  | 0  => some .none
  | 1  => some .neg
  | 2  => some .bias
  | 3  => some .biasNeg
  | 4  => some .sign
  | 5  => some .signNeg
  | 6  => some .comp
  | 7  => some .x2
  | 8  => some .x2Neg
  | 9  => some .dz
  | 10 => some .dw
  | 11 => some .abs
  | 12 => some .absNeg
  | 13 => some .not
  | _  => none

def ratHalf : RatQ := ⟨1, 2, by decide⟩
def ratTwo : RatQ := RatQ.ofInt 2

def ratAbs (x : RatQ) : RatQ :=
  if x.num < 0 then RatQ.neg x else x

/-- Scalar semantics of the 12 lane-wise `D3DSPSM_*` modifiers (all except
    projective `.dz` / `.dw` which divide by lane 2 / lane 3). -/
def evalLaneSrcMod (m : D3dSrcMod) (x : RatQ) : RatQ :=
  match m with
  | .none    => x
  | .neg     => RatQ.neg x
  | .bias    => RatQ.sub x ratHalf
  | .biasNeg => RatQ.neg (RatQ.sub x ratHalf)
  | .sign    => RatQ.sub (RatQ.mul x ratTwo) RatQ.one
  | .signNeg => RatQ.neg (RatQ.sub (RatQ.mul x ratTwo) RatQ.one)
  | .comp    => RatQ.sub RatQ.one x
  | .x2      => RatQ.mul x ratTwo
  | .x2Neg   => RatQ.neg (RatQ.mul x ratTwo)
  | .dz      => x
  | .dw      => x
  | .abs     => ratAbs x
  | .absNeg  => RatQ.neg (ratAbs x)
  | .not     => if x.num != 0 then RatQ.zero else RatQ.one

private theorem rat_eqv_of_cross (a b : RatQ) (h : a.num * (b.den : Int) = b.num * (a.den : Int)) :
    a ≈ b := h

/-- **R-VERIF-26.1 (1)**: Exact algebraic laws connecting D3D9 source modifiers:
    - `SIGN(x) = 2 * BIAS(x)` (`2x - 1 = 2(x - 1/2)`)
    - `COMP(COMP(x)) = x`
    - `NEG(NEG(x)) = x`
    - Paired `*Neg` modifiers equal exact negation of their base modifier. -/
theorem src_mod_algebraic_laws (x : RatQ) :
    evalLaneSrcMod .sign x ≈ RatQ.mul ratTwo (evalLaneSrcMod .bias x) ∧
    evalLaneSrcMod .comp (evalLaneSrcMod .comp x) ≈ x ∧
    evalLaneSrcMod .neg (evalLaneSrcMod .neg x) ≈ x ∧
    evalLaneSrcMod .biasNeg x = RatQ.neg (evalLaneSrcMod .bias x) ∧
    evalLaneSrcMod .signNeg x = RatQ.neg (evalLaneSrcMod .sign x) ∧
    evalLaneSrcMod .x2Neg x = RatQ.neg (evalLaneSrcMod .x2 x) ∧
    evalLaneSrcMod .absNeg x = RatQ.neg (evalLaneSrcMod .abs x) := by
  refine ⟨?_, ?_, ?_, rfl, rfl, rfl, rfl⟩
  · apply rat_eqv_of_cross
    simp only [evalLaneSrcMod, RatQ.sub, RatQ.mul, RatQ.add, RatQ.neg,
      RatQ.one, RatQ.ofInt, ratTwo, ratHalf, Int.natCast_mul]
    grind
  · apply rat_eqv_of_cross
    simp only [evalLaneSrcMod, RatQ.sub, RatQ.add, RatQ.neg, RatQ.one, RatQ.ofInt,
      Int.natCast_mul]
    grind
  · apply rat_eqv_of_cross
    simp only [evalLaneSrcMod, RatQ.neg]
    grind

/-- **R-VERIF-26.1 (2)**: `ABS` is always non-negative, `ABSNEG` is always
    non-positive, and `NOT` is an involution on `{0, 1}`. -/
theorem src_mod_abs_and_not_laws (x : RatQ) :
    RatQ.le RatQ.zero (evalLaneSrcMod .abs x) ∧
    RatQ.le (evalLaneSrcMod .absNeg x) RatQ.zero ∧
    evalLaneSrcMod .not (evalLaneSrcMod .not RatQ.zero) = RatQ.zero ∧
    evalLaneSrcMod .not (evalLaneSrcMod .not RatQ.one) = RatQ.one := by
  refine ⟨?_, ?_, rfl, rfl⟩
  · dsimp only [evalLaneSrcMod, ratAbs, RatQ.le, RatQ.zero, RatQ.ofInt]
    split
    · simp only [RatQ.neg]; omega
    · omega
  · dsimp only [evalLaneSrcMod, ratAbs, RatQ.le, RatQ.zero, RatQ.ofInt]
    split
    · simp only [RatQ.neg]; omega
    · simp only [RatQ.neg]; omega

-- ============================================================================
-- `ps_1_x` 4-Bit Result Shift Scale Table (`Fin 16`, `R-VERIF-26.2`)
-- ============================================================================

/-- Exact rational scale factor for `ps_1_x` `(dstToken >> 24) & 0xf` shift code:
    `1 -> 2`, `2 -> 4`, `3 -> 8`, `13 -> 1/8`, `14 -> 1/4`, `15 -> 1/2`, else `1`. -/
def ps1ResultShiftScale (code : Nat) : RatQ :=
  match code with
  | 1  => RatQ.ofInt 2
  | 2  => RatQ.ofInt 4
  | 3  => RatQ.ofInt 8
  | 13 => ⟨1, 8, by decide⟩
  | 14 => ⟨1, 4, by decide⟩
  | 15 => ⟨1, 2, by decide⟩
  | _  => RatQ.one

/-- **R-VERIF-26.2**: Every `ps_1_x` shift scale is strictly positive and
    `x2`/`d2`, `x4`/`d4`, `x8`/`d8` are exact multiplicative inverses. -/
theorem ps1_result_shift_positive_and_inverse :
    (∀ c : Fin 16, (ps1ResultShiftScale c.val).num > 0) ∧
    RatQ.mul (ps1ResultShiftScale 1) (ps1ResultShiftScale 15) ≈ RatQ.one ∧
    RatQ.mul (ps1ResultShiftScale 2) (ps1ResultShiftScale 14) ≈ RatQ.one ∧
    RatQ.mul (ps1ResultShiftScale 3) (ps1ResultShiftScale 13) ≈ RatQ.one := by
  refine ⟨by decide, rfl, rfl, rfl⟩

-- ============================================================================
-- `TEXKILL` Version-Aware Component Mask (`R-VERIF-26.3`)
-- ============================================================================

/-- Effective component mask tested by `kD3DSIO_TEXKILL`:
    - SM 1.x (`major < 2`): strictly `.xyz` (`mask &&& 0x7`), NEVER `.w`.
    - SM 2.0+ (`major ≥ 2`): respects the 4-bit write mask (`mask &&& 0xf`). -/
def effectiveTexkillMask (major rawWriteMask : Nat) : Nat :=
  rawWriteMask &&& (if major < 2 then 0x7 else 0xf)

theorem texkill_sm1_ignores_w_and_sm2_preserves_mask (m : Fin 16) :
    ((effectiveTexkillMask 1 m.val &&& 0x8) == 0) ∧
    effectiveTexkillMask 2 m.val = m.val ∧
    effectiveTexkillMask 3 m.val = m.val := by
  revert m; decide

-- ============================================================================
-- `LIT` Specular Gating Soundness (`R-VERIF-26.4`)
-- ============================================================================

/-- Independent D3D9 `lit - vs` specular-active predicate:
    `dst.z = pow(src.y, clamp(src.w, -128, 128))` iff BOTH `src.x > 0` AND
    `src.y > 0`, otherwise `0.0`. Requiring `src.y > 0` guarantees `pow`'s base
    is strictly positive, eliminating `pow(0, ≤0)` NaN/Inf artifacts. -/
def semD3d9LitSpecularActive (sx sy : RatQ) : Bool :=
  RatQ.lt RatQ.zero sx && RatQ.lt RatQ.zero sy

theorem lit_specular_guarantees_positive_pow_base (sx sy : RatQ)
    (h : semD3d9LitSpecularActive sx sy = true) :
    RatQ.lt RatQ.zero sx ∧ RatQ.lt RatQ.zero sy := by
  unfold semD3d9LitSpecularActive at h
  simp only [Bool.and_eq_true, decide_eq_true_eq] at h
  exact h

/-- Negative control refuting the pre-fix `dxmt9_shader_ssa_lower.cpp:1332` `LIT`
    check (`sx > 0` alone): at `sx = 1, sy = 0`, `sx > 0` activates `pow(0, sw)`
    (NaN/Inf for `sw ≤ 0`), whereas D3D9 `semD3d9LitSpecularActive` is `false`. -/
theorem buggy_lit_only_sx_activates_zero_base :
    let sx := RatQ.one
    let sy := RatQ.zero
    (RatQ.lt RatQ.zero sx) ∧ semD3d9LitSpecularActive sx sy = false := by
  decide

-- ============================================================================
-- Single-Source D3DBC Instruction Framing & Relative Addressing (`R-VERIF-26.5`)
-- ============================================================================

/-- Fixed logical operand count for D3DBC opcodes whose arity is independent of
    SM version. Version-dependent opcodes (`LOOP=27`, `SINCOS=37`, `REP=38`,
    `TEXCOORD=64`, `TEX=66`, `TEXBEM..TEXM3x3`, `TEXDEPTH=87`, `BEM=89`) return
    `none` and are resolved by `d3dbcLegacyPixelOperandCount` /
    `d3dbcResolveLogicalOperandCount` / `d3dbcResolveStreamSkipWords`. -/
def d3dbcFixedOperandCount (opcode : Nat) : Option Nat :=
  match opcode with
  | 0 | 28 | 29 | 39 | 42 | 43 | 44 | 0xfffd | 0xfffe | 0xffff => some 0
  | 25 | 30 | 40 | 65 => some 1
  | 1 | 6 | 7 | 14 | 15 | 16 | 19 | 26 | 31 | 34 | 35 | 36 | 41 | 45 | 46 | 47
  | 78 | 79 | 91 | 92 | 94 | 96 => some 2
  | 2 | 3 | 5 | 8 | 9 | 10 | 11 | 12 | 13 | 17 | 20 | 21 | 22 | 23 | 24
  | 32 | 33 | 95 => some 3
  | 4 | 18 | 80 | 88 | 90 => some 4
  | 48 | 81 | 93 => some 5
  | _ => none

/-- SM 1.x pixel-shader legacy texture instruction operand counts (`!isVertex && major == 1`).
    `TEX (66)` and `TEXCOORD (64)` take 1 operand in `ps_1_1..1_3` and 2 in `ps_1_4`. -/
def d3dbcLegacyPixelOperandCount (opcode : Nat) (isVertex : Bool) (major minor : Nat) : Option Nat :=
  if isVertex || major != 1 then
    none
  else
    match opcode with
    | 64 | 66 => some (if minor >= 4 then 2 else 1)
    | 87 => some 1
    | 67 | 68 | 69 | 70 | 71 | 72 | 73 | 74 | 75 | 77 | 82 | 83 | 84 | 85 | 86 => some 2
    | 76 | 89 => some 3
    | _ => none

/-- Whether a relative-addressed operand token (`bit 13 = 1`) is followed by an
    explicit relative-address DWORD in the D3DBC stream:
    - `vs_1_1` (`major < 2`): `false` (implicit `a0.x`, 0 extra stream DWORDs).
    - SM 2.0+ (`major >= 2`): `true` (1 explicit relative-address DWORD). -/
def d3dbcHasExplicitRelAddrToken (major : Nat) : Bool :=
  major >= 2

/-- Whether operand index `operandIdx` of `opcode` encodes a register token
    (rather than immediate floats/ints/bools, label IDs, or DCL usage bits). -/
def d3dbcOperandIsRegister (opcode operandIdx : Nat) : Bool :=
  match opcode with
  | 81 | 48 | 47 => operandIdx == 0      -- DEF / DEFI / DEFB: [dst, imm...]
  | 30 | 25 => false                      -- LABEL / CALL: label index only
  | 26 | 31 => operandIdx != 0            -- CALLNZ: [label, pred]; DCL: [usage, dst]
  | _ => true

/-- Logical operand count for `dxmt9_shader_decoder.cpp` (excluding extra SM 2.0+
    relative-address DWORDs consumed inside the decoder's operand loop). -/
def d3dbcResolveLogicalOperandCount (opcode : Nat) (isVertex : Bool)
    (major minor encodedInstLen : Nat) : Option Nat :=
  match d3dbcLegacyPixelOperandCount opcode isVertex major minor with
  | some n => some n
  | none =>
    if major >= 2 && encodedInstLen > 0 &&
       (opcode == 94 || opcode == 96 || opcode == 34) then
      -- Real SM 2.0/3.0 bytecode encodes SETP=3, BREAKP=1, SGN=4 in D3DSI_INSTLENGTH,
      -- while synthetic unit tests may encode 2.
      some encodedInstLen
    else
      match d3dbcFixedOperandCount opcode with
      | some n => some n
      | none =>
        if encodedInstLen > 0 then some encodedInstLen else none

/-- Raw token-stream DWORD skip count for `computeShaderBytecodeWordCount`
    (`device_c_shader_dump.cpp`). For SM 2.0+ (`major >= 2`), `D3DSI_INSTLENGTH`
    includes all following operand, predicate, and explicit relative-address
    DWORDs and takes strict priority whenever nonzero. -/
def d3dbcResolveStreamSkipWords (opcode : Nat) (isVertex : Bool)
    (major minor encodedInstLen : Nat) : Nat :=
  if major >= 2 && encodedInstLen > 0 then
    encodedInstLen
  else
    match d3dbcLegacyPixelOperandCount opcode isVertex major minor with
    | some n => n
    | none =>
      if opcode == 37 then
        if major >= 3 then 2 else 4  -- SINCOS: SM3=2, SM2=4
      else if opcode == 66 then
        3                            -- SM2+ TEX fallback when instLen omitted
      else if opcode == 27 then
        2                            -- LOOP fallback
      else if opcode == 38 then
        1                            -- REP fallback
      else if opcode == 64 then
        2                            -- TEXCOORD fallback
      else if opcode == 87 then
        1                            -- TEXDEPTH fallback
      else if opcode == 94 then
        3                            -- SETP fallback
      else if opcode == 96 then
        1                            -- BREAKP fallback
      else if opcode == 34 then
        4                            -- SGN fallback
      else
        match d3dbcFixedOperandCount opcode with
        | some n => n
        | none => encodedInstLen

/-- **R-VERIF-26.5 (1)**: In SM 2.0/3.0, `texld r0, t0, s1` (`opcode=66`,
    `encodedInstLen=3`) resolves to 3 following DWORDs in both logical and
    stream-skip resolvers (preventing `s1 = 0xa0e40001` from colliding with
    `MOV` and skipping past `END`), and `texldd` resolves to 5. -/
theorem d3dbc_sm2_encoded_instlen_prevents_texld_sampler_collision :
    d3dbcResolveStreamSkipWords 66 false 3 0 3 = 3 ∧
    d3dbcResolveLogicalOperandCount 66 false 3 0 3 = some 3 ∧
    d3dbcResolveStreamSkipWords 93 false 3 0 5 = 5 ∧
    d3dbcResolveLogicalOperandCount 93 false 3 0 5 = some 5 ∧
    d3dbcResolveStreamSkipWords 1 true 3 0 3 = 3 ∧
    d3dbcResolveLogicalOperandCount 1 true 3 0 3 = some 2 := by
  decide

/-- **R-VERIF-26.5 (2)**: `vs_1_1 DCL` (`opcode=31, instLen=0`) always resolves
    to 2 operands in both decoder and word-counter, `vs_1_1` relative addressing
    consumes 0 extra stream words (`d3dbcHasExplicitRelAddrToken 1 = false`),
    SM 2.0/3.0 consumes 1 (`true`), and `ps_1_1..1_3` vs `ps_1_4` `TEX`/`TEXCOORD`
    agree on 1 vs 2 operands across both resolvers. -/
theorem d3dbc_vs11_dcl_and_implicit_reladdr_framing :
    d3dbcResolveLogicalOperandCount 31 true 1 1 0 = some 2 ∧
    d3dbcResolveStreamSkipWords 31 true 1 1 0 = 2 ∧
    d3dbcHasExplicitRelAddrToken 1 = false ∧
    d3dbcHasExplicitRelAddrToken 2 = true ∧
    d3dbcHasExplicitRelAddrToken 3 = true ∧
    d3dbcResolveLogicalOperandCount 66 false 1 1 0 = some 1 ∧
    d3dbcResolveStreamSkipWords 66 false 1 1 0 = 1 ∧
    d3dbcResolveLogicalOperandCount 66 false 1 4 0 = some 2 ∧
    d3dbcResolveStreamSkipWords 66 false 1 4 0 = 2 ∧
    d3dbcResolveLogicalOperandCount 64 false 1 3 0 = some 1 ∧
    d3dbcResolveLogicalOperandCount 64 false 1 4 0 = some 2 := by
  decide

/-- **R-VERIF-26.5 (3)**: Register-token classification for non-register immediate,
    label, and `DCL` usage operands is exact. -/
theorem d3dbc_operand_is_register_framing_exact :
    d3dbcOperandIsRegister 81 0 = true ∧
    d3dbcOperandIsRegister 81 1 = false ∧
    d3dbcOperandIsRegister 48 0 = true ∧
    d3dbcOperandIsRegister 48 2 = false ∧
    d3dbcOperandIsRegister 31 0 = false ∧
    d3dbcOperandIsRegister 31 1 = true ∧
    d3dbcOperandIsRegister 26 0 = false ∧
    d3dbcOperandIsRegister 26 1 = true ∧
    d3dbcOperandIsRegister 30 0 = false ∧
    d3dbcOperandIsRegister 1 0 = true ∧
    d3dbcOperandIsRegister 1 1 = true := by
  decide

/-- Logical operand count for `dxmt9_shader_decoder.cpp` including SM 2.0+
    predicated instructions (`token & (1 << 28)`). Real D3DBC (`fxc`) emits an
    extra predicate source token (`p0.<swz>`) when `predicated = true`, reflected
    by `encodedInstLen > baseCount`; synthetic tests without an explicit predicate
    token keep `baseCount`. -/
def d3dbcResolveLogicalOperandCountEx (opcode : Nat) (isVertex : Bool)
    (major minor encodedInstLen : Nat) (predicated : Bool) : Option Nat :=
  match d3dbcResolveLogicalOperandCount opcode isVertex major minor encodedInstLen with
  | none => none
  | some base =>
    if predicated && major >= 2 && encodedInstLen > base then
      some (base + 1)
    else
      some base

/-- **R-VERIF-26.5 (4)**: Real SM 2.0/3.0 predicated instructions (`(p0) mov r0, r1`
    with `encodedInstLen = 3`) resolve to `some 3` (`base + 1`) so the extra `p0`
    token is consumed without desynchronizing the stream, refuting ignoring
    `predicated` (`some 2`). -/
theorem d3dbc_predicated_sm2_includes_predicate_token :
    d3dbcResolveLogicalOperandCountEx 1 false 3 0 3 true = some 3 ∧
    d3dbcResolveLogicalOperandCount 1 false 3 0 3 = some 2 ∧
    d3dbcResolveLogicalOperandCountEx 1 false 3 0 2 true = some 2 ∧
    d3dbcResolveLogicalOperandCountEx 2 false 3 0 4 true = some 4 := by
  decide

/-- Whether SM 2.0+ raw instruction DWORD budget (`D3DSI_INSTLENGTH`) governs the
    entire operand + explicit predicate + explicit relative-address stream for
    this instruction, preventing over-read desync on variable/rel-addr opcodes
    (`SINCOS`, `TEX`, `SGN`, `SETP`, `BREAKP`). -/
def d3dbcUsesSm2WordBudget (major encodedInstLen : Nat) : Bool :=
  major >= 2 && encodedInstLen > 0

theorem d3dbc_sm2_word_budget_rules :
    d3dbcUsesSm2WordBudget 1 3 = false ∧
    d3dbcUsesSm2WordBudget 2 0 = false ∧
    d3dbcUsesSm2WordBudget 2 3 = true ∧
    d3dbcUsesSm2WordBudget 3 4 = true := by
  decide

end Dxmt9Semantics.D3dbc
