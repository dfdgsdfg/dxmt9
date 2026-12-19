import Dxmt9Semantics.ShaderSemantics

/-!
  # R-CORE-SHADER-14: Shader ALU & Address-Rounding Dual-Backend Parity

  Formally verifies D3D9 ALU edge-case semantics and MSL <-> Direct AIR parity
  over the exact extended-IEEE value ADT `ExtVal` and exact rational `RatQ`:

  - `RCP`: D3D9 SM2/3 `RCP(±0.0) = +FLT_MAX` and finite clamping to `±FLT_MAX`
    (refuting unguarded raw `1.0f / 0.0f -> +inf` in `dxmt9_shader_ssa_msl.cpp`).
  - `POW`: D3D9 `POW(x, 0) = 1.0` even when `x = 0` (refuting unguarded
    `exp2(0 * log2(0)) = exp2(0 * -inf) = NaN` in Direct AIR and fast-math MSL).
  - `SGN`: D3D9 ordered sign (`x > 0 -> 1`, `x < 0 -> -1`, `0/NaN -> 0`),
    refuting raw MSL `sign(NaN) -> NaN` divergence from Direct AIR.
  - `MOVA` / `MOV a0`: `vs_1_x` (`major < 2`) uses `Floor`, whereas `vs_2_0+`
    (`major >= 2`) uses `RoundNearest` (verified against Wine `visual.c:test_mova`
    exact witnesses such as `-2.4 -> -3` vs `-2`).

  Pure `Init`/`Std` — zero `Mathlib`, zero custom axioms.
-/

namespace Dxmt9Semantics.ShaderAluParity

open Dxmt9Semantics.Shader

/-- Symbolic finite representative for `+FLT_MAX` in exact `RatQ` arithmetic. -/
def fltMaxRat : RatQ := RatQ.ofInt 3402823466
def negFltMaxRat : RatQ := RatQ.neg fltMaxRat
def negOneRat : RatQ := RatQ.ofInt (-1)

theorem fltMaxRat_nz : fltMaxRat.num ≠ 0 := by decide
theorem negFltMaxRat_nz : negFltMaxRat.num ≠ 0 := by decide
theorem oneRat_nz : RatQ.one.num ≠ 0 := by decide
theorem negOneRat_nz : negOneRat.num ≠ 0 := by decide

def extFltMax : ExtVal := .finite fltMaxRat fltMaxRat_nz
def extOne : ExtVal := .finite RatQ.one oneRat_nz
def extNegOne : ExtVal := .finite negOneRat negOneRat_nz

/-- Construct a finite nonzero `ExtVal` or `.zero` from a `RatQ`. -/
def extOfRat (r : RatQ) : ExtVal :=
  if h : r.num = 0 then .zero else .finite r h

/-- Clamp a finite rational to `[-FLT_MAX, +FLT_MAX]`. -/
def clampFltMax (r : RatQ) : RatQ :=
  if RatQ.lt fltMaxRat r then fltMaxRat
  else if RatQ.lt r negFltMaxRat then negFltMaxRat
  else r

/-- Exact reciprocal of a nonzero `RatQ`. -/
def invRat (r : RatQ) (hnz : r.num ≠ 0) : RatQ :=
  if r.num > 0 then ⟨Int.ofNat r.den, r.num.natAbs, Int.natAbs_pos.mpr hnz⟩
  else ⟨-(Int.ofNat r.den), r.num.natAbs, Int.natAbs_pos.mpr hnz⟩

/-- Exact D3D9 SM2/3 `RCP` semantics over `ExtVal`:
    - `±0` -> `+FLT_MAX`
    - `±inf` -> `0`
    - `nan` -> `nan`
    - nonzero finite `r` -> `clampFltMax(1/r)`. -/
def d3d9RcpExt : ExtVal → ExtVal
  | .zero => extFltMax
  | .inf _ => .zero
  | .nan => .nan
  | .finite r hnz => extOfRat (clampFltMax (invRat r hnz))

/-- Raw unguarded IEEE reciprocal `1.0f / x` (pre-fix `dxmt9_shader_ssa_msl.cpp`). -/
def buggyRawIeeeRcpExt : ExtVal → ExtVal
  | .zero => .inf false
  | .inf _ => .zero
  | .nan => .nan
  | .finite r hnz => extOfRat (invRat r hnz)

/-- Guarded MSL/Direct AIR lowering of `RCP`:
    `select(clamp(1/s, -FLT_MAX, FLT_MAX), +FLT_MAX, s == 0)`. -/
def guardedRcpExt (x : ExtVal) : ExtVal :=
  match x with
  | .zero => extFltMax
  | .inf _ => .zero
  | .nan => .nan
  | .finite r hnz =>
    match buggyRawIeeeRcpExt (.finite r hnz) with
    | .finite inv _ => extOfRat (clampFltMax inv)
    | .zero => .zero
    | other => other

theorem invRat_nz (r : RatQ) (hnz : r.num ≠ 0) : (invRat r hnz).num ≠ 0 := by
  unfold invRat
  have hden : r.den > 0 := r.den_pos
  split <;> simp only [Int.ofNat_eq_natCast] <;> omega

/-- **Theorem 1 (`R-CORE-SHADER-14.1`)**: Guarded MSL and Direct AIR `RCP` match D3D9
    `d3d9RcpExt` identically across all `ExtVal` inputs (including `0`, `±inf`, `NaN`). -/
theorem rcp_zero_and_clamp_msl_air_parity :
    ∀ x : ExtVal, guardedRcpExt x = d3d9RcpExt x := by
  intro x
  cases x with
  | zero => rfl
  | inf neg => rfl
  | nan => rfl
  | finite r hnz =>
    unfold guardedRcpExt d3d9RcpExt buggyRawIeeeRcpExt extOfRat
    have hinv : (invRat r hnz).num ≠ 0 := invRat_nz r hnz
    simp [hinv]

/-- **Theorem 2 (`R-CORE-SHADER-14.1` negative control)**: Raw unguarded `1.0f / 0.0f`
    produces `+inf` instead of D3D9 `+FLT_MAX`. -/
theorem buggy_raw_ieee_rcp_zero_yields_inf_refuted :
    buggyRawIeeeRcpExt .zero = .inf false ∧
    d3d9RcpExt .zero = extFltMax ∧
    buggyRawIeeeRcpExt .zero ≠ d3d9RcpExt .zero := by
  refine ⟨rfl, rfl, ?_⟩
  intro h
  cases h

/-- Helper: IEEE `exp2(e * log2(a))` where `a = 0` yields `log2(0) = -inf` and
    `0 * -inf = NaN`. Modeled over `ExtVal` for the critical base/exponent edge cases. -/
def buggyExp2Log2PowExt (base exp : ExtVal) : ExtVal :=
  match base, exp with
  | .nan, _ => .nan
  | _, .nan => .nan
  | .zero, .zero => .nan -- 0 * (-inf) = NaN!
  | .zero, .finite e _ =>
    if e.num > 0 then .zero else .inf false
  | .zero, .inf neg => if neg then .inf false else .zero
  | _, _ => extOne

/-- Guarded D3D9 `POW(base, exp)` (`select(pow(|base|, exp), 1.0, exp == 0.0)`):
    when `exp == 0`, returns `1.0` even if `base == 0`. -/
def d3d9GuardedPowExt (base exp : ExtVal) : ExtVal :=
  match exp with
  | .zero => extOne
  | other => buggyExp2Log2PowExt base other

/-- Whether a `BinaryKind::Pow` emission requires the `rhs == 0 ? 1 : ...` guard.
    Constant `0.5` (`sqrt(|a|)`) and any known non-zero constant exponent can omit
    the dynamic zero check safely. -/
def powExponentNeedsZeroGuard (rhsIsHalf rhsIsNonZeroConst : Bool) : Bool :=
  !rhsIsHalf && !rhsIsNonZeroConst

/-- **Theorem 3 (`R-CORE-SHADER-14.2`)**: Guarded `POW` guarantees `POW(base, 0) = 1.0`
    for ALL `base` (including `0`, `±inf`, and finite bases), and `POW(0, e) = 0`
    for all positive finite exponents `e > 0`. -/
theorem pow_zero_exponent_is_one_msl_air_parity :
    (∀ base : ExtVal, d3d9GuardedPowExt base .zero = extOne) ∧
    (∀ (e : RatQ) (hnz : e.num ≠ 0),
      e.num > 0 → d3d9GuardedPowExt .zero (.finite e hnz) = .zero) := by
  constructor
  · intro base; rfl
  · intro e hnz hpos
    unfold d3d9GuardedPowExt buggyExp2Log2PowExt
    simp [hpos]

/-- **Theorem 4 (`R-CORE-SHADER-14.2` negative control)**: Unguarded `exp2(rhs * fast_log2(a))`
    evaluates `POW(0, 0)` to `NaN`, violating D3D9 `POW(0, 0) = 1.0`. -/
theorem buggy_unprotected_exp2_log2_pow_zero_zero_nan_refuted :
    buggyExp2Log2PowExt .zero .zero = .nan ∧
    d3d9GuardedPowExt .zero .zero = extOne ∧
    buggyExp2Log2PowExt .zero .zero ≠ d3d9GuardedPowExt .zero .zero := by
  refine ⟨rfl, rfl, ?_⟩
  intro h
  cases h

/-- D3D9 `SGN` semantics over `ExtVal`:
    `x > 0 -> +1`, `x < 0 -> -1`, `0 or NaN -> 0`. -/
def d3d9SgnExt : ExtVal → ExtVal
  | .zero => .zero
  | .nan => .zero
  | .inf neg => if neg then extNegOne else extOne
  | .finite r _ =>
    if RatQ.lt RatQ.zero r then extOne
    else if RatQ.lt r RatQ.zero then extNegOne
    else .zero

/-- Ordered `select(select(0, -1, s < 0), 1, s > 0)` lowering shared by Direct AIR and fixed MSL. -/
def orderedSelectSgnExt (x : ExtVal) : ExtVal :=
  let gt0 : Bool :=
    match x with
    | .finite r _ => decide (RatQ.lt RatQ.zero r)
    | .inf false => true
    | _ => false
  let lt0 : Bool :=
    match x with
    | .finite r _ => decide (RatQ.lt r RatQ.zero)
    | .inf true => true
    | _ => false
  if gt0 then extOne
  else if lt0 then extNegOne
  else .zero

/-- Pre-fix MSL `sign(x)` returns `NaN` on `NaN`. -/
def buggyMslSignExt : ExtVal → ExtVal
  | .nan => .nan
  | x => d3d9SgnExt x

/-- **Theorem 5 (`R-CORE-SHADER-14.3`)**: Ordered-select `SGN` matches `d3d9SgnExt`
    identically on all `ExtVal` inputs (including `NaN -> 0`). -/
theorem sgn_ordered_select_msl_air_parity :
    ∀ x : ExtVal, orderedSelectSgnExt x = d3d9SgnExt x := by
  intro x
  cases x with
  | zero => rfl
  | nan => rfl
  | inf neg => cases neg <;> rfl
  | finite r hnz =>
    unfold orderedSelectSgnExt d3d9SgnExt
    by_cases hgt : RatQ.lt RatQ.zero r
    · simp [hgt]
    · by_cases hlt : RatQ.lt r RatQ.zero
      · simp [hgt, hlt]
      · simp [hgt, hlt]

/-- **Theorem 6 (`R-CORE-SHADER-14.3` negative control)**: Raw MSL `sign(NaN)` yields `NaN`,
    diverging from Direct AIR and D3D9 `SGN(NaN) = 0`. -/
theorem buggy_msl_sign_nan_diverges_refuted :
    buggyMslSignExt .nan = .nan ∧
    d3d9SgnExt .nan = .zero ∧
    buggyMslSignExt .nan ≠ d3d9SgnExt .nan := by
  refine ⟨rfl, rfl, ?_⟩
  intro h
  cases h

/-- D3D9 vertex-shader address-register (`a0`) rounding mode:
    - `vs_1_x` (`major < 2`, `mov a0, src`): `floor` (confirmed by Wine `visual.c:test_mova` & DXVK).
    - `vs_2_0+` (`major >= 2`, `mova a0, src`): `roundNearest`. -/
inductive AddressRoundMode where
  | floor
  | roundNearest
  deriving DecidableEq, Repr

def AddressRoundMode.toNat : AddressRoundMode → Nat
  | .floor => 0
  | .roundNearest => 1

def resolveAddressRoundMode (shaderMajor : Nat) : AddressRoundMode :=
  if shaderMajor < 2 then .floor else .roundNearest

/-- Exact floor of a rational `n / d` (`d > 0`). -/
def floorRat (r : RatQ) : Int :=
  Int.fdiv r.num (Int.ofNat r.den)

/-- Exact round-to-nearest (ties away from zero) of a rational `n / d` (`d > 0`). -/
def roundHalfAwayRat (r : RatQ) : Int :=
  let d : Int := Int.ofNat r.den
  if r.num ≥ 0 then
    (2 * r.num + d) / (2 * d)
  else
    -((2 * (-r.num) + d) / (2 * d))

def evalAddressRound (mode : AddressRoundMode) (r : RatQ) : Int :=
  match mode with
  | .floor => floorRat r
  | .roundNearest => roundHalfAwayRat r

/-- Exact rational `num / 10` helper for Wine `visual.c:test_mova` witnesses. -/
def tenths (n : Int) : RatQ := ⟨n, 10, by decide⟩

/-- **Theorem 7 (`R-CORE-SHADER-14.4`)**: `resolveAddressRoundMode` selects `floor` iff
    `shaderMajor < 2` and reproduces all 6 Wine `visual.c:test_mova` oracle rows
    for both `vs_1_1` (`mov a0`) and `vs_2_0+` (`mova a0`). -/
theorem address_round_mode_vs1_floor_vs2_round :
    (∀ m : Nat, resolveAddressRoundMode m = .floor ↔ m < 2) ∧
    (evalAddressRound (resolveAddressRoundMode 1) (tenths (-24)) = -3) ∧
    (evalAddressRound (resolveAddressRoundMode 1) (tenths (-16)) = -2) ∧
    (evalAddressRound (resolveAddressRoundMode 1) (tenths (-4)) = -1) ∧
    (evalAddressRound (resolveAddressRoundMode 1) (tenths 4) = 0) ∧
    (evalAddressRound (resolveAddressRoundMode 1) (tenths 16) = 1) ∧
    (evalAddressRound (resolveAddressRoundMode 1) (tenths 24) = 2) ∧
    (evalAddressRound (resolveAddressRoundMode 2) (tenths (-24)) = -2) ∧
    (evalAddressRound (resolveAddressRoundMode 2) (tenths (-16)) = -2) ∧
    (evalAddressRound (resolveAddressRoundMode 2) (tenths (-4)) = 0) ∧
    (evalAddressRound (resolveAddressRoundMode 2) (tenths 4) = 0) ∧
    (evalAddressRound (resolveAddressRoundMode 2) (tenths 16) = 2) ∧
    (evalAddressRound (resolveAddressRoundMode 2) (tenths 24) = 2) := by
  refine ⟨?_, by decide, by decide, by decide, by decide, by decide, by decide,
          by decide, by decide, by decide, by decide, by decide, by decide⟩
  intro m
  unfold resolveAddressRoundMode
  by_cases h : m < 2 <;> simp [h]

/-- **Theorem 8 (`R-CORE-SHADER-14.4` negative control)**: The pre-fix SSA lowerer used
    `roundNearest` for `vs_1_1` `mov a0`, yielding `-2` on `-2.4` instead of `-3`. -/
theorem buggy_vs1_mov_a0_using_round_refuted :
    evalAddressRound .roundNearest (tenths (-24)) = -2 ∧
    evalAddressRound (resolveAddressRoundMode 1) (tenths (-24)) = -3 ∧
    evalAddressRound .roundNearest (tenths (-24)) ≠
      evalAddressRound (resolveAddressRoundMode 1) (tenths (-24)) := by
  decide

end Dxmt9Semantics.ShaderAluParity
