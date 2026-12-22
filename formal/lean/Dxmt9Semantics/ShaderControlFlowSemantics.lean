import Dxmt9Semantics.ShaderSemantics

/-!
# D3D9 Shader Control Flow, `defi`/`defb` Constants & `IFC`/`BREAKC` Parity (`R-VERIF-36`)

Formalizes D3D9 shader control-flow and integer/boolean constant semantics across
SSA IR lowering (`dxmt9_shader_ssa_lower.cpp`), MSL (`dxmt9_shader_ssa_msl.cpp`),
and Direct AIR (`dxmt9_shader_air_ops.cpp`):
- **R-VERIF-36.1**: `LOOP`/`REP` iteration count clamping to `[0, 255]` guaranteeing
  bounded termination (fixing unbounded runtime `iN.x` GPU hang in
  `dxmt9_shader_ssa_lower.cpp:2076-2080`), exact iteration count, and `aL = init + k * step`
  recurrence.
- **R-VERIF-36.2**: `defi` / `defb` static overlay precedence over runtime integer/bool
  constant registers and `b0..b15` 16-bit mask packing round-trip.
- **R-VERIF-36.3**: `IFC` / `BREAKC` 6-operator comparison control (`1..6`: `Gt, Eq, Ge,
  Lt, Ne, Le`) parity between MSL and Direct AIR over `ExtVal` (including `NaN`!),
  refuting the pre-fix `dxmt9_shader_air_ops.cpp:1755` bug that emitted `kFcmpOne (6)`
  instead of `kFcmpUne (14)` for `BinaryKind::Ne`!
-/

namespace Dxmt9Semantics.ShaderControlFlow

open Dxmt9Semantics.Shader

-- ============================================================================
-- 1. `LOOP`/`REP` Iteration Clamping & `aL` Progression (`R-VERIF-36.1`)
-- ============================================================================

def kMaxD3d9LoopIterations : Nat := 255

/-- Clamp D3D9 `iN.x` loop iteration count into `[0, 255]`. -/
def clampD3d9LoopCount (rawCount : Int) : Nat :=
  if rawCount ≤ 0 then 0
  else min rawCount.toNat kMaxD3d9LoopIterations

/-- `aL` value at loop iteration `k` (0-indexed). -/
def loopAlAt (initVal stepVal : Int) (iter : Nat) : Int :=
  initVal + Int.ofNat iter * stepVal

/-- Total operational model of `LOOP` / `REP` without early `BREAK`:
    executes `n` steps accumulating `(itersExecuted, aL)`. -/
def execLoopSteps (n : Nat) (initVal stepVal : Int) : Nat × Int :=
  match n with
  | 0 => (0, initVal)
  | k + 1 =>
    let (cnt, aL) := execLoopSteps k initVal stepVal
    (cnt + 1, aL + stepVal)

def runD3d9Loop (rawCount initVal stepVal : Int) : Nat × Int :=
  execLoopSteps (clampD3d9LoopCount rawCount) initVal stepVal

-- ============================================================================
-- 2. `defi` / `defb` Static Overlay & Bool Mask Packing (`R-VERIF-36.2`)
-- ============================================================================

def resolveConstOverlay {α : Type} (host : Nat → α) (defs : List (Nat × α)) (idx : Nat) : α :=
  match defs.find? (fun p => p.1 == idx) with
  | some (_, v) => v
  | none => host idx

/-- Pack 16 boolean shader constants `b0..b15` into a 16-bit mask (`cachedPsBoolMask_`). -/
def packBoolMask16 (b : Fin 16 → Bool) : Nat :=
  (List.finRange 16).foldl
    (fun acc i => if b i then acc ||| (2 ^ i.val) else acc) 0

def unpackBoolMask16 (mask : Nat) (i : Fin 16) : Bool :=
  mask.testBit i.val

-- ============================================================================
-- 3. `IFC` / `BREAKC` Comparison Controls & MSL↔Direct AIR `ExtVal` Parity (`R-VERIF-36.3`)
-- ============================================================================

inductive D3dCmpCtrl where
  | gt  -- 1
  | eq  -- 2
  | ge  -- 3
  | lt  -- 4
  | ne  -- 5
  | le  -- 6
  deriving DecidableEq, Repr

def decodeD3dCmpCtrl (rawControl : Nat) : D3dCmpCtrl :=
  match rawControl &&& 0xf with
  | 1 => .gt
  | 2 => .eq
  | 3 => .ge
  | 4 => .lt
  | 5 => .ne
  | 6 => .le
  | _ => .eq

/-- LLVM IR `fcmp` predicate codes (`llvm::CmpInst::Predicate`). -/
inductive LlvmFcmp where
  | oeq -- 1
  | ogt -- 2
  | oge -- 3
  | olt -- 4
  | ole -- 5
  | one -- 6  (ORDERED not-equal: NaN != x is FALSE — BUGGY for MSL `!=`!)
  | une -- 14 (UNORDERED not-equal: NaN != x is TRUE — matches IEEE/MSL `!=`!)
  deriving DecidableEq, Repr

def llvmFcmpCode : LlvmFcmp → Nat
  | .oeq => 1
  | .ogt => 2
  | .oge => 3
  | .olt => 4
  | .ole => 5
  | .one => 6
  | .une => 14

/-- Corrected `BinaryKind` → `LlvmFcmp` mapping (`dxmt9_shader_air_ops.cpp:1750-1771`). -/
def toLlvmFcmp : D3dCmpCtrl → LlvmFcmp
  | .eq => .oeq
  | .gt => .ogt
  | .ge => .oge
  | .lt => .olt
  | .le => .ole
  | .ne => .une

/-- Extended IEEE-754 total ordering on non-NaN `ExtVal`s. -/
private def extOrderedCmp (a b : ExtVal) : Option Ordering :=
  match a, b with
  | .nan, _ | _, .nan => none
  | .inf true, .inf true => some .eq
  | .inf true, _ => some .lt
  | _, .inf true => some .gt
  | .inf false, .inf false => some .eq
  | .inf false, _ => some .gt
  | _, .inf false => some .lt
  | .zero, .zero => some .eq
  | .zero, .finite v _ => some (if v.num > 0 then .lt else .gt)
  | .finite v _, .zero => some (if v.num < 0 then .lt else .gt)
  | .finite va _, .finite vb _ =>
    let lhs := va.num * Int.ofNat vb.den
    let rhs := vb.num * Int.ofNat va.den
    some (if lhs < rhs then .lt else if lhs > rhs then .gt else .eq)

/-- Independent IEEE-754 / MSL floating-point comparison semantics (`a op b`).
    Ordered ops return `false` on `NaN`; `!=` returns `true` on `NaN`. -/
def evalMslCompare (op : D3dCmpCtrl) (a b : ExtVal) : Bool :=
  match extOrderedCmp a b with
  | none =>
    match op with
    | .ne => true
    | _ => false
  | some ord =>
    match op, ord with
    | .eq, .eq => true
    | .ne, .eq => false
    | .ne, _ => true
    | .gt, .gt => true
    | .ge, .gt | .ge, .eq => true
    | .lt, .lt => true
    | .le, .lt | .le, .eq => true
    | _, _ => false

/-- Independent LLVM `fcmp` semantics over `ExtVal`. -/
def evalLlvmFcmp (pred : LlvmFcmp) (a b : ExtVal) : Bool :=
  match extOrderedCmp a b with
  | none =>
    match pred with
    | .une => true
    | _ => false
  | some ord =>
    match pred, ord with
    | .oeq, .eq => true
    | .ogt, .gt => true
    | .oge, .gt | .oge, .eq => true
    | .olt, .lt => true
    | .ole, .lt | .ole, .eq => true
    | .one, .lt | .one, .gt => true
    | .une, .lt | .une, .gt => true
    | _, _ => false

-- ============================================================================
-- 4. Proved Theorems (`R-VERIF-36.1`–`36.3`)
-- ============================================================================

/-- **R-VERIF-36.1 (1)**: `clampD3d9LoopCount` is strictly bounded by `[0, 255]`,
    returns `0` on non-positive inputs, and caps at `255` on oversized inputs. -/
theorem loop_count_clamp_bounds (raw : Int) :
    clampD3d9LoopCount raw ≤ kMaxD3d9LoopIterations ∧
    (raw ≤ 0 → clampD3d9LoopCount raw = 0) ∧
    (raw ≥ 255 → clampD3d9LoopCount raw = 255) := by
  unfold clampD3d9LoopCount kMaxD3d9LoopIterations
  refine ⟨?_, ?_, ?_⟩
  · split <;> omega
  · intro hLe; simp [hLe]
  · intro hGe
    have hNot : ¬(raw ≤ 0) := by omega
    simp only [hNot, ↓reduceIte]
    omega

/-- **R-VERIF-36.1 (2)**: `execLoopSteps` executes exact `n` iterations and reaches
    `aL = init + n * step`. -/
theorem loop_al_recurrence_exact (n : Nat) (initVal stepVal : Int) :
    execLoopSteps n initVal stepVal = (n, loopAlAt initVal stepVal n) := by
  induction n with
  | zero => simp [execLoopSteps, loopAlAt]
  | succ k ih =>
    simp only [execLoopSteps, ih, loopAlAt]
    have hStep : initVal + Int.ofNat k * stepVal + stepVal =
        initVal + Int.ofNat (k + 1) * stepVal := by
      have h1 : Int.ofNat (k + 1) = Int.ofNat k + 1 := Int.natCast_add k 1
      rw [h1, Int.add_mul, Int.one_mul, Int.add_assoc]
    rw [hStep]

/-- **R-VERIF-36.1 (3)**: Every D3D9 `LOOP`/`REP` executes at most 255 iterations and
    terminates at exact `(clampD3d9LoopCount raw, init + count * step)`. -/
theorem loop_execution_terminates_exact_iterations (rawCount initVal stepVal : Int) :
    let (executed, finalAl) := runD3d9Loop rawCount initVal stepVal
    executed = clampD3d9LoopCount rawCount ∧
    executed ≤ kMaxD3d9LoopIterations ∧
    finalAl = loopAlAt initVal stepVal executed := by
  unfold runD3d9Loop
  rw [loop_al_recurrence_exact]
  exact ⟨rfl, (loop_count_clamp_bounds rawCount).1, rfl⟩

/-- **R-VERIF-36.2 (1)**: `defi`/`defb` static definitions strictly override runtime
    constant registers while preserving runtime values at all non-`def` indices. -/
theorem defi_defb_static_overlay_precedence {α : Type}
    (host1 host2 : Nat → α) (defs : List (Nat × α)) (idx : Nat) (v : α) :
    (defs.find? (fun p => p.1 == idx) = some (idx, v) →
      resolveConstOverlay host1 defs idx = v ∧
      resolveConstOverlay host2 defs idx = v) ∧
    (defs.find? (fun p => p.1 == idx) = none →
      resolveConstOverlay host1 defs idx = host1 idx) := by
  unfold resolveConstOverlay
  constructor
  · intro h; simp [h]
  · intro h; simp [h]

private theorem foldl_pack_testBit (b : Fin 16 → Bool) (xs : List (Fin 16))
    (acc : Nat) (j : Fin 16) :
    (xs.foldl (fun a i => if b i then a ||| (2 ^ i.val) else a) acc).testBit j.val =
      (acc.testBit j.val || (xs.any (fun i => i == j && b i))) := by
  induction xs generalizing acc with
  | nil => simp
  | cons x rest ih =>
    simp only [List.foldl_cons, List.any_cons, ih]
    cases hx : b x
    · simp
    · simp only [↓reduceIte, Nat.testBit_or, Nat.testBit_two_pow, Bool.and_true]
      have hEq : decide (x.val = j.val) = (x == j) := by
        by_cases h : x.val = j.val
        · have hxj : x = j := Fin.ext h
          simp [hxj]
        · have hxj : x ≠ j := fun heq => h (congrArg Fin.val heq)
          simp [h, beq_false_of_ne hxj]
      rw [hEq]
      cases acc.testBit j.val <;> cases (x == j) <;> simp

/-- **R-VERIF-36.2 (2)**: Packing `b0..b15` into `cachedPsBoolMask_` and unpacking bit `j`
    is an exact round-trip for every `j : Fin 16`. -/
theorem bool_const_bitmask_roundtrip (b : Fin 16 → Bool) (j : Fin 16) :
    unpackBoolMask16 (packBoolMask16 b) j = b j := by
  unfold unpackBoolMask16 packBoolMask16
  rw [foldl_pack_testBit]
  simp only [Nat.zero_testBit, Bool.false_or]
  have hMem : j ∈ List.finRange 16 := List.mem_finRange j
  cases hbj : b j
  · rw [List.any_eq_false]
    intro i _
    cases hEq : (i == j)
    · simp
    · have hij : i = j := beq_iff_eq.mp hEq
      subst hij
      simp [hbj]
  · rw [List.any_eq_true]
    exact ⟨j, hMem, by simp [hbj]⟩

/-- **R-VERIF-36.3 (1) — Main MSL ↔ Direct AIR Comparison Parity**:
    For ALL 6 D3D9 comparison controls (`1..6`) and ALL `ExtVal` operands (including
    `NaN`, `±Inf`, `0`, and arbitrary rationals), `evalLlvmFcmp (toLlvmFcmp op)` equals
    `evalMslCompare op` identically! -/
theorem ifc_compare_msl_air_extval_parity (op : D3dCmpCtrl) (a b : ExtVal) :
    evalLlvmFcmp (toLlvmFcmp op) a b = evalMslCompare op a b := by
  unfold evalLlvmFcmp evalMslCompare toLlvmFcmp
  cases extOrderedCmp a b with
  | none => cases op <;> rfl
  | some ord => cases op <;> cases ord <;> rfl

/-- **R-VERIF-36.3 (2) — Negative Control (Bug #7 Refutation)**:
    Refutes pre-fix `dxmt9_shader_air_ops.cpp:1755` (`BinaryKind::Ne → kFcmpOne = 6`):
    on `NaN != 0`, MSL evaluates `true` while `fcmp one` evaluates `false`!
    `toLlvmFcmp .ne = .une (14)` restores exact parity! -/
theorem buggy_fcmp_one_diverges_from_msl_ne_on_nan_refuted :
    evalMslCompare .ne .nan .zero = true ∧
    evalLlvmFcmp .one .nan .zero = false ∧
    evalLlvmFcmp (toLlvmFcmp .ne) .nan .zero = true ∧
    llvmFcmpCode (toLlvmFcmp .ne) = 14 := by
  decide

/-- **R-VERIF-36.3 (3)**: For non-NaN operands, the 6 comparison controls satisfy exact
    boolean complement laws (`!(Gt) ↔ Le`, `!(Ge) ↔ Lt`, `!(Eq) ↔ Ne`). -/
theorem compare_control_complement_laws (a b : ExtVal)
    (ha : a ≠ .nan) (hb : b ≠ .nan) :
    (!evalMslCompare .gt a b) = evalMslCompare .le a b ∧
    (!evalMslCompare .ge a b) = evalMslCompare .lt a b ∧
    (!evalMslCompare .eq a b) = evalMslCompare .ne a b := by
  have hSome : ∃ ord, extOrderedCmp a b = some ord := by
    cases a with
    | nan => exact absurd rfl ha
    | zero =>
      cases b with
      | nan => exact absurd rfl hb
      | inf sb => cases sb <;> exact ⟨_, rfl⟩
      | zero | finite _ _ => exact ⟨_, rfl⟩
    | finite _ _ =>
      cases b with
      | nan => exact absurd rfl hb
      | inf sb => cases sb <;> exact ⟨_, rfl⟩
      | zero | finite _ _ => exact ⟨_, rfl⟩
    | inf sa =>
      cases sa <;> cases b with
      | nan => exact absurd rfl hb
      | inf sb => cases sb <;> exact ⟨_, rfl⟩
      | zero | finite _ _ => exact ⟨_, rfl⟩
  obtain ⟨ord, hOrd⟩ := hSome
  unfold evalMslCompare
  rw [hOrd]
  cases ord <;> decide

def d3dCompareControlToLlvmFcmp (rawControl : Nat) : Nat :=
  let c := rawControl &&& 0xf
  if c == 1 then 2
  else if c == 2 then 1
  else if c == 3 then 3
  else if c == 4 then 4
  else if c == 5 then 14
  else if c == 6 then 5
  else 1

theorem d3dCompareControlToLlvmFcmp_eq_spec (rawControl : Nat) :
    d3dCompareControlToLlvmFcmp rawControl =
      llvmFcmpCode (toLlvmFcmp (decodeD3dCmpCtrl rawControl)) := by
  unfold d3dCompareControlToLlvmFcmp decodeD3dCmpCtrl
  have hlt : rawControl &&& 0xf < 16 := Nat.lt_of_le_of_lt Nat.and_le_right (by decide)
  generalize rawControl &&& 0xf = c at hlt ⊢
  match c, hlt with
  | 0, _ | 1, _ | 2, _ | 3, _ | 4, _ | 5, _ | 6, _ | 7, _
  | 8, _ | 9, _ | 10, _ | 11, _ | 12, _ | 13, _ | 14, _ | 15, _ => rfl
  | _ + 16, h => omega

end Dxmt9Semantics.ShaderControlFlow
