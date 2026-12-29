import Dxmt9AirValidator.Oracle
import Dxmt9AirValidator.IrLang
import Dxmt9AirValidator.AirLang
import Dxmt9AirValidator.Narrowing
import Dxmt9AirValidator.SymAst

/-!
# Certified AIR Validator — Symbolic Execution Engine & Soundness (`F-SHADER-3.1`)

Defines versioned chronological scratch-memory history (`evalScratchHistory`),
monotone AST well-formedness (`symSWf`), symbolic executors for `IrBlock`
(`symExecIrBlock`) and `AirBlock` (`symExecAirBlock`), block-0 zero-init scratch
folding, dynamic constant-bank select-chain folding (`vsDirectBank_bitvec_roundtrip`
and `psDirectBank_bitvec_roundtrip`), and exact soundness theorems:
- `evalSymS_mono_hist`
- `symExecIrBlock_sound`
- `symExecAirBlock_sound`
-/

namespace Dxmt9AirValidator

-- ============================================================================
-- Versioned Scratch History & Monotonicity
-- ============================================================================

def applyScratchStep (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal) (curSc : Nat → Nat → VecVal)
    (w : ScratchWrite) : Nat → Nat → VecVal :=
  match evalSymS O mm env irE hist w.idx with
  | .vI32 i =>
    let v : VecVal :=
      [evalSymS O mm env irE hist w.v0, evalSymS O mm env irE hist w.v1,
       evalSymS O mm env irE hist w.v2, evalSymS O mm env irE hist w.v3]
    setScratch curSc w.sid i.toNat v
  | _ => curSc

/-- Evaluates a newest-first `ScratchWrite` log into `(maxVer, hist)` where
    `hist sid ver idx` is the scratch vector at chronological version `ver`. -/
def evalScratchHistory (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (sc0 : Nat → Nat → VecVal) :
    List ScratchWrite → Nat × (Nat → Nat → Nat → VecVal)
  | [] => (0, fun sid _ idx => sc0 sid idx)
  | w :: rest =>
    let r := evalScratchHistory O mm env irE sc0 rest
    let cur : Nat → Nat → VecVal := fun sid idx => r.2 sid r.1 idx
    let next := applyScratchStep O mm env irE r.2 cur w
    (r.1 + 1, fun sid ver idx => if ver ≤ r.1 then r.2 sid ver idx else next sid idx)

theorem evalScratchHistory_fst (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (sc0 : Nat → Nat → VecVal) :
    ∀ (log : List ScratchWrite),
      (evalScratchHistory O mm env irE sc0 log).1 = log.length
  | [] => rfl
  | _ :: rest => by
    simp only [evalScratchHistory, List.length_cons]
    exact congrArg (· + 1) (evalScratchHistory_fst O mm env irE sc0 rest)

theorem evalScratchHistory_cons_old (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (sc0 : Nat → Nat → VecVal)
    (w : ScratchWrite) (rest : List ScratchWrite) (sid ver idx : Nat) (hle : ver ≤ rest.length) :
    (evalScratchHistory O mm env irE sc0 (w :: rest)).2 sid ver idx =
    (evalScratchHistory O mm env irE sc0 rest).2 sid ver idx := by
  simp only [evalScratchHistory]
  rw [evalScratchHistory_fst O mm env irE sc0 rest]
  simp [hle]

/-- `symSWf maxVer s` asserts every `scratchLoad` inside `s` reads version `≤ maxVer`. -/
def symSWf (maxVer : Nat) : SymS → Prop
  | .leaf _ => True
  | .un _ a => symSWf maxVer a
  | .bin _ a b => symSWf maxVer a ∧ symSWf maxVer b
  | .tri _ a b c => symSWf maxVer a ∧ symSWf maxVer b ∧ symSWf maxVer c
  | .dot2 a0 a1 b0 b1 =>
    symSWf maxVer a0 ∧ symSWf maxVer a1 ∧ symSWf maxVer b0 ∧ symSWf maxVer b1
  | .dot3 a0 a1 a2 b0 b1 b2 =>
    symSWf maxVer a0 ∧ symSWf maxVer a1 ∧ symSWf maxVer a2 ∧
    symSWf maxVer b0 ∧ symSWf maxVer b1 ∧ symSWf maxVer b2
  | .dot4 a0 a1 a2 a3 b0 b1 b2 b3 =>
    symSWf maxVer a0 ∧ symSWf maxVer a1 ∧ symSWf maxVer a2 ∧ symSWf maxVer a3 ∧
    symSWf maxVer b0 ∧ symSWf maxVer b1 ∧ symSWf maxVer b2 ∧ symSWf maxVer b3
  | .constFloat idx _ => symSWf maxVer idx
  | .rawStreamLoad _ off _ => symSWf maxVer off
  | .scratchLoad _ ver idx _ => ver ≤ maxVer ∧ symSWf maxVer idx
  | .sample _ c0 c1 c2 c3 _ bias _ sRef _ d0 d1 d2 d3 d4 d5 _ =>
    symSWf maxVer c0 ∧ symSWf maxVer c1 ∧ symSWf maxVer c2 ∧ symSWf maxVer c3 ∧
    symSWf maxVer bias ∧ symSWf maxVer sRef ∧
    symSWf maxVer d0 ∧ symSWf maxVer d1 ∧ symSWf maxVer d2 ∧
    symSWf maxVer d3 ∧ symSWf maxVer d4 ∧ symSWf maxVer d5

/-- Exact evaluation invariance when scratch history agrees on all versions `≤ maxVer`. -/
theorem evalSymS_congr_hist (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (h1 h2 : Nat → Nat → Nat → VecVal) (maxVer : Nat)
    (hagree : ∀ sid ver idx, ver ≤ maxVer → h1 sid ver idx = h2 sid ver idx) :
    ∀ (s : SymS), symSWf maxVer s →
      evalSymS O mm env irE h1 s = evalSymS O mm env irE h2 s
  | .leaf _, _ => rfl
  | .un _ a, hw => by
    simp only [evalSymS, evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree a hw]
  | .bin _ a b, hw => by
    simp only [evalSymS,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree a hw.1,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree b hw.2]
  | .tri _ a b c, hw => by
    simp only [evalSymS,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree a hw.1,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree b hw.2.1,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree c hw.2.2]
  | .dot2 a0 a1 b0 b1, hw => by
    simp only [evalSymS,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree a0 hw.1,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree a1 hw.2.1,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree b0 hw.2.2.1,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree b1 hw.2.2.2]
  | .dot3 a0 a1 a2 b0 b1 b2, hw => by
    simp only [evalSymS,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree a0 hw.1,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree a1 hw.2.1,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree a2 hw.2.2.1,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree b0 hw.2.2.2.1,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree b1 hw.2.2.2.2.1,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree b2 hw.2.2.2.2.2]
  | .dot4 a0 a1 a2 a3 b0 b1 b2 b3, hw => by
    simp only [evalSymS,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree a0 hw.1,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree a1 hw.2.1,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree a2 hw.2.2.1,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree a3 hw.2.2.2.1,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree b0 hw.2.2.2.2.1,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree b1 hw.2.2.2.2.2.1,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree b2 hw.2.2.2.2.2.2.1,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree b3 hw.2.2.2.2.2.2.2]
  | .constFloat idx _, hw => by
    simp only [evalSymS, evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree idx hw]
  | .rawStreamLoad _ off _, hw => by
    simp only [evalSymS, evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree off hw]
  | .scratchLoad sid ver idx lane, hw => by
    simp only [evalSymS, evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree idx hw.2]
    cases evalSymS O mm env irE h2 idx with
    | vI32 i => simp [hagree sid ver i.toNat hw.1]
    | _ => rfl
  | .sample _ c0 c1 c2 c3 _ bias _ sRef _ d0 d1 d2 d3 d4 d5 _, hw => by
    simp only [evalSymS,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree c0 hw.1,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree c1 hw.2.1,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree c2 hw.2.2.1,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree c3 hw.2.2.2.1,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree bias hw.2.2.2.2.1,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree sRef hw.2.2.2.2.2.1,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree d0 hw.2.2.2.2.2.2.1,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree d1 hw.2.2.2.2.2.2.2.1,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree d2 hw.2.2.2.2.2.2.2.2.1,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree d3 hw.2.2.2.2.2.2.2.2.2.1,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree d4 hw.2.2.2.2.2.2.2.2.2.2.1,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree d5 hw.2.2.2.2.2.2.2.2.2.2.2]

theorem evalSymS_mono_hist (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (sc0 : Nat → Nat → VecVal)
    (w : ScratchWrite) (rest : List ScratchWrite) (s : SymS) (hw : symSWf rest.length s) :
    evalSymS O mm env irE (evalScratchHistory O mm env irE sc0 (w :: rest)).2 s =
    evalSymS O mm env irE (evalScratchHistory O mm env irE sc0 rest).2 s :=
  evalSymS_congr_hist O mm env irE _ _ rest.length
    (fun sid ver idx hle => evalScratchHistory_cons_old O mm env irE sc0 w rest sid ver idx hle)
    s hw

def symVWf (maxVer : Nat) (v : SymV) : Prop := ∀ s ∈ v, symSWf maxVer s

def symPtrWf (maxVer : Nat) : SymPtr → Prop
  | .scratch _ idx => symSWf maxVer idx
  | .constBuf off _ => symSWf maxVer off
  | .constBank _ off _ => symSWf maxVer off
  | .constBankChain b _ => symSWf maxVer b
  | .constBankDyn i l b => symSWf maxVer i ∧ symSWf maxVer l ∧ symSWf maxVer b
  | .rawStream _ off => symSWf maxVer off
  | _ => True

def symValWf (maxVer : Nat) : SymVal → Prop
  | .vec v => symVWf maxVer v
  | .agg fs => ∀ f ∈ fs, symVWf maxVer f
  | .ptr p => symPtrWf maxVer p

theorem symSWf_mono {n m : Nat} (hle : n ≤ m) : ∀ {s : SymS}, symSWf n s → symSWf m s
  | .leaf _, _ => trivial
  | .un _ a, hw => symSWf_mono hle (s := a) hw
  | .bin _ a b, hw => ⟨symSWf_mono hle (s := a) hw.1, symSWf_mono hle (s := b) hw.2⟩
  | .tri _ a b c, hw =>
    ⟨symSWf_mono hle (s := a) hw.1, symSWf_mono hle (s := b) hw.2.1,
     symSWf_mono hle (s := c) hw.2.2⟩
  | .dot2 a0 a1 b0 b1, hw =>
    ⟨symSWf_mono hle (s := a0) hw.1, symSWf_mono hle (s := a1) hw.2.1,
     symSWf_mono hle (s := b0) hw.2.2.1, symSWf_mono hle (s := b1) hw.2.2.2⟩
  | .dot3 a0 a1 a2 b0 b1 b2, hw =>
    ⟨symSWf_mono hle (s := a0) hw.1, symSWf_mono hle (s := a1) hw.2.1,
     symSWf_mono hle (s := a2) hw.2.2.1, symSWf_mono hle (s := b0) hw.2.2.2.1,
     symSWf_mono hle (s := b1) hw.2.2.2.2.1, symSWf_mono hle (s := b2) hw.2.2.2.2.2⟩
  | .dot4 a0 a1 a2 a3 b0 b1 b2 b3, hw =>
    ⟨symSWf_mono hle (s := a0) hw.1, symSWf_mono hle (s := a1) hw.2.1,
     symSWf_mono hle (s := a2) hw.2.2.1, symSWf_mono hle (s := a3) hw.2.2.2.1,
     symSWf_mono hle (s := b0) hw.2.2.2.2.1, symSWf_mono hle (s := b1) hw.2.2.2.2.2.1,
     symSWf_mono hle (s := b2) hw.2.2.2.2.2.2.1, symSWf_mono hle (s := b3) hw.2.2.2.2.2.2.2⟩
  | .constFloat idx _, hw => symSWf_mono hle (s := idx) hw
  | .rawStreamLoad _ off _, hw => symSWf_mono hle (s := off) hw
  | .scratchLoad _ _ idx _, hw => ⟨Nat.le_trans hw.1 hle, symSWf_mono hle (s := idx) hw.2⟩
  | .sample _ c0 c1 c2 c3 _ bias _ sRef _ d0 d1 d2 d3 d4 d5 _, hw =>
    ⟨symSWf_mono hle (s := c0) hw.1, symSWf_mono hle (s := c1) hw.2.1,
     symSWf_mono hle (s := c2) hw.2.2.1, symSWf_mono hle (s := c3) hw.2.2.2.1,
     symSWf_mono hle (s := bias) hw.2.2.2.2.1, symSWf_mono hle (s := sRef) hw.2.2.2.2.2.1,
     symSWf_mono hle (s := d0) hw.2.2.2.2.2.2.1, symSWf_mono hle (s := d1) hw.2.2.2.2.2.2.2.1,
     symSWf_mono hle (s := d2) hw.2.2.2.2.2.2.2.2.1, symSWf_mono hle (s := d3) hw.2.2.2.2.2.2.2.2.2.1,
     symSWf_mono hle (s := d4) hw.2.2.2.2.2.2.2.2.2.2.1, symSWf_mono hle (s := d5) hw.2.2.2.2.2.2.2.2.2.2.2⟩

theorem symVWf_mono {n m : Nat} (hle : n ≤ m) {v : SymV} (hw : symVWf n v) : symVWf m v :=
  fun s hs => symSWf_mono hle (hw s hs)

theorem symPtrWf_mono {n m : Nat} (hle : n ≤ m) {p : SymPtr} (hw : symPtrWf n p) : symPtrWf m p := by
  cases p with
  | scratch _ idx => exact symSWf_mono hle hw
  | constBuf off _ => exact symSWf_mono hle hw
  | constBank _ off _ => exact symSWf_mono hle hw
  | constBankChain b _ => exact symSWf_mono hle hw
  | constBankDyn i l b => exact ⟨symSWf_mono hle hw.1, symSWf_mono hle hw.2.1, symSWf_mono hle hw.2.2⟩
  | rawStream _ off => exact symSWf_mono hle hw
  | _ => trivial

theorem symValWf_mono {n m : Nat} (hle : n ≤ m) {v : SymVal} (hw : symValWf n v) : symValWf m v := by
  cases v with
  | vec vv => exact symVWf_mono hle hw
  | agg fs => exact fun f hf => symVWf_mono hle (hw f hf)
  | ptr p => exact symPtrWf_mono hle hw

theorem evalSymV_congr_hist (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (h1 h2 : Nat → Nat → Nat → VecVal) (maxVer : Nat)
    (hagree : ∀ sid ver idx, ver ≤ maxVer → h1 sid ver idx = h2 sid ver idx)
    (v : SymV) (hw : symVWf maxVer v) :
    evalSymV O mm env irE h1 v = evalSymV O mm env irE h2 v := by
  unfold evalSymV
  exact List.map_congr_left fun s hs =>
    evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree s (hw s hs)

def evalSymPtr (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal) : SymPtr → Option AirPtr
  | .scratch sid idx =>
    match evalSymS O mm env irE hist idx with
    | .vI32 i => some (.scratch sid i.toNat false)
    | _ => none
  | .constBuf off isSc =>
    match evalSymS O mm env irE hist off with
    | .vI32 i => some (.constBuf i isSc)
    | _ => none
  | .constBank bi off isSc =>
    match evalSymS O mm env irE hist off with
    | .vI32 i => some (.constBank bi i isSc)
    | _ => none
  | .constBankChain bankExpr nextBank =>
    match evalSymS O mm env irE hist bankExpr with
    | .vI32 bi =>
      if bi.toNat < nextBank then some (.constBank bi.toNat 0 false)
      else some (.constBank 0 0 false)
    | _ => none
  | .constBankDyn _ localExpr bankExpr =>
    match evalSymS O mm env irE hist bankExpr, evalSymS O mm env irE hist localExpr with
    | .vI32 bi, .vI32 loc => some (.constBank bi.toNat loc false)
    | _, _ => none
  | .runtimeUniform src f4Idx => some (.runtimeUniform src f4Idx)
  | .rawStream s byteOff =>
    match evalSymS O mm env irE hist byteOff with
    | .vI32 off => some (.rawStream s off)
    | _ => none
  | .funcConst fcId => some (.funcConst fcId)
  | .texture sid d sh hf tt => some (.texture sid d sh hf tt)
  | .sampler sid => some (.sampler sid)

def evalSymVal (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal) : SymVal → AirVal
  | .vec v => .vec (evalSymV O mm env irE hist v)
  | .agg fs => .agg (fs.map (evalSymV O mm env irE hist))
  | .ptr p =>
    match evalSymPtr O mm env irE hist p with
    | some ap => .ptr ap
    | none => .vec []

theorem evalSymPtr_congr_hist (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (h1 h2 : Nat → Nat → Nat → VecVal) (maxVer : Nat)
    (hagree : ∀ sid ver idx, ver ≤ maxVer → h1 sid ver idx = h2 sid ver idx)
    (p : SymPtr) (hw : symPtrWf maxVer p) :
    evalSymPtr O mm env irE h1 p = evalSymPtr O mm env irE h2 p := by
  cases p with
  | scratch sid idx =>
    simp only [evalSymPtr, evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree idx hw]
  | constBuf off isSc =>
    simp only [evalSymPtr, evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree off hw]
  | constBank bi off isSc =>
    simp only [evalSymPtr, evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree off hw]
  | constBankChain b nextBank =>
    simp only [evalSymPtr, evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree b hw]
  | constBankDyn i l b =>
    simp only [evalSymPtr,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree l hw.2.1,
      evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree b hw.2.2]
  | rawStream s off =>
    simp only [evalSymPtr, evalSymS_congr_hist O mm env irE h1 h2 maxVer hagree off hw]
  | _ => rfl

theorem evalSymVal_congr_hist (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (h1 h2 : Nat → Nat → Nat → VecVal) (maxVer : Nat)
    (hagree : ∀ sid ver idx, ver ≤ maxVer → h1 sid ver idx = h2 sid ver idx)
    (v : SymVal) (hw : symValWf maxVer v) :
    evalSymVal O mm env irE h1 v = evalSymVal O mm env irE h2 v := by
  cases v with
  | vec vv =>
    simp only [evalSymVal, evalSymV_congr_hist O mm env irE h1 h2 maxVer hagree vv hw]
  | agg fs =>
    simp only [evalSymVal]
    congr 1
    exact List.map_congr_left fun f hf =>
      evalSymV_congr_hist O mm env irE h1 h2 maxVer hagree f (hw f hf)
  | ptr p =>
    simp only [evalSymVal, evalSymPtr_congr_hist O mm env irE h1 h2 maxVer hagree p hw]

-- ============================================================================
-- Shared Scalar Typing & Environment Well-Typedness
-- ============================================================================

def svalHasScalar : ScalarType → SVal → Prop
  | _, .vUndef => True
  | .float32, .vF32 _ => True
  | .float16, .vF16 _ => True
  | .int32, .vI32 _ => True
  | .uint32, .vI32 _ => True
  | .bool, .vBool _ => True
  | _, _ => False

def streamTagScalar (tag : Nat) : ScalarType :=
  if tag == 0 then .float32
  else if tag == 2 then .float16
  else .int32

def airInputRoleScalar (isVs : Bool) (kindTag : Nat) (d3dType : Option Nat) : ScalarType :=
  if !isVs then
    if kindTag == 2 then .bool else .float32
  else
    match d3dType with
    | some 5 | some 6 | some 7 | some 13 => .int32
    | some 15 | some 16 => .float16
    | _ => .float32

def irInputInfoScalar (isVs : Bool) (info : IrInputInfo) : ScalarType :=
  airInputRoleScalar isVs info.kindTag info.d3dType

/-- Minimal runtime-environment typing invariant matching Metal constant-buffer,
    texture, vertex-stream, and stage-in ABI types. -/
def envWellTyped (O : ExtOracle) (cfg : IrModuleCfg) (env : RuntimeEnv) : Prop :=
  (∀ src slot, (env.runtimeUniform src slot).length = 4) ∧
  (∀ src slot lane, lane < 4 → svalHasScalar .float32 ((env.runtimeUniform src slot).getD lane .vUndef)) ∧
  (∀ slot lane, lane < 4 →
    ∃ w, svalBitcastToI32 ((env.runtimeUniform .drawVolatile slot).getD lane .vUndef) = .vI32 w) ∧
  (∀ lane, lane < 4 →
    ∃ w, svalBitcastToI32 ((env.runtimeUniform .fsVolatile 0).getD lane .vUndef) = .vI32 w) ∧
  (∀ idx, (env.constFloat idx).length = 4) ∧
  (∀ idx lane, lane < 4 → svalHasScalar .float32 ((env.constFloat idx).getD lane .vUndef)) ∧
  (∀ idx lane, svalHasScalar .int32 ((env.constInt idx).getD lane .vUndef)) ∧
  (∀ slot, (env.tileColor slot).length = 4) ∧
  (∀ slot lane, lane < 4 → svalHasScalar .float32 ((env.tileColor slot).getD lane .vUndef)) ∧
  (∀ s off tag, svalHasScalar (streamTagScalar tag) (env.vertexStreamLoad s off tag)) ∧
  (∀ iid info, cfg.inputs[iid]? = some info →
    !cfg.isVs → info.kindTag == 2 → ∃ b, (env.inputVal iid).getD 0 .vUndef = .vBool b) ∧
  (∀ iid info, cfg.inputs[iid]? = some info →
    cfg.isVs → (info.d3dType == some 5 || info.d3dType == some 7 || info.d3dType == some 16) →
    (env.inputVal iid).length = 4) ∧
  (∀ iid info, cfg.inputs[iid]? = some info →
    ∀ lane, svalHasScalar (irInputInfoScalar cfg.isVs info) ((env.inputVal iid).getD lane .vUndef)) ∧
  (∀ iid, (env.inputVal iid).length ≤ 4) ∧
  (∀ key, (O.sampleTex key).length = 4) ∧
  (∀ key lane, svalHasScalar (if key.isHalf then .float16 else .float32) ((O.sampleTex key).getD lane .vUndef))

def irEnvWellTyped (m : IrModule) (irE : Nat → VecVal) : Prop :=
  ∀ id inst, m.insts[id]? = some inst →
    ∀ lane, svalHasScalar inst.ty.scalar ((irE id).getD lane .vUndef)

def airInScalarOf (isVs : Bool) (params : Array AirParamRole) (iid : Nat) : Option ScalarType :=
  match params.find? (fun p => match p with | .input id _ _ _ => id == iid | _ => false) with
  | some (.input _ kt _ dt) => some (airInputRoleScalar isVs kt dt)
  | _ => none

def symInferScalar (inTy : Nat → Option ScalarType) (varTy : Nat → Option ScalarType) : SymS → Option ScalarType
  | .leaf (.var id _) => varTy id
  | .leaf (.input iid _) => inTy iid
  | .sample sm .. => some (if sm.isHalf then .float16 else .float32)
  | .tri .select _ t f | .tri .cmp _ t f | .tri .cnd _ t f
  | .tri .cmp16 _ t f | .tri .cnd16 _ t f =>
    match symInferScalar inTy varTy t, symInferScalar inTy varTy f with
    | some kt, some kf => if kt = kf then some kt else none
    | some kt, none => if f = sUndef then some kt else none
    | none, some kf => if t = sUndef then some kf else none
    | none, none => none
  | .dot2 a0 _ _ _ | .dot3 a0 _ _ _ _ _ | .dot4 a0 _ _ _ _ _ _ _ =>
    match symInferScalar inTy varTy a0 with
    | some .float16 => some .float16
    | some .float32 => some .float32
    | _ => none
  | s => s.inferScalar

-- ============================================================================
-- Shared Symbolic Helpers (Constant Folding, Clamping, Stream/Input/Bank)
-- ============================================================================

def symToF32 (srcScalar : ScalarType) (s : SymS) : SymS :=
  if srcScalar == .float16 then .un .fpExt s else s

def symToF16 (srcScalar : ScalarType) (s : SymS) : SymS :=
  if srcScalar == .float32 then .un .fpTrunc s else s

def symVecToF32 (srcScalar : ScalarType) (v : SymV) : SymV :=
  if srcScalar == .float16 then v.map (.un .fpExt) else v

def certI32Le (maxBound : Nat) : SymS → Bool
  | .leaf (.i32 w) => decide (w.toNat ≤ maxBound)
  | .tri .select (.bin (.icmp .sgt) low (.leaf (.i32 hi))) (.leaf (.i32 hi2)) low2 =>
    decide (hi = hi2) && decide (low = low2) && decide (hi.toNat ≤ maxBound) &&
    decide (maxBound < 2147483648) &&
    match low with
    | .tri .select (.bin (.icmp .slt) x (.leaf (.i32 0))) (.leaf (.i32 0)) x2 => decide (x = x2)
    | .leaf (.i32 w) => decide (w.toNat ≤ maxBound)
    | _ => false
  | _ => false

theorem certI32Le_sound (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (maxBound : Nat) (s : SymS) (w : UInt32) (hc : certI32Le maxBound s = true)
    (he : evalSymS O mm env irE hist s = .vI32 w) :
    w.toNat ≤ maxBound := by
  unfold certI32Le at hc
  cases s with
  | leaf l =>
    cases l with
    | i32 v =>
      simp only [evalSymS, evalSymLeaf, SVal.vI32.injEq] at he
      subst he; exact of_decide_eq_true hc
    | _ => simp at hc
  | tri op c t f =>
    cases op <;> try simp at hc
    cases c with
    | bin bop low hiS =>
      cases bop <;> try simp at hc
      rename_i ip
      cases ip <;> try simp at hc
      cases hiS with
      | leaf hil =>
        cases hil <;> try simp at hc
        cases t with
        | leaf tl =>
          cases tl <;> try simp at hc
          rename_i hi hi2
          rcases hc with ⟨⟨⟨⟨hhiEq, hlowEq⟩, hhiLe⟩, hmbLt⟩, hlowCert⟩
          subst hhiEq; subst hlowEq
          have hlowBound : ∀ lv : UInt32, evalSymS O mm env irE hist low = .vI32 lv →
              0 ≤ i32ToInt lv := by
            intro lv hlv
            cases low with
            | leaf ll =>
              cases ll with
              | i32 v =>
                simp only [evalSymS, evalSymLeaf, SVal.vI32.injEq] at hlv
                subst hlv; simp only [decide_eq_true_eq] at hlowCert
                unfold i32ToInt; simp [show v.toNat < 2147483648 by omega]
              | _ => simp at hlowCert
            | tri lop lc lt lf =>
              cases lop <;> try simp at hlowCert
              cases lc with
              | bin lbop x zS =>
                cases lbop <;> try simp at hlowCert
                rename_i lip; cases lip <;> try simp at hlowCert
                cases zS with
                | leaf zl =>
                  cases zl <;> try simp at hlowCert
                  rename_i zw
                  by_cases hzw : zw = 0
                  · subst hzw
                    cases lt with
                    | leaf ltl =>
                      cases ltl <;> try simp at hlowCert
                      rename_i zw2
                      by_cases hzw2 : zw2 = 0
                      · subst hzw2
                        simp only [decide_eq_true_eq] at hlowCert
                        subst hlowCert
                        simp only [evalSymS, evalSymLeaf, evalSymBinary, evalSymTernary] at hlv
                        cases hx : evalSymS O mm env irE hist x <;> rw [hx] at hlv <;> try cases hlv
                        rename_i xv
                        cases hcmp : evalIcmp .slt xv 0
                        · simp only [hcmp, SVal.vI32.injEq] at hlv
                          subst hlv
                          unfold evalIcmp at hcmp
                          simp only [decide_eq_false_iff_not] at hcmp
                          have hz0 : i32ToInt 0 = 0 := by unfold i32ToInt; decide
                          omega
                        · simp only [hcmp, SVal.vI32.injEq] at hlv
                          subst hlv; unfold i32ToInt; decide
                      · simp [hzw2] at hlowCert
                    | _ => simp at hlowCert
                  · simp [hzw] at hlowCert
                | _ => simp at hlowCert
              | _ => simp at hlowCert
            | _ => simp at hlowCert
          simp only [evalSymS, evalSymLeaf, evalSymBinary, evalSymTernary] at he
          cases hlv : evalSymS O mm env irE hist low <;> rw [hlv] at he <;> try cases he
          rename_i lv
          have hge0 := hlowBound lv hlv
          cases hgt : evalIcmp .sgt lv hi
          · simp only [hgt, SVal.vI32.injEq] at he
            subst he
            unfold evalIcmp at hgt
            simp only [decide_eq_false_iff_not] at hgt
            have hiInt : i32ToInt hi = Int.ofNat hi.toNat := by
              unfold i32ToInt; simp [show hi.toNat < 2147483648 by omega]
            have hle : i32ToInt lv ≤ Int.ofNat hi.toNat := by omega
            unfold i32ToInt at hle hge0
            have hlt32 : lv.toNat < 4294967296 := lv.toBitVec.isLt
            by_cases hsign : lv.toNat < 2147483648
            · simp only [hsign, ↓reduceIte] at hle hge0
              have := Int.ofNat_le.mp hle; omega
            · simp only [hsign, ↓reduceIte] at hle hge0
              change 0 ≤ (lv.toNat : Int) - 4294967296 at hge0
              have : (lv.toNat : Int) < 4294967296 := Int.ofNat_lt.mpr hlt32
              omega
          · simp only [hgt, SVal.vI32.injEq] at he
            subst he; exact hhiLe
        | _ => simp at hc
      | _ => simp at hc
    | _ => simp at hc
  | _ => simp at hc

def symBitcastToI32 : SymS → SymS
  | .leaf (.f32 b) => sI32 b
  | .leaf (.i32 w) => sI32 w
  | s => .un .bitcastToI32 s

def symBitcastToF32 : SymS → SymS
  | .leaf (.i32 w) => sF32 w
  | .leaf (.f32 b) => sF32 b
  | s => .un .bitcastToF32 s

def symExtractU32 (v : SymV) (lane : Nat) : SymS :=
  symBitcastToI32 (v.getD lane sUndef)

def symIbin (op : IntBinOp) (a b : SymS) : SymS :=
  match a, b with
  | .leaf (.i32 x), .leaf (.i32 y) => sI32 (evalIntBinOp op x y)
  | _, _ => .bin (.ibin op) a b

def symAddOffset (base off : SymS) : SymS :=
  if base = sI32 0 then off else symIbin .add base off

def symIcmp (p : IcmpPred) (a b : SymS) : SymS :=
  match a, b with
  | .leaf (.i32 x), .leaf (.i32 y) => sBool (evalIcmp p x y)
  | _, _ => .bin (.icmp p) a b

def symSelectVal (mm : MathMode) (cond tv fv : SymS) : SymS :=
  match cond with
  | .leaf (.bool true) => tv
  | .leaf (.bool false) => fv
  | _ => mkSelect mm cond tv fv

def symSelectValPowVlk (mm : MathMode) (vlk : Nat → Nat → Nat) (cond tv fv : SymS) : SymS :=
  match cond with
  | .leaf (.bool true) => tv
  | .leaf (.bool false) => fv
  | _ => mkSelectPowVlk mm vlk cond tv fv

def symClampI32 (mm : MathMode) (val lo hi : SymS) : SymS :=
  let lowClamped := symSelectVal mm (symIcmp .slt val lo) lo val
  symSelectVal mm (symIcmp .sgt lowClamped hi) hi lowClamped

def symRawStreamBase (mm : MathMode) (cfg : IrModuleCfg) (stream : Nat) : SymS :=
  let dv0 : SymV := (List.range 4).map fun c => .leaf (.runtimeUniform .drawVolatile 0 c)
  let vBaseIdx := symExtractU32 dv0 0
  let vStreamOff := symExtractU32 dv0 1
  let vStreamStride := symExtractU32 dv0 2
  let stride0 := symSelectVal mm (symIcmp .ne vStreamStride (sI32 0)) vStreamStride
    (sI32 (UInt32.ofNat cfg.vertexDefaultStride))
  let vIdxSum := symIbin .add (.leaf .vertexId) vBaseIdx
  let vertexIndex := symSelectVal mm (symIcmp .slt vIdxSum (sI32 0)) (sI32 0) vIdxSum
  if stream == 0 then
    symIbin .add vStreamOff (symIbin .mul vertexIndex stride0)
  else
    let dv : SymV := (List.range 4).map fun c =>
      .leaf (.runtimeUniform .drawVolatile (1 + (stream >>> 2)) c)
    let divS := symExtractU32 dv (stream &&& 3)
    let hasDiv := symIcmp .ne divS (sI32 0)
    let safeDiv := symSelectVal mm hasDiv divS (sI32 1)
    let instElem := symIbin .udiv (.leaf .instanceId) safeDiv
    let elemS := symSelectVal mm hasDiv instElem vertexIndex
    symIbin .mul elemS (sI32 (UInt32.ofNat (cfg.vertexStreamStrides.getD stream 0)))

def symVertexStreamDecode (mm : MathMode) (cfg : IrModuleCfg)
    (stream offsetBytes d3dType : Nat) : SymV :=
  let fm := (mm == .fastMath)
  let elemBase := symIbin .add (symRawStreamBase mm cfg stream) (sI32 (UInt32.ofNat offsetBytes))
  let loadAt := fun (delta : UInt32) (tag : Nat) =>
    .rawStreamLoad stream (if delta = 0 then elemBase else symIbin .add elemBase (sI32 delta)) tag
  let loadF32 := fun (delta : UInt32) => loadAt delta 0
  let loadI32 := fun (delta : UInt32) => loadAt delta 1
  let loadU8F := fun (delta : UInt32) => .un .uiToFp (loadAt delta 3)
  let loadI16F := fun (delta : UInt32) => .un .siToFp (loadAt delta 4)
  let loadU16F := fun (delta : UInt32) => .un .uiToFp (loadAt delta 4)
  let loadF16F := fun (delta : UInt32) => .un .fpExt (loadAt delta 2)
  let mulF := fun (s : SymS) (k : F32Bits) => .bin (.fbin .mul fm) s (sF32 k)
  let clampSnorm := fun (s : SymS) => .bin .fmax (.bin .fmin s (sF32 bitsOneF32)) (sF32 bitsNegOneF32)
  let decodeSnorm10 := fun (raw : SymS) (shlAmt : UInt32) =>
    clampSnorm (mulF (.un .siToFp (symIbin .ashr (symIbin .shl raw (sI32 shlAmt)) (sI32 22))) bitsInv511F32)
  let z0 := sF32 bitsZeroF32
  let o1 := sF32 bitsOneF32
  match d3dType with
  | 0 => [loadF32 0, z0, z0, o1]
  | 1 => [loadF32 0, loadF32 4, z0, o1]
  | 2 => [loadF32 0, loadF32 4, loadF32 8, o1]
  | 3 => [loadF32 0, loadF32 4, loadF32 8, loadF32 12]
  | 4 => [mulF (loadU8F 2) bitsInv255F32, mulF (loadU8F 1) bitsInv255F32,
          mulF (loadU8F 0) bitsInv255F32, mulF (loadU8F 3) bitsInv255F32]
  | 5 => [loadU8F 0, loadU8F 1, loadU8F 2, loadU8F 3]
  | 6 => [loadI16F 0, loadI16F 2, z0, o1]
  | 7 => [loadI16F 0, loadI16F 2, loadI16F 4, loadI16F 6]
  | 8 => [mulF (loadU8F 0) bitsInv255F32, mulF (loadU8F 1) bitsInv255F32,
          mulF (loadU8F 2) bitsInv255F32, mulF (loadU8F 3) bitsInv255F32]
  | 9 => [clampSnorm (mulF (loadI16F 0) bitsInv32767F32),
          clampSnorm (mulF (loadI16F 2) bitsInv32767F32), z0, o1]
  | 10 => [clampSnorm (mulF (loadI16F 0) bitsInv32767F32),
           clampSnorm (mulF (loadI16F 2) bitsInv32767F32),
           clampSnorm (mulF (loadI16F 4) bitsInv32767F32),
           clampSnorm (mulF (loadI16F 6) bitsInv32767F32)]
  | 11 => [mulF (loadU16F 0) bitsInv65535F32, mulF (loadU16F 2) bitsInv65535F32, z0, o1]
  | 12 => [mulF (loadU16F 0) bitsInv65535F32, mulF (loadU16F 2) bitsInv65535F32,
           mulF (loadU16F 4) bitsInv65535F32, mulF (loadU16F 6) bitsInv65535F32]
  | 13 =>
    let raw := loadI32 0
    [.un .uiToFp (symIbin .and raw (sI32 0x3ff)),
     .un .uiToFp (symIbin .and (symIbin .lshr raw (sI32 10)) (sI32 0x3ff)),
     .un .uiToFp (symIbin .and (symIbin .lshr raw (sI32 20)) (sI32 0x3ff)), o1]
  | 14 =>
    let raw := loadI32 0
    [decodeSnorm10 raw 22, decodeSnorm10 raw 12, decodeSnorm10 raw 2, o1]
  | 15 => [loadF16F 0, loadF16F 2, z0, o1]
  | 16 => [loadF16F 0, loadF16F 2, loadF16F 4, loadF16F 6]
  | _ => [z0, z0, z0, z0]

def symLoadInput (mm : MathMode) (cfg : IrModuleCfg) (iid : Nat) : SymV :=
  let z4 : SymV := [sF32 bitsZeroF32, sF32 bitsZeroF32, sF32 bitsZeroF32, sF32 bitsZeroF32]
  let o4 : SymV := [sF32 bitsOneF32, sF32 bitsOneF32, sF32 bitsOneF32, sF32 bitsOneF32]
  let n4 : SymV := [sF32 bitsNegOneF32, sF32 bitsNegOneF32, sF32 bitsNegOneF32, sF32 bitsNegOneF32]
  let pInit : SymV := [sF32 bitsZeroF32, sF32 bitsZeroF32, sF32 bitsZeroF32, sF32 bitsOneF32]
  match cfg.inputs[iid]? with
  | none => z4
  | some info =>
    if cfg.isRawBufferPull then
      if info.regIdx == 0 then
        let q := symIbin .udiv (.leaf .vertexId) (sI32 3)
        let q3 := symIbin .mul q (sI32 3)
        let rem := symIbin .sub (.leaf .vertexId) q3
        let is0 := symIcmp .eq rem (sI32 0)
        let is1 := symIcmp .eq rem (sI32 1)
        let t0 : SymV := [sF32 bitsNegOneF32, sF32 bitsNegOneF32, sF32 bitsZeroF32, sF32 bitsOneF32]
        let t1 : SymV := [sF32 bitsThreeF32, sF32 bitsNegOneF32, sF32 bitsZeroF32, sF32 bitsOneF32]
        let t2 : SymV := [sF32 bitsNegOneF32, sF32 bitsThreeF32, sF32 bitsZeroF32, sF32 bitsOneF32]
        (List.range 4).map fun c =>
          symSelectVal mm is0 (t0.getD c sUndef) (symSelectVal mm is1 (t1.getD c sUndef) (t2.getD c sUndef))
      else z4
    else if !cfg.isVs then
      match info.kindTag with
      | 6 => z4
      | 7 => o4
      | 8 => pInit
      | 1 =>
        [.bin (.fbin .sub false) (.leaf (.input iid 0)) (sF32 bitsHalfF32),
         .bin (.fbin .sub false) (.leaf (.input iid 1)) (sF32 bitsHalfF32),
         .bin (.fbin .sub false) (.leaf (.input iid 2)) (sF32 bitsZeroF32),
         .bin (.fbin .sub false) (.leaf (.input iid 3)) (sF32 bitsZeroF32)]
      | 2 =>
        (List.range 4).map fun c => symSelectVal mm (.leaf (.input iid 0)) (o4.getD c sUndef) (n4.getD c sUndef)
      | 5 =>
        if info.ty.lanes == 4 then List.replicate 4 (.leaf (.input iid 0))
        else (List.range info.ty.lanes).map fun c => .leaf (.input iid c)
      | _ => (List.range info.ty.lanes).map fun c => .leaf (.input iid c)
    else
      match info.d3dType with
      | some 5 => (List.range 4).map fun c => .un .uiToFp (.leaf (.input iid c))
      | some 7 => (List.range 4).map fun c => .un .siToFp (.leaf (.input iid c))
      | some 13 =>
        let w := .leaf (.input iid 0)
        [.un .uiToFp (symIbin .and w (sI32 0x3ff)),
         .un .uiToFp (symIbin .and (symIbin .lshr w (sI32 10)) (sI32 0x3ff)),
         .un .uiToFp (symIbin .and (symIbin .lshr w (sI32 20)) (sI32 0x3ff)),
         sF32 bitsOneF32]
      | some 16 => (List.range 4).map fun c => .un .fpExt (.leaf (.input iid c))
      | some 6 =>
        [.un .siToFp (.leaf (.input iid 0)), .un .siToFp (.leaf (.input iid 1)),
         sF32 bitsZeroF32, sF32 bitsOneF32]
      | some 15 =>
        [.un .fpExt (.leaf (.input iid 0)), .un .fpExt (.leaf (.input iid 1)),
         sF32 bitsZeroF32, sF32 bitsOneF32]
      | some 14 =>
        [.leaf (.input iid 0), .leaf (.input iid 1), .leaf (.input iid 2), sF32 bitsOneF32]
      | _ => (List.range info.ty.lanes).map fun c => .leaf (.input iid c)

def symApplyDefOverlays (mm : MathMode) (defs : List (Nat × F32Bits × F32Bits × F32Bits × F32Bits))
    (effIdx : SymS) (base : SymV) : SymV :=
  defs.foldl (fun acc (k, x, y, z, w) =>
    let eq := symIcmp .eq effIdx (sI32 (UInt32.ofNat k))
    let dv := [sF32 x, sF32 y, sF32 z, sF32 w]
    (List.range 4).map fun c => symSelectVal mm eq (dv.getD c sUndef) (acc.getD c sUndef)) base

def symBankExpr (mm : MathMode) (isVs : Bool) (idxAbs : SymS) : SymS :=
  let coarseBank := symIbin .lshr idxAbs (sI32 5)
  if isVs then
    let isSub := symIcmp .ult idxAbs (sI32 32)
    let subBank := symIbin .lshr idxAbs (sI32 3)
    let highBank := symIbin .add coarseBank (sI32 3)
    symSelectVal mm isSub subBank highBank
  else coarseBank

def symLocalExpr (mm : MathMode) (isVs : Bool) (idxAbs : SymS) : SymS :=
  let coarseLocal := symIbin .and idxAbs (sI32 31)
  if isVs then
    let isSub := symIcmp .ult idxAbs (sI32 32)
    let subLocal := symIbin .and idxAbs (sI32 7)
    symSelectVal mm isSub subLocal coarseLocal
  else coarseLocal

def symZipWith3 {α β γ δ : Type} (f : α → β → γ → δ) :
    List α → List β → List γ → List δ
  | a :: as, b :: bs, c :: cs => f a b c :: symZipWith3 f as bs cs
  | _, _, _ => []

def symWriteMaskMerge (base val : SymV) (mask : Nat) : SymV :=
  (List.range 4).map fun c =>
    if (mask &&& (1 <<< c)) != 0 then val.getD c sUndef else base.getD c sUndef

-- ============================================================================
-- Symbolic `IrBlock` Executor
-- ============================================================================

structure SymIrState where
  vals : List (Nat × SymV)
  scratchLog : List ScratchWrite
  outputs : List (Nat × SymV)
  discarded : Bool
  ok : Bool
  deriving DecidableEq, Repr, BEq, Inhabited

def symIrLookup (vals : List (Nat × SymV)) (id : Nat) : Option SymV :=
  (vals.find? (fun e => e.1 == id)).map Prod.snd

def symIrSet (vals : List (Nat × SymV)) (id : Nat) (v : SymV) : List (Nat × SymV) :=
  (id, v) :: vals.filter (fun e => e.1 != id)

def symIrRead (vals : List (Nat × SymV)) (id lanes : Nat) : SymV :=
  match symIrLookup vals id with
  | some v => v
  | none => (List.range lanes).map fun c => .leaf (.var id c)

def symIrUnaryLane (mm : MathMode) (op : UnaryKind) (srcTy : ScalarType) (s : SymS)
    (isF16 : Bool := false) : SymS :=
  match op with
  | .neg => if isF16 then .un .fneg16 s else .un .fneg s
  | .abs => if isF16 then .un .fabs16 s else .un .fabs s
  | .rcp => .un .rcpStrict s
  | .rsq => .un .rsqStrict s
  | .sqrt => mkSqrt s
  | .exp2 => mkExp2 mm s
  | .exp => .un .fexp s
  | .log2 => .un .log2Strict s
  | .frc => .un .ffrc s
  | .sin => .un .fsin s
  | .cos => .un .fcos s
  | .floor => .un .ffloor s
  | .round => mkFround s
  | .saturate => if isF16 then .un .fsat16 s else .un .fsat s
  | .sgn => .un .sgn s
  | .ddx => .un .fddx s
  | .ddy => .un .fddy s
  | .castF32ToF16 => .un .fpTrunc s
  | .castF16ToF32 => .un .fpExt s
  | .floatToInt => mkFpToSi (mkFround s)
  | .intToFloat => if srcTy == .uint32 then .un .uiToFp s else .un .siToFp s
  | .not => .un .bNot s

def symIrBinaryLane (mm : MathMode) (op : BinaryKind) (lhsTy : ScalarType) (a b : SymS)
    (isF16 : Bool := false) : SymS :=
  let fm := (mm == .fastMath)
  let isF := lhsTy.isFloat
  match op with
  | .add =>
    if isF16 then .bin (.fbin16 .add fm) a b
    else if isF then .bin (.fbin .add fm) a b
    else .bin (.ibin .add) a b
  | .sub =>
    if isF16 then mkFsub16 fm a b
    else if isF then mkFsub fm a b
    else .bin (.ibin .sub) a b
  | .mul =>
    if isF16 then .bin (.fbin16 .mul fm) a b
    else if isF then mkFmul mm fm a b
    else .bin (.ibin .mul) a b
  | .div => .bin (.fbin .div fm) a b
  | .min => if isF16 then .bin .fmin16 a b else .bin .fmin a b
  | .max => if isF16 then .bin .fmax16 a b else .bin .fmax a b
  | .pow => .bin .pow a b
  | .slt => if isF16 then .bin .slt16 a b else .bin .slt a b
  | .sge => if isF16 then .bin .sge16 a b else .bin .sge a b
  | .eq =>
    if isF16 then .bin (.fcmp16 .oeq) a b
    else if isF then .bin (.fcmp .oeq) a b
    else .bin (.icmp .eq) a b
  | .ne =>
    if isF16 then .bin (.fcmp16 .une) a b
    else if isF then .bin (.fcmp .une) a b
    else .bin (.icmp .ne) a b
  | .gt =>
    if isF16 then .bin (.fcmp16 .ogt) a b
    else if isF then .bin (.fcmp .ogt) a b
    else .bin (.icmp (if lhsTy == .uint32 then .ugt else .sgt)) a b
  | .ge =>
    if isF16 then .bin (.fcmp16 .oge) a b
    else if isF then .bin (.fcmp .oge) a b
    else .bin (.icmp (if lhsTy == .uint32 then .uge else .sge)) a b
  | .lt =>
    if isF16 then .bin (.fcmp16 .olt) a b
    else if isF then .bin (.fcmp .olt) a b
    else .bin (.icmp (if lhsTy == .uint32 then .ult else .slt)) a b
  | .le =>
    if isF16 then .bin (.fcmp16 .ole) a b
    else if isF then .bin (.fcmp .ole) a b
    else .bin (.icmp (if lhsTy == .uint32 then .ule else .sle)) a b
  | .and => if lhsTy == .bool then .bin .bAnd a b else .bin (.ibin .and) a b
  | .or => if lhsTy == .bool then .bin .bOr a b else .bin (.ibin .or) a b
  | .bitAnd => .bin (.ibin .and) a b
  | .shr => .bin (.ibin .lshr) a b
  | .dp2 | .dp3 | .dp4 | .crs => sUndef

def symIrTernaryLane (mm : MathMode) (op : TernaryKind) (a b c : SymS)
    (isF16 : Bool := false) : SymS :=
  match op with
  | .mad => if isF16 then mkFma16 mm a b c else mkFma mm a b c
  | .lrp => if isF16 then .tri .lrp16 a b c else .tri .lrp a b c
  | .cmp =>
    if isF16 then
      if b = sF16 bitsOneF16 && c = sF16 bitsZeroF16 then .bin .sge16 a (sF16 bitsZeroF16)
      else .tri .cmp16 a b c
    else
      if b = sF32 bitsOneF32 && c = sF32 bitsZeroF32 then .bin .sge a (sF32 bitsZeroF32)
      else .tri .cmp a b c
  | .cnd => if isF16 then .tri .cnd16 a b c else .tri .cnd a b c
  | .select => .tri .select a b c
  | .dp2Add => sUndef

def isZeroF32x4Sym (v : SymV) : Bool :=
  v == [sF32 bitsZeroF32, sF32 bitsZeroF32, sF32 bitsZeroF32, sF32 bitsZeroF32]

def symExecIrSample (mm : MathMode) (cfg : IrModuleCfg) (outScalar : ScalarType)
    (sid : Nat) (kind : SampleKind) (cv : SymV)
    (biasV ddxV ddyV : Option SymV) (proj flip2D : Bool) : SymV :=
  let fm := (mm == .fastMath)
  match cfg.samplers[sid]? with
  | none => [sF32 bitsZeroF32, sF32 bitsZeroF32, sF32 bitsZeroF32, sF32 bitsZeroF32]
  | some sd =>
    match sd.fusedTileSlot with
    | some slot =>
      let tv := (List.range 4).map fun c => .leaf (.tileColor slot c)
      if outScalar == .float16 then tv.map (.un .fpTrunc) else tv
    | none =>
      let needLanes := if sd.texType == .cube || sd.texType == .volume then 3 else 2
      let doProj := (kind == .project || proj) && (sd.isShadow || sd.texType != .cube)
      let baseCoord :=
        if doProj then
          let w := cv.getD 3 sUndef
          let raw := if sd.isShadow then [cv.getD 0 sUndef, cv.getD 1 sUndef, cv.getD 2 sUndef]
                     else cv.take needLanes
          raw.map fun x => .bin (.fbin .div fm) x w
        else
          if sd.isShadow then cv.take 2 else cv.take needLanes
      let shadowRawRef :=
        if doProj then baseCoord.getD 2 (sF32 bitsZeroF32)
        else if cv.length ≥ 3 then cv.getD 2 (sF32 bitsZeroF32)
        else sF32 bitsZeroF32
      let coord2 := if sd.isShadow then baseCoord.take 2 else baseCoord
      let coordFinal :=
        if flip2D && (sd.texType == .twoD || sd.texType == .array2D) then
          [coord2.getD 0 sUndef, .bin (.fbin .sub fm) (sF32 bitsOneF32) (coord2.getD 1 sUndef)] ++ coord2.drop 2
        else coord2
      if kind == .fetch4 && sd.texType == .twoD then
        let wFlt := .un .uiToFp (.leaf (.texWidth sd.index sd.isDepth))
        let hFlt := .un .uiToFp (.leaf (.texHeight sd.index sd.isDepth))
        let ofsX := .bin (.fbin .div fm) (sF32 bitsFetch4OfsF32) wFlt
        let ofsY := .bin (.fbin .div fm) (sF32 bitsFetch4OfsF32) hFlt
        let gCoord := [.bin (.fbin .add fm) (coordFinal.getD 0 sUndef) ofsX,
                       .bin (.fbin .add fm) (coordFinal.getD 1 sUndef) ofsY]
        let s := fun lane => mkSampleSym sd.index .fetch4 sd.texType sd.isDepth false false gCoord none none none lane
        [s 2, s 0, s 1, s 3]
      else if sd.isShadow then
        let ref := .un .fsat shadowRawRef
        let isLod := (kind == .lod)
        let isLodOrBias := isLod || (kind == .bias)
        let bVal := if isLodOrBias then (biasV.map (fun v => v.getD 0 sUndef)).getD (sF32 bitsZeroF32)
                    else sF32 bitsZeroF32
        let r0 := mkSampleSym sd.index (if isLod then .lod else .plain) sd.texType true true false
          coordFinal (some bVal) none none 0 (some ref)
        List.replicate 4 r0
      else if kind == .grad then
        let dvx := ddxV.getD []
        let dvy := ddyV.getD []
        let mk := fun lane => mkSampleSym sd.index .grad sd.texType sd.isDepth false sd.isHalf
          coordFinal none (some (dvx.take needLanes)) (some (dvy.take needLanes)) lane
        if sd.isDepth then List.replicate 4 (mk 0)
        else if sd.isHalf then
          if outScalar == .float16 then (List.range 4).map mk
          else (List.range 4).map fun c => .un .fpExt (mk c)
        else (List.range 4).map mk
      else
        let isLod := (kind == .lod)
        let bVal := (biasV.map (fun v => v.getD 0 sUndef)).getD (sF32 bitsZeroF32)
        let mk := fun lane => mkSampleSym sd.index (if isLod then .lod else .plain) sd.texType
          sd.isDepth false sd.isHalf coordFinal (some bVal) none none lane
        if sd.isDepth then List.replicate 4 (mk 0)
        else if sd.isHalf then
          if outScalar == .float16 then (List.range 4).map mk
          else (List.range 4).map fun c => .un .fpExt (mk c)
        else (List.range 4).map mk

def symLoadRuntimeUniform (src : RuntimeUniformSource) (field : RuntimeUniformField) (idx : Nat) : SymV :=
  let f4 := (List.range 4).map fun c => .leaf (.runtimeUniform src (field.f4Index idx) c)
  match field with
  | .rawFloat4 | .ffpPsTextureFactor | .ffpPsStageConstant
  | .ffpPsBumpEnvMat | .progVsClipPlanes | .ffpPsFogColor => f4
  | .ffpVsScalarU32 => [symBitcastToI32 (f4.getD (idx &&& 3) sUndef)]
  | .samplerLodBiasValue => [f4.getD (idx &&& 3) sUndef]
  | .ffpPsBumpEnvLum =>
    let bl := (idx &&& 1) * 2
    [f4.getD bl sUndef, f4.getD (bl + 1) sUndef, sF32 bitsZeroF32, sF32 bitsZeroF32]
  | .progVsHalfPixelFixup => [f4.getD 0 sUndef, f4.getD 1 sUndef]
  | .progVsClipPlaneMask | .ffpPsFogMode | .drawVolatileVertexStreamStride
  | .fsVolatileSampleMask => [symBitcastToI32 (f4.getD 2 sUndef)]
  | .ffpPsFogEnd => [f4.getD 2 sUndef]
  | .progVsPointSize | .ffpPsFogDensity => [f4.getD 3 sUndef]
  | .ffpPsFogSource | .drawVolatileVsBoolMask | .fsVolatilePsBoolMask =>
    [symBitcastToI32 (f4.getD 3 sUndef)]
  | .progVsPointSizeMin => [f4.getD 0 sUndef]
  | .drawVolatileVertexBaseIndex | .fsVolatileAlphaTest =>
    [symBitcastToI32 (f4.getD 0 sUndef)]
  | .progVsPointSizeMax | .ffpPsFogStart | .fsVolatileAlphaRef => [f4.getD 1 sUndef]
  | .drawVolatileVertexStreamOffset => [symBitcastToI32 (f4.getD 1 sUndef)]
  | .drawVolatileStreamInstanceDivisor => [symBitcastToI32 (f4.getD (idx &&& 3) sUndef)]

def symExecIrInst (mm : MathMode) (m : IrModule) (st : SymIrState) (instIdx : Nat) : SymIrState :=
  if !st.ok then st
  else match m.insts[instIdx]? with
  | none => st
  | some inst =>
    if inst.dead then st
    else
      let cfg := m.toCfg
      let fm := (mm == .fastMath)
      let tyOf := fun (id : Nat) => m.insts[id]?.map (·.ty)
      let rdRaw? := fun (id : Nat) => symIrLookup st.vals id
      let rdF32? := fun (id : Nat) =>
        (symIrLookup st.vals id).map fun v =>
          match (tyOf id).map ValueType.scalar with
          | some .float16 => v.map (.un .fpExt)
          | _ => v
      let rdF16? := fun (id : Nat) =>
        (symIrLookup st.vals id).map fun v =>
          match (tyOf id).map ValueType.scalar with
          | some .float32 => v.map (.un .fpTrunc)
          | _ => v
      let wantF16 := (inst.ty.scalar == .float16)
      let rdVal? := fun (f16 : Bool) (id : Nat) =>
        if f16 then rdRaw? id else rdF32? id
      let bind := fun (v : SymV) => { st with vals := symIrSet st.vals inst.result v }
      match inst.payload with
      | .phi _ => { st with ok := false }
      | .storeScratch sid idxId valId mask =>
        if mask == 0 then st
        else match rdRaw? idxId, rdF32? valId with
          | some iv, some sv =>
            if mask == 0xf && sv.length != 4 then { st with ok := false }
            else
              let cnt := cfg.scratchCounts.getD sid 1
            let cIdx := symClampI32 mm (iv.getD 0 sUndef) (sI32 0) (sI32 (UInt32.ofNat (cnt - 1)))
            let merged :=
              if mask == 0xf then sv
              else
                let ver := st.scratchLog.length
                let cur := (List.range 4).map fun c => .scratchLoad sid ver cIdx c
                symWriteMaskMerge cur sv mask
            let w : ScratchWrite :=
              { sid := sid, idx := cIdx
                v0 := merged.getD 0 sUndef, v1 := merged.getD 1 sUndef
                v2 := merged.getD 2 sUndef, v3 := merged.getD 3 sUndef }
            { st with scratchLog := w :: st.scratchLog }
          | _, _ => { st with ok := false }
      | .discard none => { st with discarded := true }
      | .discard (some _) => { st with ok := false }
      | .storeOutput outId valId =>
        let fieldIdx := (cfg.outputs[outId]?.map (·.outFieldIdx)).getD outId
        let outScalar := (cfg.outputs[outId]?.map (·.ty.scalar)).getD .float32
        let ov? :=
          if outScalar == .float16 then rdF16? valId
          else if outScalar == .float32 then rdF32? valId
          else rdRaw? valId
        match ov? with
        | some outV =>
          let filtered := st.outputs.filter (fun e => e.1 != fieldIdx)
          { st with outputs := filtered ++ [(fieldIdx, outV)] }
        | none => { st with ok := false }
      | .constFloat b =>
        if wantF16 then bind [sF16 (f32BitsToF16Bits b)] else bind [sF32 b]
      | .constFloat4 x y z w =>
        if wantF16 then
          bind [sF16 (f32BitsToF16Bits x), sF16 (f32BitsToF16Bits y),
                sF16 (f32BitsToF16Bits z), sF16 (f32BitsToF16Bits w)]
        else bind [sF32 x, sF32 y, sF32 z, sF32 w]
      | .constInt w => bind [sI32 w]
      | .constUInt w => bind [sI32 w]
      | .constBool b => bind [sBool b]
      | .loadInput iid => bind (symLoadInput mm cfg iid)
      | .loadConstFloat idx none =>
        if !cfg.hasRuntimeConstWrites then
          match lookupDefFloat cfg.defFloats idx with
          | some dv => bind (dv.map fun s => match s with | .vF32 b => sF32 b | _ => sUndef)
          | none =>
            let c := if cfg.useDirectBanks then min idx cfg.maxConstIdx else idx
            if c < 4294967296 then
              bind ((List.range 4).map fun lane => .constFloat (sI32 (UInt32.ofNat c)) lane)
            else { st with ok := false }
        else if idx < 4294967296 then
          bind ((List.range 4).map fun lane => .constFloat (sI32 (UInt32.ofNat idx)) lane)
        else { st with ok := false }
      | .loadConstFloat idx (some rId) =>
        match rdRaw? rId with
        | some rv =>
          let effIdx := symClampI32 mm (symIbin .add (sI32 (UInt32.ofNat idx)) (rv.getD 0 sUndef))
            (sI32 0) (sI32 (UInt32.ofNat cfg.maxConstIdx))
          let base := (List.range 4).map fun lane => .constFloat effIdx lane
          bind (if !cfg.hasRuntimeConstWrites then symApplyDefOverlays mm cfg.defFloats effIdx base else base)
        | none => { st with ok := false }
      | .loadConstInt idx =>
        let baseF4 := if cfg.useCompactInt then 0 else (if cfg.isVs then 256 else 224)
        if baseF4 + idx < 4294967296 then
          bind ((List.range 4).map fun lane =>
            symBitcastToI32 (.constFloat (sI32 (UInt32.ofNat (baseF4 + idx))) lane))
        else { st with ok := false }
      | .loadConstBool idx =>
        let src := if cfg.isVs then RuntimeUniformSource.drawVolatile else .fsVolatile
        let maskU := symBitcastToI32 (.leaf (.runtimeUniform src 0 3))
        bind [symIcmp .ne (symIbin .and (symIbin .lshr maskU (sI32 (UInt32.ofNat (idx &&& 31)))) (sI32 1)) (sI32 0)]
      | .loadScratch sid idxId =>
        match rdRaw? idxId with
        | some iv =>
          let cnt := cfg.scratchCounts.getD sid 1
          let cIdx := symClampI32 mm (iv.getD 0 sUndef) (sI32 0) (sI32 (UInt32.ofNat (cnt - 1)))
          let ver := st.scratchLog.length
          bind ((List.range 4).map fun c => .scratchLoad sid ver cIdx c)
        | none => { st with ok := false }
      | .unaryOp op src =>
        let srcTy := ((tyOf src).map ValueType.scalar).getD .float32
        let sv? :=
          if op == .castF16ToF32 then rdF16? src
          else if op == .castF32ToF16 then rdF32? src
          else rdVal? wantF16 src
        match sv? with
        | some sv => bind (sv.map fun s => symIrUnaryLane mm op srcTy s wantF16)
        | none => { st with ok := false }
      | .binaryOp op lhs rhs =>
        let lhsTy := ((tyOf lhs).map ValueType.scalar).getD .float32
        let rhsTy := ((tyOf rhs).map ValueType.scalar).getD .float32
        let isCmp := op == .eq || op == .ne || op == .gt || op == .ge || op == .lt || op == .le
        let cmpF16 := isCmp && lhsTy == .float16 && rhsTy == .float16
        let useF16 := wantF16 || cmpF16
        match rdVal? useF16 lhs, rdVal? useF16 rhs with
        | some a, some b =>
          match op with
          | .dp2 =>
            bind [.dot2 (a.getD 0 sUndef) (a.getD 1 sUndef) (b.getD 0 sUndef) (b.getD 1 sUndef)]
          | .dp3 =>
            bind [.dot3 (a.getD 0 sUndef) (a.getD 1 sUndef) (a.getD 2 sUndef)
                         (b.getD 0 sUndef) (b.getD 1 sUndef) (b.getD 2 sUndef)]
          | .dp4 =>
            bind [.dot4 (a.getD 0 sUndef) (a.getD 1 sUndef) (a.getD 2 sUndef) (a.getD 3 sUndef)
                         (b.getD 0 sUndef) (b.getD 1 sUndef) (b.getD 2 sUndef) (b.getD 3 sUndef)]
          | .crs =>
            let mkC := fun i j =>
              if wantF16 then
                .bin (.fbin16 .sub fm)
                  (.bin (.fbin16 .mul fm) (a.getD i sUndef) (b.getD j sUndef))
                  (.bin (.fbin16 .mul fm) (a.getD j sUndef) (b.getD i sUndef))
              else
                .bin (.fbin .sub fm)
                  (.bin (.fbin .mul fm) (a.getD i sUndef) (b.getD j sUndef))
                  (.bin (.fbin .mul fm) (a.getD j sUndef) (b.getD i sUndef))
            bind [mkC 1 2, mkC 2 0, mkC 0 1, if wantF16 then sF16 bitsZeroF16 else sF32 bitsZeroF32]
          | _ =>
            bind (List.zipWith (fun x y => symIrBinaryLane mm op lhsTy x y useF16) a b)
        | _, _ => { st with ok := false }
      | .ternaryOp op aId bId cId =>
        match op with
        | .dp2Add =>
          match rdVal? wantF16 aId, rdVal? wantF16 bId, rdVal? wantF16 cId with
          | some a, some b, some c =>
            let dp := .dot2 (a.getD 0 sUndef) (a.getD 1 sUndef) (b.getD 0 sUndef) (b.getD 1 sUndef)
            bind [if wantF16 then .bin (.fbin16 .add fm) dp (c.getD 0 sUndef)
                  else .bin (.fbin .add fm) dp (c.getD 0 sUndef)]
          | _, _, _ => { st with ok := false }
        | .select =>
          match rdRaw? aId, rdVal? wantF16 bId, rdVal? wantF16 cId with
          | some cond, some tv, some fv =>
            if cond.length == 1 then
              if tv.length == fv.length then
                bind ((List.range tv.length).map fun c =>
                  symSelectVal mm (cond.getD 0 sUndef) (tv.getD c sUndef) (fv.getD c sUndef))
              else { st with ok := false }
            else
              bind (symZipWith3 (symSelectVal mm) cond tv fv)
          | _, _, _ => { st with ok := false }
        | _ =>
          match rdVal? wantF16 aId, rdVal? wantF16 bId, rdVal? wantF16 cId with
          | some a, some b, some c =>
            bind (symZipWith3 (fun x y z => symIrTernaryLane mm op x y z wantF16) a b c)
          | _, _, _ => { st with ok := false }
      | .swizzle src l0 l1 l2 l3 outLanes =>
        match rdVal? wantF16 src with
        | some sv =>
          let lanes := [l0, l1, l2, l3].take outLanes
          if sv.length == 1 then bind (List.replicate outLanes (sv.getD 0 sUndef))
          else bind (lanes.map fun l => sv.getD l sUndef)
        | none => { st with ok := false }
      | .extractLane src lane =>
        match rdVal? wantF16 src with
        | some sv => bind [sv.getD lane sUndef]
        | none => { st with ok := false }
      | .constructVec e0 e1 e2 e3 count =>
        let es := [e0, e1, e2, e3].take count
        let mapped := es.map (rdVal? wantF16)
        if mapped.all Option.isSome then
          bind (mapped.map fun ov => (ov.getD []).getD 0 sUndef)
        else { st with ok := false }
      | .writeMaskMerge baseId valId mask =>
        match rdVal? wantF16 baseId, rdVal? wantF16 valId with
        | some bv, some vv => bind (symWriteMaskMerge bv vv mask)
        | _, _ => { st with ok := false }
      | .sampleTex sid kind coordId biasOpt ddxOpt ddyOpt proj flip2D _ _ =>
        let optV := fun (o : Option Nat) =>
          match o with
          | none => some none
          | some id => (rdF32? id).map some
        match rdF32? coordId, optV biasOpt, optV ddxOpt, optV ddyOpt with
        | some cv, some bv, some dxv, some dyv =>
          let gradOk :=
            if kind == .grad then
              match cfg.samplers[sid]? with
              | some sd =>
                if sd.fusedTileSlot.isSome || sd.isShadow then true
                else
                  let need := if sd.texType == .cube || sd.texType == .volume then 3 else 2
                  let dxL := ((dxv.getD []).take need).length
                  let dyL := ((dyv.getD []).take need).length
                  dxL > 0 && dxL == dyL
              | none => true
            else true
          if gradOk then bind (symExecIrSample mm cfg inst.ty.scalar sid kind cv bv dxv dyv proj flip2D)
          else { st with ok := false }
        | _, _, _, _ => { st with ok := false }
      | .loadRuntimeUniform src field idx =>
        bind (symLoadRuntimeUniform src field idx)
      | .loadFunctionConstant fcId => bind [.leaf (.funcConst fcId)]
      | .loadVertexStream stream offsetBytes d3dType _ _ =>
        bind (symVertexStreamDecode mm cfg stream offsetBytes d3dType)

def initSymIrState (irSeed : List (Nat × SymV)) : SymIrState :=
  { vals := irSeed, scratchLog := [], outputs := [], discarded := false, ok := true }

def symExecIrBlock (mm : MathMode) (m : IrModule) (irSeed : List (Nat × SymV))
    (insts : List Nat) : SymIrState :=
  insts.foldl (symExecIrInst mm m) (initSymIrState irSeed)

-- ============================================================================
-- Symbolic `AirBlock` Executor
-- ============================================================================

inductive AirTermSym where
  | ret (fields : List SymV)
  | br (targetBb : Nat)
  | condBr (cond : SymS) (thenBb elseBb : Nat)
  | missing
  deriving DecidableEq, Repr, BEq, Inhabited

structure SymAirState where
  vals : List (Nat × SymVal)
  scratchLog : List ScratchWrite
  term : AirTermSym
  discarded : Bool
  ok : Bool
  deriving DecidableEq, Repr, BEq, Inhabited

def symAirLookup? (vals : List (Nat × SymVal)) (id : Nat) : Option SymVal :=
  (vals.find? (fun e => e.1 == id)).map Prod.snd

def symAirSet (vals : List (Nat × SymVal)) (id : Nat) (v : SymVal) : List (Nat × SymVal) :=
  (id, v) :: vals.filter (fun e => e.1 != id)

def symAirConst (consts : Array AirConst) : Nat → Nat → SymV
  | 0, _ => []
  | fuel + 1, cIdx =>
    match consts[cIdx]? with
    | none => []
    | some .cNull => [sI32 0]
    | some (.cUndef lanes) => List.replicate (max 1 lanes) sUndef
    | some (.cInt w isBool) => if isBool then [sBool (w != 0)] else [sI32 w]
    | some (.cF32 b) => [sF32 b]
    | some (.cF16 b) => [sF16 b]
    | some (.cAgg elems) => elems.flatMap (symAirConst consts fuel)

def symAirParam : AirParamRole → SymVal
  | .input iid _ lanes _ => .vec ((List.range lanes).map fun c => .leaf (.input iid c))
  | .tileColor slot => .vec ((List.range 4).map fun c => .leaf (.tileColor slot c))
  | .rawStream s => .ptr (.rawStream s (sI32 0))
  | .vertexId => .vec [.leaf .vertexId]
  | .instanceId => .vec [.leaf .instanceId]
  | .constBuf => .ptr (.constBuf (sI32 0) false)
  | .constBank bi => .ptr (.constBank bi (sI32 0) false)
  | .runtimeUniform src => .ptr (.runtimeUniform src 0)
  | .texture idx d sh hf tt => .ptr (.texture idx d sh hf tt)
  | .sampler idx => .ptr (.sampler idx)

def symAirBinopLane (mm : MathMode) (vlk : Nat → Nat → Nat)
    (inTy : Nat → Option ScalarType) (varTy : Nat → Option ScalarType)
    (opCode : Nat) (fm arcpOnly : Bool) (a b : SymS) : Option SymS :=
  if a = sUndef ∨ b = sUndef then some sUndef
  else
    let ta := symInferScalar inTy varTy a
    let tb := symInferScalar inTy varTy b
    if ta = some .bool ∧ tb = some .bool then
      match opCode with
      | 10 => some (.bin .bAnd a b)
      | 11 => some (.bin .bOr a b)
      | 12 => some (mkBoolXor a b)
      | _ => some sUndef
    else if (ta = some .int32 ∨ ta = some .uint32) ∧ (tb = some .int32 ∨ tb = some .uint32) then
      match opCode with
      | 0 => some (symIbin .add a b)
      | 1 => some (symIbin .sub a b)
      | 2 => some (symIbin .mul a b)
      | 3 => some (symIbin .udiv a b)
      | 7 => some (symIbin .shl a b)
      | 8 => some (symIbin .lshr a b)
      | 9 => some (symIbin .ashr a b)
      | 10 => some (symIbin .and a b)
      | 11 => some (symIbin .or a b)
      | 12 => some (symIbin .xor a b)
      | _ => some sUndef
    else if ta = some .float32 ∧ tb = some .float32 then
      match opCode with
      | 0 => some (.bin (.fbin .add fm) a b)
      | 1 => some (mkFsub fm a b)
      | 2 => some (mkFmul mm fm a b)
      | 4 =>
        if arcpOnly then
          if mm == .fastMath then some (.bin .fdivArcp a b) else none
        else
          some (mkFdiv mm vlk fm a b)
      | _ => some sUndef
    else if ta = some .float16 ∧ tb = some .float16 then
      match opCode with
      | 0 => some (.bin (.fbin16 .add fm) a b)
      | 1 => some (mkFsub16 fm a b)
      | 2 => some (.bin (.fbin16 .mul fm) a b)
      | _ => some sUndef
    else none

def symAirCmp2Lane (inTy : Nat → Option ScalarType) (varTy : Nat → Option ScalarType)
    (predCode : Nat) (a b : SymS) : Option SymS :=
  if a = sUndef ∨ b = sUndef then some sUndef
  else
    match FcmpPred.ofCode? predCode, IcmpPred.ofCode? predCode with
    | some fp, _ =>
      let ta := symInferScalar inTy varTy a
      let tb := symInferScalar inTy varTy b
      if ta = some .float32 ∧ tb = some .float32 then some (.bin (.fcmp fp) a b)
      else if ta = some .float16 ∧ tb = some .float16 then some (.bin (.fcmp16 fp) a b)
      else none
    | _, some ip => some (symIcmp ip a b)
    | _, _ => none

def symAirCastLane (castOp : Nat) (dstScalar : Nat) (s : SymS) : SymS :=
  match CastOp.ofCode? castOp with
  | some .fpToSi => .un .fpToSi s
  | some .uiToFp => .un .uiToFp s
  | some .siToFp => .un .siToFp s
  | some .fpTrunc => .un .fpTrunc s
  | some .fpExt => .un .fpExt s
  | some .bitcast =>
    if dstScalar == 2 || dstScalar == 3 then symBitcastToI32 s
    else if dstScalar == 5 then symBitcastToF32 s
    else s
  | none => s

def isBoolConstSym : SymS → Bool
  | .leaf (.bool _) => true
  | _ => false

def symAirCall (mm : MathMode) (vlk : Nat → Nat → Nat) (fnName : String) (args : List SymVal) : Option (Option SymVal) :=
  if fnName == "air.discard_fragment" then some none
  else if fnName.startsWith "air.fabs" then
    let op := if fnName.endsWith "f16" then SymUnaryOp.fabs16 else .fabs
    some (some (.vec ((args.getD 0 (.vec [])).asVec.map (.un op))))
  else if fnName.startsWith "air.fast_rsqrt" then
    some (some (.vec ((args.getD 0 (.vec [])).asVec.map (mkRsqVlk mm vlk))))
  else if fnName.startsWith "air.fast_sqrt" then
    some (some (.vec ((args.getD 0 (.vec [])).asVec.map mkSqrt)))
  else if fnName.startsWith "air.fast_exp2" then
    some (some (.vec ((args.getD 0 (.vec [])).asVec.map (mkExp2Vlk mm vlk))))
  else if fnName.startsWith "air.fast_log2" then
    some (some (.vec ((args.getD 0 (.vec [])).asVec.map (mkLog2Vlk mm vlk))))
  else if fnName.startsWith "air.fast_fract" then
    some (some (.vec ((args.getD 0 (.vec [])).asVec.map (.un .ffrc))))
  else if fnName.startsWith "air.fast_sin" then
    some (some (.vec ((args.getD 0 (.vec [])).asVec.map (.un .fsin))))
  else if fnName.startsWith "air.fast_cos" then
    some (some (.vec ((args.getD 0 (.vec [])).asVec.map (.un .fcos))))
  else if fnName.startsWith "air.fast_floor" then
    some (some (.vec ((args.getD 0 (.vec [])).asVec.map (.un .ffloor))))
  else if fnName.startsWith "air.fast_round" then
    some (some (.vec ((args.getD 0 (.vec [])).asVec.map mkFround)))
  else if fnName.startsWith "air.saturate" then
    let op := if fnName.endsWith "f16" then SymUnaryOp.fsat16 else .fsat
    some (some (.vec ((args.getD 0 (.vec [])).asVec.map (.un op))))
  else if fnName.startsWith "air.dfdx" then
    some (some (.vec ((args.getD 0 (.vec [])).asVec.map (.un .fddx))))
  else if fnName.startsWith "air.dfdy" then
    some (some (.vec ((args.getD 0 (.vec [])).asVec.map (.un .fddy))))
  else if fnName.startsWith "air.fast_fmin" then
    if fnName.endsWith "f16" then
      some (some (.vec (List.zipWith (.bin .fmin16) (args.getD 0 (.vec [])).asVec (args.getD 1 (.vec [])).asVec)))
    else
      some (some (.vec (List.zipWith (mkFminVlk mm vlk) (args.getD 0 (.vec [])).asVec (args.getD 1 (.vec [])).asVec)))
  else if fnName.startsWith "air.fast_fmax" then
    let op := if fnName.endsWith "f16" then SymBinaryOp.fmax16 else .fmax
    some (some (.vec (List.zipWith (.bin op) (args.getD 0 (.vec [])).asVec (args.getD 1 (.vec [])).asVec)))
  else if fnName.startsWith "air.fma" then
    let fn := if fnName.endsWith "f16" then mkFma16 mm else mkFma mm
    some (some (.vec (symZipWith3 fn (args.getD 0 (.vec [])).asVec
      (args.getD 1 (.vec [])).asVec (args.getD 2 (.vec [])).asVec)))
  else if fnName == "air.dot.v2f32" || fnName == "air.dot.v2f16" then
    let a := (args.getD 0 (.vec [])).asVec; let b := (args.getD 1 (.vec [])).asVec
    some (some (.vec [.dot2 (a.getD 0 sUndef) (a.getD 1 sUndef) (b.getD 0 sUndef) (b.getD 1 sUndef)]))
  else if fnName == "air.dot.v3f32" || fnName == "air.dot.v3f16" then
    let a := (args.getD 0 (.vec [])).asVec; let b := (args.getD 1 (.vec [])).asVec
    some (some (.vec [.dot3 (a.getD 0 sUndef) (a.getD 1 sUndef) (a.getD 2 sUndef)
                            (b.getD 0 sUndef) (b.getD 1 sUndef) (b.getD 2 sUndef)]))
  else if fnName == "air.dot.v4f32" || fnName == "air.dot.v4f16" then
    let a := (args.getD 0 (.vec [])).asVec; let b := (args.getD 1 (.vec [])).asVec
    some (some (.vec [.dot4 (a.getD 0 sUndef) (a.getD 1 sUndef) (a.getD 2 sUndef) (a.getD 3 sUndef)
                            (b.getD 0 sUndef) (b.getD 1 sUndef) (b.getD 2 sUndef) (b.getD 3 sUndef)]))
  else if fnName.startsWith "air.get_width_" then
    match (args.getD 0 (.vec [])).asPtr with
    | some (.texture idx isD _ _ _) => some (some (.vec [.leaf (.texWidth idx isD)]))
    | _ => some (some (.vec [sI32 0]))
  else if fnName.startsWith "air.get_height_" then
    match (args.getD 0 (.vec [])).asPtr with
    | some (.texture idx isD _ _ _) => some (some (.vec [.leaf (.texHeight idx isD)]))
    | _ => some (some (.vec [sI32 0]))
  else if fnName.startsWith "air.sample_" || fnName.startsWith "air.gather_" then
    match (args.getD 0 (.vec [])).asPtr with
    | some (.texture idx isD isSh isHf tt) =>
      if fnName.startsWith "air.gather_" then
        let coord := (args.getD (if isD then 3 else 2) (.vec [])).asVec
        if coord.length ≤ 4 then
          some (some (.agg [(List.range 4).map fun lane =>
            mkSampleSym idx .fetch4 tt isD false false coord none none none lane]))
        else none
      else if isSh then
        let coord := (args.getD 3 (.vec [])).asVec
        let ref := (args.getD 4 (.vec [])).asVec.getD 0 sUndef
        let isLodS := (args.getD 7 (.vec [])).asVec.getD 0 sUndef
        let lodVal := (args.getD 8 (.vec [])).asVec.getD 0 sUndef
        if coord.length ≤ 4 && isBoolConstSym isLodS then
          let isLod := (isLodS == sBool true)
          some (some (.agg [[mkSampleSym idx (if isLod then .lod else .plain) tt true true false
            coord (some lodVal) none none 0 (some ref)]]))
        else none
      else if (fnName.splitOn "_grad").length > 1 then
        let cIdx := if isD then 3 else 2
        let coord := (args.getD cIdx (.vec [])).asVec
        let ddx := (args.getD (cIdx + 1) (.vec [])).asVec
        let ddy := (args.getD (cIdx + 2) (.vec [])).asVec
        if coord.length ≤ 4 && 0 < ddx.length && ddx.length == ddy.length && ddx.length ≤ 3 then
          let res :=
            if isD then [mkSampleSym idx .grad tt true false false coord none (some ddx) (some ddy) 0]
            else (List.range 4).map fun lane =>
              mkSampleSym idx .grad tt false false isHf coord none (some ddx) (some ddy) lane
          some (some (.agg [res]))
        else none
      else
        let cIdx := if isD then 3 else 2
        let coord := (args.getD cIdx (.vec [])).asVec
        let isLodIdx := if tt == TexType.cube then 3 else (if isD then 6 else 5)
        let isLodS := (args.getD isLodIdx (.vec [])).asVec.getD 0 sUndef
        let lodVal := (args.getD (isLodIdx + 1) (.vec [])).asVec.getD 0 sUndef
        if coord.length ≤ 4 && isBoolConstSym isLodS then
          let isLod := (isLodS == sBool true)
          let res :=
            if isD then [mkSampleSym idx (if isLod then .lod else .plain) tt true false false coord (some lodVal) none none 0]
            else (List.range 4).map fun lane =>
              mkSampleSym idx (if isLod then .lod else .plain) tt false false isHf coord (some lodVal) none none lane
          some (some (.agg [res]))
        else none
    | _ => some (some (.agg [[sF32 bitsZeroF32]]))
  else
    none

def setSymAggField (fs : List SymV) (fIdx : Nat) (v : SymV) : List SymV :=
  let padded := if fIdx < fs.length then fs else fs ++ List.replicate (fIdx + 1 - fs.length) []
  padded.set fIdx v

def symExecAirInst (mm : MathMode) (isVs isEntryBlock : Bool) (maxConstIdx : Nat)
    (vlk : Nat → Nat → Nat) (inTy : Nat → Option ScalarType) (varTy : Nat → Option ScalarType)
    (st : SymAirState) (inst : AirInst) : SymAirState :=
  if !st.ok then st
  else match st.term with
  | .ret _ | .br _ | .condBr _ _ _ => st
  | .missing =>
    let bind := fun (v : SymVal) =>
      match inst.result with
      | some rid => { st with vals := symAirSet st.vals rid v }
      | none => st
    match inst.op with
    | .binop code lhs rhs fmf =>
      match symAirLookup? st.vals lhs, symAirLookup? st.vals rhs with
      | some lv, some rv =>
        let fm := (fmf != 0)
        let arcpOnly := (fmf == 16)
        let res := List.zipWith (symAirBinopLane mm vlk inTy varTy code fm arcpOnly) lv.asVec rv.asVec
        if res.all Option.isSome then
          bind (.vec (res.map (fun o => o.getD sUndef)))
        else { st with ok := false }
      | _, _ => { st with ok := false }
    | .cast src castOp dstScalar _ =>
      match symAirLookup? st.vals src with
      | some (.ptr p) => bind (.ptr p)
      | some (.vec sv) => bind (.vec (sv.map (symAirCastLane castOp dstScalar)))
      | some (.agg fs) => bind (.agg fs)
      | none => { st with ok := false }
    | .extractElt vec idx =>
      match symAirLookup? st.vals vec, symAirLookup? st.vals idx with
      | some vv, some iv =>
        match iv.asVec.getD 0 sUndef with
        | .leaf (.i32 i) => bind (.vec [vv.asVec.getD i.toNat sUndef])
        | _ => { st with ok := false }
      | _, _ => { st with ok := false }
    | .insertElt vec elem idx =>
      match symAirLookup? st.vals vec, symAirLookup? st.vals elem, symAirLookup? st.vals idx with
      | some vv, some ev, some iv =>
        match iv.asVec.getD 0 sUndef with
        | .leaf (.i32 i) =>
          bind (.vec (vv.asVec.set i.toNat (ev.asVec.getD 0 sUndef)))
        | _ => { st with ok := false }
      | _, _, _ => { st with ok := false }
    | .shuffleVec v1 v2 maskId =>
      match symAirLookup? st.vals v1, symAirLookup? st.vals v2, symAirLookup? st.vals maskId with
      | some a, some b, some m =>
        if m.asVec.all (fun s => match s with | .leaf (.i32 _) | .leaf .undef => true | _ => false) then
          let combined := a.asVec ++ b.asVec
          bind (.vec (m.asVec.map fun s => match s with
            | .leaf (.i32 w) => combined.getD w.toNat sUndef
            | _ => sUndef))
        else { st with ok := false }
      | _, _, _ => { st with ok := false }
    | .ret aggId =>
      match symAirLookup? st.vals aggId with
      | some av => { st with term := .ret av.asAgg }
      | none => { st with ok := false }
    | .br tgt => { st with term := .br tgt }
    | .condBr condId tBb eBb =>
      match symAirLookup? st.vals condId with
      | some cv => { st with term := .condBr (cv.asVec.getD 0 sUndef) tBb eBb }
      | none => { st with ok := false }
    | .phi _ => { st with ok := false }
    | .alloca sid _ => bind (.ptr (.scratch sid (sI32 0)))
    | .load ptrId isScalar scalarTag =>
      match symAirLookup? st.vals ptrId with
      | some pv =>
        match pv.asPtr with
        | some (.scratch sid idx) =>
          if isScalar then { st with ok := false }
          else
            let ver := st.scratchLog.length
            bind (.vec ((List.range 4).map fun c => .scratchLoad sid ver idx c))
        | some (.constBuf off isSc) =>
          if isSc || isScalar then
            match off with
            | .leaf (.i32 w) =>
              bind (.vec [.constFloat (sI32 (UInt32.ofNat (w.toNat / 4))) (w.toNat % 4)])
            | _ => { st with ok := false }
          else
            bind (.vec ((List.range 4).map fun c => .constFloat off c))
        | some (.constBank bi off isSc) =>
          if isSc || isScalar then
            match off with
            | .leaf (.i32 w) =>
              let reg := (directBankBaseReg isVs (UInt32.ofNat bi)).toNat + w.toNat / 4
              if reg < 4294967296 then
                bind (.vec [.constFloat (sI32 (UInt32.ofNat reg)) (w.toNat % 4)])
              else { st with ok := false }
            | _ => { st with ok := false }
          else
            match off with
            | .leaf (.i32 w) =>
              let reg := (directBankBaseReg isVs (UInt32.ofNat bi)).toNat + w.toNat
              if reg < 4294967296 then
                bind (.vec ((List.range 4).map fun c => .constFloat (sI32 (UInt32.ofNat reg)) c))
              else { st with ok := false }
            | _ => { st with ok := false }
        | some (.constBankDyn idxExpr _ _) =>
          if isScalar then { st with ok := false }
          else bind (.vec ((List.range 4).map fun c => .constFloat idxExpr c))
        | some (.runtimeUniform src f4Idx) =>
          bind (.vec ((List.range 4).map fun c => .leaf (.runtimeUniform src f4Idx c)))
        | some (.funcConst fcId) =>
          bind (.vec [.leaf (.funcConst fcId)])
        | some (.rawStream s byteOff) =>
          if !isScalar then { st with ok := false }
          else bind (.vec [.rawStreamLoad s byteOff scalarTag])
        | _ => { st with ok := false }
      | none => { st with ok := false }
    | .extractVal aggId fIdx =>
      match symAirLookup? st.vals aggId with
      | some av => bind (.vec (av.asAgg.getD fIdx []))
      | none => { st with ok := false }
    | .insertVal aggId elemId fIdx =>
      match symAirLookup? st.vals aggId, symAirLookup? st.vals elemId with
      | some av, some ev =>
        let fs := match av with | .agg l => l | _ => []
        bind (.agg (setSymAggField fs fIdx ev.asVec))
      | _, _ => { st with ok := false }
    | .cmp2 lhs rhs predCode =>
      match symAirLookup? st.vals lhs, symAirLookup? st.vals rhs with
      | some lv, some rv =>
        let res := List.zipWith (symAirCmp2Lane inTy varTy predCode) lv.asVec rv.asVec
        if res.all Option.isSome then
          bind (.vec (res.map (fun o => o.getD sUndef)))
        else { st with ok := false }
      | _, _ => { st with ok := false }
    | .vselect tv fv cv =>
      match symAirLookup? st.vals tv, symAirLookup? st.vals fv, symAirLookup? st.vals cv with
      | some tvVal, some fvVal, some cvVal =>
        let c := cvVal.asVec
        if c.length == 1 then
          let cond := c.getD 0 sUndef
          match tvVal, fvVal with
          | .ptr (.constBank k (.leaf (.i32 0)) false), .ptr (.constBank 0 (.leaf (.i32 0)) false) =>
            match cond with
            | .bin (.icmp .eq) bankExpr (.leaf (.i32 ek)) =>
              if k == 1 && ek.toNat == 1 then bind (.ptr (.constBankChain bankExpr 2))
              else { st with ok := false }
            | _ => { st with ok := false }
          | .ptr (.constBank k (.leaf (.i32 0)) false), .ptr (.constBankChain bankExpr nextBank) =>
            match cond with
            | .bin (.icmp .eq) b2 (.leaf (.i32 ek)) =>
              if b2 = bankExpr && k == nextBank && ek.toNat == k then
                bind (.ptr (.constBankChain bankExpr (nextBank + 1)))
              else { st with ok := false }
            | _ => { st with ok := false }
          | .vec t, .vec f =>
            if t.length == f.length then
              bind (.vec ((List.range t.length).map fun i => symSelectValPowVlk mm vlk cond (t.getD i sUndef) (f.getD i sUndef)))
            else { st with ok := false }
          | _, _ => { st with ok := false }
        else
          bind (.vec (symZipWith3 (symSelectValPowVlk mm vlk) c tvVal.asVec fvVal.asVec))
      | _, _, _ => { st with ok := false }
    | .call fnName argIds producesVal =>
      if fnName == "air.discard_fragment" then
        { st with discarded := true }
      else
        let argOpts := argIds.map (symAirLookup? st.vals)
        if argOpts.all Option.isSome then
          let args := argOpts.map (fun o => o.getD (.vec []))
          match symAirCall mm vlk fnName args with
          | some (some res) => if producesVal then bind res else st
          | some none => { st with discarded := true }
          | none => { st with ok := false }
        else { st with ok := false }
    | .gep basePtr idxVal _ _ =>
      match symAirLookup? st.vals basePtr, symAirLookup? st.vals idxVal with
      | some bp, some iv =>
        let off := iv.asVec.getD 0 sUndef
        match bp.asPtr with
        | some (.scratch sid (.leaf (.i32 _))) => bind (.ptr (.scratch sid off))
        | some (.scratch _ _) => { st with ok := false }
        | some (.constBuf base isSc) => bind (.ptr (.constBuf (symAddOffset base off) isSc))
        | some (.constBank bi base isSc) => bind (.ptr (.constBank bi (symAddOffset base off) isSc))
        | some (.constBankChain bankExpr nextBank) =>
          match bankExpr with
          | .tri .select (.bin (.icmp .ult) idxAbs (.leaf (.i32 32)))
              (.bin (.ibin .lshr) idxA (.leaf (.i32 3)))
              (.bin (.ibin .add) (.bin (.ibin .lshr) idxB (.leaf (.i32 5))) (.leaf (.i32 3))) =>
            if isVs && nextBank == 11 && maxConstIdx < 256 && certI32Le 255 idxAbs &&
               idxAbs = idxA && idxAbs = idxB && off = symLocalExpr mm true idxAbs then
              bind (.ptr (.constBankDyn idxAbs off bankExpr))
            else { st with ok := false }
          | .bin (.ibin .lshr) idxAbs (.leaf (.i32 5)) =>
            if !isVs && maxConstIdx < 256 && certI32Le maxConstIdx idxAbs && nextBank * 32 > maxConstIdx &&
               off = symLocalExpr mm false idxAbs then
              bind (.ptr (.constBankDyn idxAbs off bankExpr))
            else { st with ok := false }
          | _ => { st with ok := false }
        | some (.runtimeUniform src base) =>
          match off with
          | .leaf (.i32 w) => bind (.ptr (.runtimeUniform src (base + w.toNat)))
          | _ => { st with ok := false }
        | some (.rawStream s base) => bind (.ptr (.rawStream s (symAddOffset base off)))
        | some (.constBankDyn _ _ _) => { st with ok := false }
        | some p => bind (.ptr p)
        | none => { st with ok := false }
      | _, _ => { st with ok := false }
    | .store ptrId valId =>
      match symAirLookup? st.vals ptrId, symAirLookup? st.vals valId with
      | some pv, some vv =>
        match pv.asPtr with
        | some (.scratch sid idx) =>
          let sv := vv.asVec
          if sv.length == 4 && sv.all (fun s => decide (s = sUndef ∨ symInferScalar inTy varTy s = some .float32)) then
            if isEntryBlock && st.scratchLog.isEmpty && isZeroF32x4Sym sv then st
            else
              let w : ScratchWrite :=
                { sid := sid, idx := idx
                  v0 := sv.getD 0 sUndef, v1 := sv.getD 1 sUndef
                  v2 := sv.getD 2 sUndef, v3 := sv.getD 3 sUndef }
              { st with scratchLog := w :: st.scratchLog }
          else { st with ok := false }
        | _ => st
      | _, _ => { st with ok := false }

def initAirSeedSymVals (air : AirModule) : List (Nat × SymVal) :=
  let gCount := air.numGlobals
  let fCount := air.numFunctions
  let cBase := gCount + fCount
  let pBase := cBase + air.constants.size
  let gs := (List.range gCount).filterMap fun id =>
    match air.globals[id]? with
    | some (some fcId) => some (id, SymVal.ptr (.funcConst fcId))
    | _ => none
  let cs := (List.range air.constants.size).map fun i =>
    (cBase + i, SymVal.vec (symAirConst air.constants 4 i))
  let ps := (List.range air.params.size).filterMap fun i =>
    match air.params[i]? with
    | some role => some (pBase + i, symAirParam role)
    | none => none
  gs ++ cs ++ ps

def symExecAirBlock (mm : MathMode) (isVs isEntryBlock : Bool) (maxConstIdx : Nat)
    (vlk : Nat → Nat → Nat) (inTy : Nat → Option ScalarType) (varTy : Nat → Option ScalarType)
    (seedVals : List (Nat × SymVal)) (insts : List AirInst) : SymAirState :=
  insts.foldl (symExecAirInst mm isVs isEntryBlock maxConstIdx vlk inTy varTy)
    { vals := seedVals, scratchLog := [], term := .missing, discarded := false, ok := true }

-- ============================================================================
-- Smart-Constructor & Helper Soundness Lemmas
-- ============================================================================

theorem evalSymS_getD_map (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (xs : List SymS) (i : Nat) :
    (evalSymV O mm env irE hist xs).getD i .vUndef =
      evalSymS O mm env irE hist (xs.getD i sUndef) := by
  unfold evalSymV
  induction xs generalizing i with
  | nil => simp [List.getD]; rfl
  | cons x rest ih =>
    cases i with
    | zero => simp [List.getD]
    | succ k => simpa [List.getD] using ih k

theorem evalSymV_length (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal) (v : SymV) :
    (evalSymV O mm env irE hist v).length = v.length := by
  simp [evalSymV]

theorem evalSymS_symBitcastToI32 (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal) (s : SymS) :
    evalSymS O mm env irE hist (symBitcastToI32 s) =
      svalBitcastToI32 (evalSymS O mm env irE hist s) := by
  cases s with
  | leaf l => cases l <;> rfl
  | _ => rfl

theorem evalSymS_symBitcastToF32 (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal) (s : SymS) :
    evalSymS O mm env irE hist (symBitcastToF32 s) =
      svalBitcastToF32 (evalSymS O mm env irE hist s) := by
  cases s with
  | leaf l => cases l <;> rfl
  | _ => rfl

theorem evalSymS_symIbin (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal) (op : IntBinOp) (a b : SymS) :
    evalSymS O mm env irE hist (symIbin op a b) =
      evalSymBinary O mm (.ibin op) (evalSymS O mm env irE hist a) (evalSymS O mm env irE hist b) := by
  cases a with
  | leaf la =>
    cases la <;> try rfl
    cases b with
    | leaf lb => cases lb <;> rfl
    | _ => rfl
  | _ => rfl

theorem evalSymS_symAddOffset_match {α : Type} (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal) (base off : SymS)
    (f : UInt32 → α) (d : α) :
    (match evalSymS O mm env irE hist (symAddOffset base off) with | .vI32 w => f w | _ => d) =
    (match evalSymS O mm env irE hist base, evalSymS O mm env irE hist off with
     | .vI32 bw, .vI32 ow => f (bw + ow)
     | _, _ => d) := by
  unfold symAddOffset
  by_cases h0 : base = sI32 0
  · subst h0
    simp only [↓reduceIte, evalSymS, evalSymLeaf]
    cases evalSymS O mm env irE hist off <;> simp [UInt32.zero_add]
  · simp only [h0, ↓reduceIte, evalSymS_symIbin]
    cases evalSymS O mm env irE hist base <;> cases evalSymS O mm env irE hist off <;> rfl

theorem evalSymS_symIcmp (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal) (p : IcmpPred) (a b : SymS) :
    evalSymS O mm env irE hist (symIcmp p a b) =
      evalSymBinary O mm (.icmp p) (evalSymS O mm env irE hist a) (evalSymS O mm env irE hist b) := by
  cases a with
  | leaf la =>
    cases la <;> try rfl
    cases b with
    | leaf lb => cases lb <;> rfl
    | _ => rfl
  | _ => rfl

theorem evalSymS_symSelectVal (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal) (cond tv fv : SymS) :
    evalSymS O mm env irE hist (symSelectVal mm cond tv fv) =
      evalSymTernary O mm .select (evalSymS O mm env irE hist cond)
        (evalSymS O mm env irE hist tv) (evalSymS O mm env irE hist fv) := by
  cases cond with
  | leaf l =>
    cases l with
    | bool b => cases b <;> rfl
    | _ => simp [symSelectVal, evalSymS_mkSelect, evalSymS]
  | _ => simp [symSelectVal, evalSymS_mkSelect, evalSymS]

theorem evalSymS_symClampI32 (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (val : SymS) (lo hi : UInt32) (w : UInt32)
    (hw : evalSymS O mm env irE hist val = .vI32 w) :
    evalSymS O mm env irE hist (symClampI32 mm val (sI32 lo) (sI32 hi)) =
      .vI32 (clampI32Range w lo hi) := by
  unfold symClampI32 clampI32Range
  simp only [evalSymS_symSelectVal, evalSymS_symIcmp, hw, evalSymS, evalSymLeaf, evalSymBinary]
  cases evalIcmp .slt w lo
  · simp only [evalSymTernary, Bool.false_eq_true, ↓reduceIte]
    cases evalIcmp .sgt w hi <;> simp only [Bool.false_eq_true, ↓reduceIte]
  · simp only [evalSymTernary, ↓reduceIte]
    cases evalIcmp .sgt lo hi <;> simp only [Bool.false_eq_true, ↓reduceIte]

theorem evalSymS_vsDirectBank_roundtrip (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (idxAbs : SymS) (w : UInt32) (hw : evalSymS O mm env irE hist idxAbs = .vI32 w)
    (hbound : w.toNat < 256) :
    evalSymS O mm env irE hist (symBankExpr mm true idxAbs) = .vI32 (vsDirectBankForReg w) ∧
    evalSymS O mm env irE hist (symLocalExpr mm true idxAbs) = .vI32 (vsDirectBankLocalOffset w) ∧
    (vsDirectBankBaseReg (vsDirectBankForReg w)).toNat + (vsDirectBankLocalOffset w).toNat = w.toNat ∧
    (vsDirectBankForReg w).toNat < 11 := by
  have hbank : evalSymS O mm env irE hist (symBankExpr mm true idxAbs) = .vI32 (vsDirectBankForReg w) := by
    unfold symBankExpr vsDirectBankForReg
    simp only [↓reduceIte, evalSymS_symSelectVal, evalSymS_symIcmp, evalSymS_symIbin,
               hw, evalSymS, evalSymLeaf, evalSymBinary, evalIntBinOp]
    by_cases hlt : w < 32
    · have hult : evalIcmp .ult w 32 = true := decide_eq_true hlt
      simp [hlt, hult, evalSymTernary]
    · have hult : evalIcmp .ult w 32 = false := decide_eq_false hlt
      simp [hlt, hult, evalSymTernary]
  have hloc : evalSymS O mm env irE hist (symLocalExpr mm true idxAbs) = .vI32 (vsDirectBankLocalOffset w) := by
    unfold symLocalExpr vsDirectBankLocalOffset
    simp only [↓reduceIte, evalSymS_symSelectVal, evalSymS_symIcmp, evalSymS_symIbin,
               hw, evalSymS, evalSymLeaf, evalSymBinary, evalIntBinOp]
    by_cases hlt : w < 32
    · have hult : evalIcmp .ult w 32 = true := decide_eq_true hlt
      simp [hlt, hult, evalSymTernary]
    · have hult : evalIcmp .ult w 32 = false := decide_eq_false hlt
      simp [hlt, hult, evalSymTernary]
  have hrt := vsDirectBank_bitvec_roundtrip w hbound
  have hsum : (vsDirectBankBaseReg (vsDirectBankForReg w)).toNat +
              (vsDirectBankLocalOffset w).toNat = w.toNat := by
    have hlt11 := vsDirectBankForReg_lt_11 w hbound
    have hnoOv : (vsDirectBankBaseReg (vsDirectBankForReg w)).toNat +
                 (vsDirectBankLocalOffset w).toNat < 4294967296 := by
      have hbaseLt : (vsDirectBankBaseReg (vsDirectBankForReg w)).toNat ≤ 224 := by
        unfold vsDirectBankBaseReg
        split
        · simp only [UInt32.toNat_mul]
          change (vsDirectBankForReg w).toNat * 8 % 4294967296 ≤ 224
          omega
        · rename_i hge
          have hge4 : 4 ≤ (vsDirectBankForReg w).toNat := by
            have : ¬((vsDirectBankForReg w).toNat < 4) := hge
            omega
          simp only [UInt32.toNat_mul, UInt32.toNat_sub]
          change ((4294967296 - 3 + (vsDirectBankForReg w).toNat) % 4294967296) * 32 % 4294967296 ≤ 224
          omega
      have hlocLt : (vsDirectBankLocalOffset w).toNat < 32 := by
        unfold vsDirectBankLocalOffset
        split
        · simp only [UInt32.toNat_and]
          change w.toNat &&& 7 < 32
          rw [Nat.and_two_pow_sub_one_eq_mod w.toNat 3]; omega
        · simp only [UInt32.toNat_and]
          change w.toNat &&& 31 < 32
          rw [Nat.and_two_pow_sub_one_eq_mod w.toNat 5]; omega
      omega
    have := congrArg UInt32.toNat hrt
    rw [UInt32.toNat_add, Nat.mod_eq_of_lt hnoOv] at this
    exact this
  exact ⟨hbank, hloc, hsum, vsDirectBankForReg_lt_11 w hbound⟩

theorem evalSymS_psDirectBank_roundtrip (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (idxAbs : SymS) (w : UInt32) (hw : evalSymS O mm env irE hist idxAbs = .vI32 w)
    (hbound : w.toNat < 256) :
    evalSymS O mm env irE hist (symBankExpr mm false idxAbs) = .vI32 (w >>> 5) ∧
    evalSymS O mm env irE hist (symLocalExpr mm false idxAbs) = .vI32 (w &&& 31) ∧
    ((w >>> 5) * 32).toNat + (w &&& 31).toNat = w.toNat := by
  have hbank : evalSymS O mm env irE hist (symBankExpr mm false idxAbs) = .vI32 (w >>> 5) := by
    unfold symBankExpr
    simp [evalSymS_symIbin, hw, evalSymS, evalSymLeaf, evalSymBinary, evalIntBinOp]
  have hloc : evalSymS O mm env irE hist (symLocalExpr mm false idxAbs) = .vI32 (w &&& 31) := by
    unfold symLocalExpr
    simp [evalSymS_symIbin, hw, evalSymS, evalSymLeaf, evalSymBinary, evalIntBinOp]
  have hrt := psDirectBank_bitvec_roundtrip w hbound
  have hsum : ((w >>> 5) * 32).toNat + (w &&& 31).toNat = w.toNat := by
    have hnoOv : ((w >>> 5) * 32).toNat + (w &&& 31).toNat < 4294967296 := by
      simp only [UInt32.toNat_mul, UInt32.toNat_shiftRight, UInt32.toNat_and]
      change (w.toNat >>> 5) * 32 % 4294967296 + (w.toNat &&& 31) < 4294967296
      rw [Nat.shiftRight_eq_div_pow, Nat.and_two_pow_sub_one_eq_mod w.toNat 5]
      omega
    have := congrArg UInt32.toNat hrt
    rw [UInt32.toNat_add, Nat.mod_eq_of_lt hnoOv] at this
    exact this
  exact ⟨hbank, hloc, hsum⟩

theorem zeroScratch_store_id (sc0 : Nat → Nat → VecVal)
    (hz : ∀ sid idx, sc0 sid idx = [.vF32 bitsZeroF32, .vF32 bitsZeroF32, .vF32 bitsZeroF32, .vF32 bitsZeroF32])
    (sid idx : Nat) :
    setScratch sc0 sid idx [.vF32 bitsZeroF32, .vF32 bitsZeroF32, .vF32 bitsZeroF32, .vF32 bitsZeroF32] = sc0 := by
  funext s i
  unfold setScratch
  split
  · exact (hz s i).symm
  · rfl

theorem evalSymS_symExtractU32 (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal) (v : SymV) (lane : Nat) :
    evalSymS O mm env irE hist (symExtractU32 v lane) =
      svalBitcastToI32 ((evalSymV O mm env irE hist v).getD lane .vUndef) := by
  unfold symExtractU32
  rw [evalSymS_symBitcastToI32, evalSymS_getD_map]

theorem evalSymS_symRawStreamBase (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal) (cfg : IrModuleCfg) (stream : Nat)
    (hwt : ∀ slot lane, lane < 4 →
      ∃ w, svalBitcastToI32 ((env.runtimeUniform .drawVolatile slot).getD lane .vUndef) = .vI32 w) :
    evalSymS O mm env irE hist (symRawStreamBase mm cfg stream) =
      .vI32 (evalRawStreamBase cfg env stream) := by
  unfold symRawStreamBase evalRawStreamBase
  have hdv : ∀ slot lane, lane < 4 →
      evalSymS O mm env irE hist (symExtractU32 ((List.range 4).map fun c =>
        .leaf (.runtimeUniform .drawVolatile slot c)) lane) =
      .vI32 (extractU32FromVec (env.runtimeUniform .drawVolatile slot) lane) := by
    intro slot lane hlt
    rw [evalSymS_symExtractU32]
    unfold extractU32FromVec
    have hmap : evalSymV O mm env irE hist ((List.range 4).map fun c =>
        SymS.leaf (.runtimeUniform .drawVolatile slot c)) =
        (List.range 4).map fun c => (env.runtimeUniform .drawVolatile slot).getD c .vUndef := by
      simp [evalSymV, List.map_map, Function.comp_def, evalSymS, evalSymLeaf]
    have hget : (((List.range 4).map fun c => (env.runtimeUniform .drawVolatile slot).getD c .vUndef).getD
                  lane .vUndef) = (env.runtimeUniform .drawVolatile slot).getD lane .vUndef := by
      simp only [List.getD, List.getElem?_map, List.getElem?_range hlt, Option.map_some, Option.getD_some]
    rw [hmap, hget]
    rcases hwt slot lane hlt with ⟨w, hw⟩
    rw [hw]
  have h00 := hdv 0 0 (by omega)
  have h01 := hdv 0 1 (by omega)
  have h02 := hdv 0 2 (by omega)
  by_cases hstr : (stream == 0) = true
  · simp only [hstr, ↓reduceIte, evalSymS_symSelectVal, evalSymS_symIcmp, evalSymS_symIbin,
               h00, h01, h02, evalSymS, evalSymLeaf, evalSymBinary, evalIntBinOp]
    cases hne : evalIcmp .ne (extractU32FromVec (env.runtimeUniform .drawVolatile 0) 2) 0 <;>
    cases hslt : evalIcmp .slt (env.vertexId + extractU32FromVec (env.runtimeUniform .drawVolatile 0) 0) 0 <;>
      simp [evalSymTernary]
    all_goals simp [evalIcmp] at hne; simp [hne]
  · have hdiv := hdv (1 + (stream >>> 2)) (stream &&& 3) (by
      rw [Nat.and_two_pow_sub_one_eq_mod stream 2]; omega)
    simp only [hstr, Bool.false_eq_true, ↓reduceIte, evalSymS_symSelectVal, evalSymS_symIcmp,
               evalSymS_symIbin, h00, hdiv, evalSymS, evalSymLeaf, evalSymBinary, evalIntBinOp]
    cases hslt : evalIcmp .slt (env.vertexId + extractU32FromVec (env.runtimeUniform .drawVolatile 0) 0) 0 <;>
    cases hdvNe : evalIcmp .ne (extractU32FromVec (env.runtimeUniform .drawVolatile (1 + (stream >>> 2))) (stream &&& 3)) 0 <;>
      simp [evalSymTernary]
    all_goals simp [evalIcmp] at hdvNe; simp [hdvNe]

theorem evalSymV_symApplyDefOverlays (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (defs : List (Nat × F32Bits × F32Bits × F32Bits × F32Bits))
    (effSym : SymS) (effIdx : UInt32) (baseSym : SymV) (baseVal : VecVal)
    (hEff : evalSymS O mm env irE hist effSym = .vI32 effIdx)
    (hBase : evalSymV O mm env irE hist baseSym = baseVal)
    (hLen : baseVal.length = 4) :
    evalSymV O mm env irE hist (symApplyDefOverlays mm defs effSym baseSym) =
      applyDefFloatOverlays defs effIdx baseVal := by
  induction defs generalizing baseSym baseVal with
  | nil => simpa [symApplyDefOverlays, applyDefFloatOverlays] using hBase
  | cons entry rest ih =>
    rcases entry with ⟨k, x, y, z, w⟩
    simp only [symApplyDefOverlays, applyDefFloatOverlays, List.foldl_cons]
    apply ih
    · cases hcmp : evalIcmp .eq effIdx (UInt32.ofNat k)
      · have hmap : evalSymV O mm env irE hist
            ((List.range 4).map fun c =>
              symSelectVal mm (symIcmp .eq effSym (sI32 (UInt32.ofNat k)))
                ([sF32 x, sF32 y, sF32 z, sF32 w].getD c sUndef)
                (baseSym.getD c sUndef)) =
            (List.range 4).map fun c => baseVal.getD c .vUndef := by
          unfold evalSymV
          rw [List.map_map]
          apply List.map_congr_left
          intro c _
          simp only [Function.comp_def, evalSymS_symSelectVal, evalSymS_symIcmp, hEff,
                     evalSymS, evalSymLeaf, evalSymBinary, hcmp, evalSymTernary,
                     ← evalSymS_getD_map, hBase]
        simp only [Bool.false_eq_true, ↓reduceIte, hmap]
        apply List.ext_getElem
        · simp [hLen]
        · intro i h1 h2
          simp only [List.getElem_map, List.getElem_range, List.getD, List.getElem?_eq_getElem h2,
                     Option.getD_some]
      · have hmap : evalSymV O mm env irE hist
            ((List.range 4).map fun c =>
              symSelectVal mm (symIcmp .eq effSym (sI32 (UInt32.ofNat k)))
                ([sF32 x, sF32 y, sF32 z, sF32 w].getD c sUndef)
                (baseSym.getD c sUndef)) =
            [SVal.vF32 x, SVal.vF32 y, SVal.vF32 z, SVal.vF32 w] := by
          rw [show List.range 4 = [0, 1, 2, 3] by decide]
          simp only [List.map_cons, List.map_nil, evalSymV, evalSymS_symSelectVal,
                     evalSymS_symIcmp, hEff, evalSymS, evalSymLeaf, evalSymBinary,
                     hcmp, evalSymTernary, List.getD]
          rfl
        simp only [↓reduceIte, hmap]
    · cases evalIcmp .eq effIdx (UInt32.ofNat k) <;> simp [hLen]

theorem evalSymV_symLoadInput (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal) (cfg : IrModuleCfg) (iid : Nat)
    (hEnv : envWellTyped O cfg env)
    (hInLen : ∀ info, cfg.inputs[iid]? = some info → (env.inputVal iid).length = info.ty.lanes) :
    evalSymV O mm env irE hist (symLoadInput mm cfg iid) =
      evalIrLoadInput O mm cfg env iid := by
  have hFace := hEnv.2.2.2.2.2.2.2.2.2.2.1
  have hD3d4 := hEnv.2.2.2.2.2.2.2.2.2.2.2.1
  unfold symLoadInput evalIrLoadInput
  cases hi : cfg.inputs[iid]? with
  | none => rfl
  | some info =>
    dsimp only
    by_cases hraw : cfg.isRawBufferPull = true
    · simp only [hraw, ↓reduceIte]
      by_cases hreg : (info.regIdx == 0) = true
      · simp only [hreg, ↓reduceIte]
        rw [show List.range 4 = [0, 1, 2, 3] by decide]
        simp only [evalSymV, List.map_cons, List.map_nil, evalSymS_symSelectVal,
                   evalSymS_symIcmp, evalSymS_symIbin, evalSymS, evalSymLeaf, evalSymBinary,
                   evalIntBinOp, show (3 : UInt32) ≠ 0 by decide, beq_iff_eq, ↓reduceIte, List.getD]
        by_cases hr0 : (env.vertexId - env.vertexId / 3 * 3) = 0
        · simp [hr0, evalIcmp, evalSymTernary, evalSymS, evalSymLeaf]
        · have hne0 : (env.vertexId - env.vertexId / 3 * 3 == 0) = false := beq_false_of_ne hr0
          by_cases hr1 : (env.vertexId - env.vertexId / 3 * 3) = 1
          · simp [hr1, evalIcmp, evalSymTernary, evalSymS, evalSymLeaf]
          · have hne1 : (env.vertexId - env.vertexId / 3 * 3 == 1) = false := beq_false_of_ne hr1
            simp [hr0, hr1, hne0, hne1, evalIcmp, evalSymTernary, evalSymS, evalSymLeaf]
      · simp only [hreg, Bool.false_eq_true, ↓reduceIte]; rfl
    · simp only [hraw, Bool.false_eq_true, ↓reduceIte]
      by_cases hvs : cfg.isVs = true
      · simp only [hvs, Bool.not_true, Bool.false_eq_true, ↓reduceIte]
        have hidVec : evalSymV O mm env irE hist ((List.range info.ty.lanes).map fun c => .leaf (.input iid c)) =
            env.inputVal iid := by
          have hlen := hInLen info hi
          simp only [evalSymV, List.map_map, Function.comp_def, evalSymS, evalSymLeaf]
          apply List.ext_getElem
          · simp [hlen]
          · intro i h1 h2
            simp only [List.getElem_map, List.getElem_range, List.getD, List.getElem?_eq_getElem h2, Option.getD_some]
        cases hdt : info.d3dType with
        | none => exact hidVec
        | some dt =>
          match dt with
          | 5 =>
            have h4 := hD3d4 iid info hi (by simp [hvs]) (by simp [hdt])
            simp only [evalSymV, List.map_map, Function.comp_def, evalSymS, evalSymLeaf, evalSymUnary]
            apply List.ext_getElem
            · simp [h4]
            · intro i h1 h2
              have h2' : i < (env.inputVal iid).length := by simpa using h2
              simp only [List.getElem_map, List.getElem_range, List.getD, List.getElem?_eq_getElem h2', Option.getD_some]
              cases (env.inputVal iid)[i]'h2' <;> rfl
          | 7 =>
            have h4 := hD3d4 iid info hi (by simp [hvs]) (by simp [hdt])
            simp only [evalSymV, List.map_map, Function.comp_def, evalSymS, evalSymLeaf, evalSymUnary]
            apply List.ext_getElem
            · simp [h4]
            · intro i h1 h2
              have h2' : i < (env.inputVal iid).length := by simpa using h2
              simp only [List.getElem_map, List.getElem_range, List.getD, List.getElem?_eq_getElem h2', Option.getD_some]
              cases (env.inputVal iid)[i]'h2' <;> rfl
          | 13 =>
            simp only [evalSymV, List.map_cons, List.map_nil, evalSymS, evalSymLeaf,
                       evalSymUnary, evalSymS_symIbin, evalSymBinary, evalIntBinOp]
            cases (env.inputVal iid).getD 0 .vUndef <;> rfl
          | 16 =>
            have h4 := hD3d4 iid info hi (by simp [hvs]) (by simp [hdt])
            simp only [evalSymV, List.map_map, Function.comp_def, evalSymS, evalSymLeaf, evalSymUnary]
            apply List.ext_getElem
            · simp [h4]
            · intro i h1 h2
              have h2' : i < (env.inputVal iid).length := by simpa using h2
              simp only [List.getElem_map, List.getElem_range, List.getD, List.getElem?_eq_getElem h2', Option.getD_some]
              cases (env.inputVal iid)[i]'h2' <;> rfl
          | 6 =>
            simp only [evalSymV, List.map_cons, List.map_nil, evalSymS, evalSymLeaf, evalSymUnary]
            cases (env.inputVal iid).getD 0 .vUndef <;> cases (env.inputVal iid).getD 1 .vUndef <;> rfl
          | 15 =>
            simp only [evalSymV, List.map_cons, List.map_nil, evalSymS, evalSymLeaf, evalSymUnary]
            cases (env.inputVal iid).getD 0 .vUndef <;> cases (env.inputVal iid).getD 1 .vUndef <;> rfl
          | 14 => rfl
          | 0 | 1 | 2 | 3 | 4 | 8 | 9 | 10 | 11 | 12 | _ + 17 => exact hidVec
      · have hvsF : cfg.isVs = false := Bool.eq_false_iff.mpr hvs
        simp only [hvsF, Bool.not_false, ↓reduceIte]
        have hidVec : evalSymV O mm env irE hist ((List.range info.ty.lanes).map fun c => .leaf (.input iid c)) =
            env.inputVal iid := by
          have hlen := hInLen info hi
          simp only [evalSymV, List.map_map, Function.comp_def, evalSymS, evalSymLeaf]
          apply List.ext_getElem
          · simp [hlen]
          · intro i h1 h2
            simp only [List.getElem_map, List.getElem_range, List.getD, List.getElem?_eq_getElem h2, Option.getD_some]
        match hkt : info.kindTag with
        | 6 => rfl
        | 7 => rfl
        | 8 => rfl
        | 1 =>
          simp only [evalSymV, List.map_cons, List.map_nil, evalSymS, evalSymLeaf, evalSymBinary, evalIrBinaryLane]
          cases (env.inputVal iid).getD 0 .vUndef <;>
          cases (env.inputVal iid).getD 1 .vUndef <;>
          cases (env.inputVal iid).getD 2 .vUndef <;>
          cases (env.inputVal iid).getD 3 .vUndef <;> rfl
        | 2 =>
          rcases hFace iid info hi (by simp [hvsF]) (by simp [hkt]) with ⟨bv, hbv⟩
          have h0 : (env.inputVal iid)[0]? = some (.vBool bv) := by
            cases hv : (env.inputVal iid)[0]? <;> simp [List.getD, hv] at hbv ⊢
            exact hbv
          rw [show List.range 4 = [0, 1, 2, 3] by decide]
          cases bv <;> simp [evalSymV, evalSymS_symSelectVal, evalSymS, evalSymLeaf,
                              scalarBool, h0, evalSymTernary, List.getD]
        | 5 =>
          by_cases hl4 : (info.ty.lanes == 4) = true
          · simp [hl4, evalSymV, evalSymS, evalSymLeaf]
          · simpa [hl4] using hidVec
        | 0 | 3 | 4 | _ + 9 => exact hidVec

theorem evalSymV_symAirConst (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal) (consts : Array AirConst) :
    ∀ (fuel cIdx : Nat),
      evalSymV O mm env irE hist (symAirConst consts fuel cIdx) = evalAirConst consts fuel cIdx
  | 0, _ => rfl
  | fuel + 1, cIdx => by
    unfold symAirConst evalAirConst
    cases hc : consts[cIdx]? with
    | none => rfl
    | some c =>
      cases c with
      | cNull => rfl
      | cUndef lanes => simp [evalSymV, evalSymS, evalSymLeaf]
      | cInt w isBool => cases isBool <;> rfl
      | cF32 b => rfl
      | cF16 b => rfl
      | cAgg elems =>
        clear hc
        dsimp only
        induction elems with
        | nil => rfl
        | cons e rest ih =>
          simp only [List.flatMap_cons, evalSymV, List.map_append]
          rw [show List.map (evalSymS O mm env irE hist) (symAirConst consts fuel e) =
                evalAirConst consts fuel e from evalSymV_symAirConst O mm env irE hist consts fuel e]
          exact congrArg (evalAirConst consts fuel e ++ ·) ih

theorem evalSymVal_symAirParam (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal) (role : AirParamRole)
    (hInLen : ∀ iid kt lanes dt, role = .input iid kt lanes dt → (env.inputVal iid).length = lanes)
    (hTile : ∀ slot, role = .tileColor slot → (env.tileColor slot).length = 4) :
    evalSymVal O mm env irE hist (symAirParam role) = evalAirParam env role := by
  cases role with
  | input iid kindTag lanes d3d =>
    have hl := hInLen iid kindTag lanes d3d rfl
    simp only [symAirParam, evalSymVal, evalAirParam, evalSymV, List.map_map,
               Function.comp_def, evalSymS, evalSymLeaf]
    congr 1
    apply List.ext_getElem
    · simp [hl]
    · intro i h1 h2
      simp only [List.getElem_map, List.getElem_range, List.getD, List.getElem?_eq_getElem h2, Option.getD_some]
  | tileColor slot =>
    have hl := hTile slot rfl
    simp only [symAirParam, evalSymVal, evalAirParam, evalSymV, List.map_map,
               Function.comp_def, evalSymS, evalSymLeaf]
    congr 1
    apply List.ext_getElem
    · simp [hl]
    · intro i h1 h2
      simp only [List.getElem_map, List.getElem_range, List.getD, List.getElem?_eq_getElem h2, Option.getD_some]
  | _ => rfl

-- ============================================================================
-- Helper Soundness Lemmas for Lookup, History, IR & AIR Steps
-- ============================================================================

private theorem find?_filter_ne {α : Type} (vals : List (Nat × α)) (k j : Nat) (hne : j ≠ k) :
    (vals.filter (fun e => e.1 != k)).find? (fun e => e.1 == j) =
      vals.find? (fun e => e.1 == j) := by
  induction vals with
  | nil => rfl
  | cons p rest ih =>
    by_cases hpk : p.1 = k
    · have hkj : (k == j) = false := beq_false_of_ne (Ne.symm hne)
      simp only [List.filter_cons, hpk, bne_self_eq_false, Bool.false_eq_true, ↓reduceIte,
                 List.find?_cons, hkj]
      exact ih
    · have hpk' : (p.1 != k) = true := bne_iff_ne.mpr hpk
      simp only [List.filter_cons, hpk', ↓reduceIte, List.find?_cons]
      cases (p.1 == j)
      · exact ih
      · rfl

theorem symIrLookup_set_self (vals : List (Nat × SymV)) (k : Nat) (v : SymV) :
    symIrLookup (symIrSet vals k v) k = some v := by
  simp [symIrLookup, symIrSet]

theorem symIrLookup_set_ne (vals : List (Nat × SymV)) (k j : Nat) (v : SymV) (hne : j ≠ k) :
    symIrLookup (symIrSet vals k v) j = symIrLookup vals j := by
  unfold symIrLookup symIrSet
  have hkj : (k == j) = false := beq_false_of_ne (Ne.symm hne)
  rw [List.find?_cons]
  simp only [hkj]
  exact congrArg (Option.map Prod.snd) (find?_filter_ne vals k j hne)

theorem symAirLookup_set_self (vals : List (Nat × SymVal)) (k : Nat) (v : SymVal) :
    symAirLookup? (symAirSet vals k v) k = some v := by
  simp [symAirLookup?, symAirSet]

theorem symAirLookup_set_ne (vals : List (Nat × SymVal)) (k j : Nat) (v : SymVal) (hne : j ≠ k) :
    symAirLookup? (symAirSet vals k v) j = symAirLookup? vals j := by
  unfold symAirLookup? symAirSet
  have hkj : (k == j) = false := beq_false_of_ne (Ne.symm hne)
  rw [List.find?_cons]
  simp only [hkj]
  exact congrArg (Option.map Prod.snd) (find?_filter_ne vals k j hne)

theorem evalSymS_symInferScalar (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (cfg : IrModuleCfg) (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (inTy : Nat → Option ScalarType) (varTy : Nat → Option ScalarType)
    (hEnv : envWellTyped O cfg env)
    (hInTy : ∀ iid t, inTy iid = some t → ∃ info, cfg.inputs[iid]? = some info ∧ t = irInputInfoScalar cfg.isVs info)
    (hVarTy : ∀ id lane, match varTy id with | some t => svalHasScalar t ((irE id).getD lane .vUndef) | none => True)
    (hScTy : ∀ sid ver idx lane, svalHasScalar .float32 ((hist sid ver idx).getD lane .vUndef)) :
    ∀ (s : SymS) (t : ScalarType),
      symInferScalar inTy varTy s = some t →
      svalHasScalar t (evalSymS O mm env irE hist s) := by
  rcases hEnv with ⟨hRuLen, hRuF32, _, _, hCfLen, hCfF32, hCiI32, hTcLen, hTcF32, hVsTy, _, _, hInTyOk, _, _, hSmpTy⟩
  intro s
  induction s with
  | leaf l =>
    intro t ht
    cases l with
    | undef => simp [evalSymS, evalSymLeaf, svalHasScalar]
    | bool _ => cases ht; simp [evalSymS, evalSymLeaf, svalHasScalar]
    | i32 _ => cases ht; simp [evalSymS, evalSymLeaf, svalHasScalar]
    | f32 _ => cases ht; simp [evalSymS, evalSymLeaf, svalHasScalar]
    | f16 _ => cases ht; simp [evalSymS, evalSymLeaf, svalHasScalar]
    | var id lane =>
      simp only [symInferScalar] at ht
      have h := hVarTy id lane
      rw [ht] at h; exact h
    | input iid lane =>
      simp only [symInferScalar] at ht
      rcases hInTy iid t ht with ⟨info, hinfo, rfl⟩
      exact hInTyOk iid info hinfo lane
    | tileColor slot lane =>
      cases ht
      by_cases hl : lane < 4
      · exact hTcF32 slot lane hl
      · have hNone : (env.tileColor slot)[lane]? = none :=
          List.getElem?_eq_none (by have := hTcLen slot; omega)
        simp [evalSymS, evalSymLeaf, List.getD, hNone, svalHasScalar]
    | vertexId => cases ht; simp [evalSymS, evalSymLeaf, svalHasScalar]
    | instanceId => cases ht; simp [evalSymS, evalSymLeaf, svalHasScalar]
    | funcConst _ => cases ht; simp [evalSymS, evalSymLeaf, svalHasScalar]
    | constInt idx lane => cases ht; exact hCiI32 idx lane
    | runtimeUniform src slot lane =>
      cases ht
      by_cases hl : lane < 4
      · exact hRuF32 src slot lane hl
      · have hNone : (env.runtimeUniform src slot)[lane]? = none :=
          List.getElem?_eq_none (by have := hRuLen src slot; omega)
        simp [evalSymS, evalSymLeaf, List.getD, hNone, svalHasScalar]
    | texWidth _ _ => cases ht; simp [evalSymS, evalSymLeaf, svalHasScalar]
    | texHeight _ _ => cases ht; simp [evalSymS, evalSymLeaf, svalHasScalar]
  | un op a =>
    intro t ht
    cases op <;> simp only [symInferScalar, SymS.inferScalar, Option.some.injEq] at ht <;> subst ht <;>
    · simp only [evalSymS, evalSymUnary]
      cases evalSymS O mm env irE hist a <;> simp [svalHasScalar, svalBitcastToI32, svalBitcastToF32]
  | bin op a b =>
    intro t ht
    cases op with
    | fbin fop fm =>
      simp only [symInferScalar, SymS.inferScalar, Option.some.injEq] at ht; subst ht
      simp only [evalSymS, evalSymBinary]
      cases evalSymS O mm env irE hist a <;> cases evalSymS O mm env irE hist b <;> simp [svalHasScalar]
    | fbin16 fop fm =>
      simp only [symInferScalar, SymS.inferScalar, Option.some.injEq] at ht; subst ht
      simp only [evalSymS, evalSymBinary]
      cases evalSymS O mm env irE hist a <;> cases evalSymS O mm env irE hist b <;> simp [svalHasScalar]
    | fdivArcp =>
      simp only [symInferScalar, SymS.inferScalar, Option.some.injEq] at ht; subst ht
      simp only [evalSymS, evalSymBinary]
      cases evalSymS O mm env irE hist a <;> cases evalSymS O mm env irE hist b <;> simp [svalHasScalar]
    | fmin | fmax | slt | sge | fmin16 | fmax16 | slt16 | sge16 =>
      simp only [symInferScalar, SymS.inferScalar, Option.some.injEq] at ht; subst ht
      simp only [evalSymS, evalSymBinary]
      cases evalSymS O mm env irE hist a <;> cases evalSymS O mm env irE hist b <;> simp [svalHasScalar]
    | pow =>
      simp only [symInferScalar, SymS.inferScalar, Option.some.injEq] at ht; subst ht
      simp only [evalSymS, evalSymBinary]
      cases evalSymS O mm env irE hist b with
      | vF32 y =>
        by_cases h0 : O.fcmp .oeq y bitsZeroF32 = true
        · simp [h0, svalHasScalar]
        · simp only [h0, Bool.false_eq_true, ↓reduceIte]
          cases evalSymS O mm env irE hist a <;> simp [svalHasScalar]
      | _ => simp [svalHasScalar]
    | fcmp _ | fcmp16 _ | icmp _ | bAnd | bOr | bXor =>
      simp only [symInferScalar, SymS.inferScalar, Option.some.injEq] at ht; subst ht
      simp only [evalSymS, evalSymBinary]
      cases evalSymS O mm env irE hist a <;> cases evalSymS O mm env irE hist b <;> simp [svalHasScalar]
    | ibin _ =>
      simp only [symInferScalar, SymS.inferScalar, Option.some.injEq] at ht; subst ht
      simp only [evalSymS, evalSymBinary]
      cases evalSymS O mm env irE hist a <;> cases evalSymS O mm env irE hist b <;> simp [svalHasScalar]
  | tri op a b c _ ihb ihc =>
    intro t ht
    cases op with
    | fma | lrp | fma16 | lrp16 =>
      simp only [symInferScalar, SymS.inferScalar, Option.some.injEq] at ht; subst ht
      simp only [evalSymS, evalSymTernary]
      cases evalSymS O mm env irE hist a <;> cases evalSymS O mm env irE hist b <;>
        cases evalSymS O mm env irE hist c <;> simp [svalHasScalar]
    | cmp16 =>
      simp only [symInferScalar] at ht
      simp only [evalSymS, evalSymTernary]
      cases evalSymS O mm env irE hist a <;> try simp [svalHasScalar]
      rename_i av
      cases hbTy : symInferScalar inTy varTy b <;> cases hcTy : symInferScalar inTy varTy c <;>
        simp only [hbTy, hcTy] at ht
      · simp at ht
      · split at ht
        · rename_i hbU; simp only [Option.some.injEq] at ht; subst ht
          rw [hbU]; simp only [evalSymS, evalSymLeaf]
          by_cases hcmp : O.fcmp16 .oge av bitsZeroF16 = true
          · simp [hcmp]
          · simp [hcmp]; exact ihc _ hcTy
        · cases ht
      · split at ht
        · rename_i hcU; simp only [Option.some.injEq] at ht; subst ht
          rw [hcU]; simp only [evalSymS, evalSymLeaf]
          by_cases hcmp : O.fcmp16 .oge av bitsZeroF16 = true
          · simp [hcmp]; exact ihb _ hbTy
          · simp [hcmp]
        · cases ht
      · split at ht
        · rename_i hEq; simp only [Option.some.injEq] at ht; subst ht
          rw [← hEq] at hcTy
          by_cases hcmp : O.fcmp16 .oge av bitsZeroF16 = true
          · simp [hcmp]; exact ihb _ hbTy
          · simp [hcmp]; exact ihc _ hcTy
        · cases ht
    | cnd16 =>
      simp only [symInferScalar] at ht
      simp only [evalSymS, evalSymTernary]
      cases evalSymS O mm env irE hist a <;> try simp [svalHasScalar]
      rename_i av
      cases hbTy : symInferScalar inTy varTy b <;> cases hcTy : symInferScalar inTy varTy c <;>
        simp only [hbTy, hcTy] at ht
      · simp at ht
      · split at ht
        · rename_i hbU; simp only [Option.some.injEq] at ht; subst ht
          rw [hbU]; simp only [evalSymS, evalSymLeaf]
          by_cases hcmp : O.fcmp16 .ogt av bitsHalfF16 = true
          · simp [hcmp]
          · simp [hcmp]; exact ihc _ hcTy
        · cases ht
      · split at ht
        · rename_i hcU; simp only [Option.some.injEq] at ht; subst ht
          rw [hcU]; simp only [evalSymS, evalSymLeaf]
          by_cases hcmp : O.fcmp16 .ogt av bitsHalfF16 = true
          · simp [hcmp]; exact ihb _ hbTy
          · simp [hcmp]
        · cases ht
      · split at ht
        · rename_i hEq; simp only [Option.some.injEq] at ht; subst ht
          rw [← hEq] at hcTy
          by_cases hcmp : O.fcmp16 .ogt av bitsHalfF16 = true
          · simp [hcmp]; exact ihb _ hbTy
          · simp [hcmp]; exact ihc _ hcTy
        · cases ht
    | cmp =>
      simp only [symInferScalar] at ht
      simp only [evalSymS, evalSymTernary]
      cases evalSymS O mm env irE hist a <;> try simp [svalHasScalar]
      rename_i av
      cases hbTy : symInferScalar inTy varTy b <;> cases hcTy : symInferScalar inTy varTy c <;>
        simp only [hbTy, hcTy] at ht
      · simp at ht
      · split at ht
        · rename_i hbU; simp only [Option.some.injEq] at ht; subst ht
          rw [hbU]; simp only [evalSymS, evalSymLeaf]
          by_cases hcmp : O.fcmp .oge av bitsZeroF32 = true
          · simp [hcmp]
          · simp [hcmp]; exact ihc _ hcTy
        · cases ht
      · split at ht
        · rename_i hcU; simp only [Option.some.injEq] at ht; subst ht
          rw [hcU]; simp only [evalSymS, evalSymLeaf]
          by_cases hcmp : O.fcmp .oge av bitsZeroF32 = true
          · simp [hcmp]; exact ihb _ hbTy
          · simp [hcmp]
        · cases ht
      · split at ht
        · rename_i hEq; simp only [Option.some.injEq] at ht; subst ht
          rw [← hEq] at hcTy
          by_cases hcmp : O.fcmp .oge av bitsZeroF32 = true
          · simp [hcmp]; exact ihb _ hbTy
          · simp [hcmp]; exact ihc _ hcTy
        · cases ht
    | cnd =>
      simp only [symInferScalar] at ht
      simp only [evalSymS, evalSymTernary]
      cases evalSymS O mm env irE hist a <;> try simp [svalHasScalar]
      rename_i av
      cases hbTy : symInferScalar inTy varTy b <;> cases hcTy : symInferScalar inTy varTy c <;>
        simp only [hbTy, hcTy] at ht
      · simp at ht
      · split at ht
        · rename_i hbU; simp only [Option.some.injEq] at ht; subst ht
          rw [hbU]; simp only [evalSymS, evalSymLeaf]
          by_cases hcmp : O.fcmp .ogt av bitsHalfF32 = true
          · simp [hcmp]
          · simp [hcmp]; exact ihc _ hcTy
        · cases ht
      · split at ht
        · rename_i hcU; simp only [Option.some.injEq] at ht; subst ht
          rw [hcU]; simp only [evalSymS, evalSymLeaf]
          by_cases hcmp : O.fcmp .ogt av bitsHalfF32 = true
          · simp [hcmp]; exact ihb _ hbTy
          · simp [hcmp]
        · cases ht
      · split at ht
        · rename_i hEq; simp only [Option.some.injEq] at ht; subst ht
          rw [← hEq] at hcTy
          by_cases hcmp : O.fcmp .ogt av bitsHalfF32 = true
          · simp [hcmp]; exact ihb _ hbTy
          · simp [hcmp]; exact ihc _ hcTy
        · cases ht
    | select =>
      simp only [symInferScalar] at ht
      simp only [evalSymS, evalSymTernary]
      cases evalSymS O mm env irE hist a <;> try simp [svalHasScalar]
      rename_i bv
      cases hbTy : symInferScalar inTy varTy b <;> cases hcTy : symInferScalar inTy varTy c <;>
        simp only [hbTy, hcTy] at ht
      · simp at ht
      · split at ht
        · rename_i hbU; simp only [Option.some.injEq] at ht; subst ht
          rw [hbU]; simp only [evalSymS, evalSymLeaf]
          cases bv <;> first | exact ihc _ hcTy | exact trivial
        · cases ht
      · split at ht
        · rename_i hcU; simp only [Option.some.injEq] at ht; subst ht
          rw [hcU]; simp only [evalSymS, evalSymLeaf]
          cases bv <;> first | exact trivial | exact ihb _ hbTy
        · cases ht
      · split at ht
        · rename_i hEq; simp only [Option.some.injEq] at ht; subst ht
          rw [← hEq] at hcTy
          cases bv <;> first | exact ihc _ hcTy | exact ihb _ hbTy
        · cases ht
  | dot2 a0 _ _ _ ih0 _ _ _ =>
    intro t ht; simp only [symInferScalar] at ht
    cases h0 : symInferScalar inTy varTy a0 <;> simp only [h0] at ht <;> try cases ht
    rename_i s0
    cases s0 <;> simp only [Option.some.injEq] at ht <;> try cases ht
    all_goals (
      try subst ht
      have hA0 := ih0 _ h0
      simp only [evalSymS]
      cases hE : evalSymS O mm env irE hist a0 <;> rw [hE] at hA0 <;>
        simp only [svalHasScalar] at hA0 <;> try contradiction
      all_goals (repeat (split <;> first | exact trivial | contradiction)))
  | dot3 a0 _ _ _ _ _ ih0 _ _ _ _ _ =>
    intro t ht; simp only [symInferScalar] at ht
    cases h0 : symInferScalar inTy varTy a0 <;> simp only [h0] at ht <;> try cases ht
    rename_i s0
    cases s0 <;> simp only [Option.some.injEq] at ht <;> try cases ht
    all_goals (
      try subst ht
      have hA0 := ih0 _ h0
      simp only [evalSymS]
      cases hE : evalSymS O mm env irE hist a0 <;> rw [hE] at hA0 <;>
        simp only [svalHasScalar] at hA0 <;> try contradiction
      all_goals (repeat (split <;> first | exact trivial | contradiction)))
  | dot4 a0 _ _ _ _ _ _ _ ih0 _ _ _ _ _ _ _ =>
    intro t ht; simp only [symInferScalar] at ht
    cases h0 : symInferScalar inTy varTy a0 <;> simp only [h0] at ht <;> try cases ht
    rename_i s0
    cases s0 <;> simp only [Option.some.injEq] at ht <;> try cases ht
    all_goals (
      try subst ht
      have hA0 := ih0 _ h0
      simp only [evalSymS]
      cases hE : evalSymS O mm env irE hist a0 <;> rw [hE] at hA0 <;>
        simp only [svalHasScalar] at hA0 <;> try contradiction
      all_goals (repeat (split <;> first | exact trivial | contradiction)))
  | constFloat idx lane =>
    intro t ht; simp only [symInferScalar, SymS.inferScalar, Option.some.injEq] at ht; subst ht
    simp only [evalSymS]
    cases evalSymS O mm env irE hist idx with
    | vI32 i =>
      by_cases hl : lane < 4
      · exact hCfF32 i.toNat lane hl
      · have hNone : (env.constFloat i.toNat)[lane]? = none :=
          List.getElem?_eq_none (by have := hCfLen i.toNat; omega)
        simp [List.getD, hNone, svalHasScalar]
    | _ => simp [svalHasScalar]
  | rawStreamLoad s off tag =>
    intro t ht
    simp only [symInferScalar, SymS.inferScalar] at ht
    simp only [evalSymS]
    cases evalSymS O mm env irE hist off with
    | vI32 o =>
      have h := hVsTy s o tag
      unfold streamTagScalar at h
      by_cases h0 : (tag == 0) = true
      · simp only [h0, ↓reduceIte, Option.some.injEq] at ht h ⊢; subst ht; exact h
      · simp only [h0, Bool.false_eq_true, ↓reduceIte] at ht h
        by_cases h2 : (tag == 2) = true
        · simp only [h2, ↓reduceIte, Option.some.injEq] at ht h ⊢; subst ht; exact h
        · simp only [h2, Bool.false_eq_true, ↓reduceIte, Option.some.injEq] at ht h ⊢; subst ht; exact h
    | _ => simp [svalHasScalar]
  | scratchLoad sid ver idx lane =>
    intro t ht; simp only [symInferScalar, SymS.inferScalar, Option.some.injEq] at ht; subst ht
    simp only [evalSymS]
    cases evalSymS O mm env irE hist idx with
    | vI32 i => exact hScTy sid ver i.toNat lane
    | _ => simp [svalHasScalar]
  | sample sm c0 c1 c2 c3 cLen bias hasBias sRef hasShadowRef d0 d1 d2 d3 d4 d5 dLen =>
    intro t ht; simp only [symInferScalar, Option.some.injEq] at ht; subst ht
    simp only [evalSymS]
    let k : SampleKey :=
      { samplerIdx := sm.samplerIdx, kind := sm.kind, texType := sm.texType
        isDepth := sm.isDepth, isShadow := sm.isShadow, isHalf := sm.isHalf
        coord := [evalSymS O mm env irE hist c0, evalSymS O mm env irE hist c1,
                  evalSymS O mm env irE hist c2, evalSymS O mm env irE hist c3].take cLen
        biasOrLod := if hasBias then some (evalSymS O mm env irE hist bias) else none
        ddx := if dLen > 0 then some ([evalSymS O mm env irE hist d0, evalSymS O mm env irE hist d1,
                                      evalSymS O mm env irE hist d2].take dLen) else none
        ddy := if dLen > 0 then some ([evalSymS O mm env irE hist d3, evalSymS O mm env irE hist d4,
                                      evalSymS O mm env irE hist d5].take dLen) else none
        shadowRef := if hasShadowRef then some (evalSymS O mm env irE hist sRef) else none }
    exact hSmpTy k sm.lane

theorem svalHasScalar_int_cases {t : ScalarType} {v : SVal}
    (hi : (t == .int32 || t == .uint32) = true) (hv : svalHasScalar t v) :
    v = .vUndef ∨ ∃ w, v = .vI32 w := by
  cases t with
  | int32 | uint32 =>
    cases v <;> simp [svalHasScalar] at hv ⊢
  | void | bool | float16 | float32 => exact absurd hi (by decide)

theorem svalHasScalar_bool_cases {v : SVal} (hv : svalHasScalar .bool v) :
    v = .vUndef ∨ ∃ b, v = .vBool b := by
  cases v <;> simp [svalHasScalar] at hv ⊢

theorem svalHasScalar_f32_cases {v : SVal} (hv : svalHasScalar .float32 v) :
    v = .vUndef ∨ ∃ x, v = .vF32 x := by
  cases v <;> simp [svalHasScalar] at hv ⊢

theorem evalSymS_symAirBinopLane (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (cfg : IrModuleCfg) (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (vlk : Nat → Nat → Nat) (inTy : Nat → Option ScalarType) (varTy : Nat → Option ScalarType)
    (hVlk : vlkSound O irE vlk)
    (hEnv : envWellTyped O cfg env)
    (hInTy : ∀ iid t, inTy iid = some t → ∃ info, cfg.inputs[iid]? = some info ∧ t = irInputInfoScalar cfg.isVs info)
    (hVarTy : ∀ id lane, match varTy id with | some t => svalHasScalar t ((irE id).getD lane .vUndef) | none => True)
    (hScTy : ∀ sid ver idx lane, svalHasScalar .float32 ((hist sid ver idx).getD lane .vUndef))
    (opCode : Nat) (fm arcpOnly : Bool) (a b res : SymS)
    (hRes : symAirBinopLane mm vlk inTy varTy opCode fm arcpOnly a b = some res) :
    evalSymS O mm env irE hist res =
      evalAirBinopCode O opCode fm arcpOnly (evalSymS O mm env irE hist a) (evalSymS O mm env irE hist b) := by
  unfold symAirBinopLane at hRes
  by_cases hUnd : a = sUndef ∨ b = sUndef
  · simp only [hUnd, ↓reduceIte, Option.some.injEq] at hRes
    subst hRes
    rcases hUnd with haU | hbU
    · rw [haU]; simp only [evalSymS, evalSymLeaf]
      match opCode with
      | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 | 11 | 12 | _ + 13 =>
        cases evalSymS O mm env irE hist b <;> rfl
    · rw [hbU]; simp only [evalSymS, evalSymLeaf]
      match opCode with
      | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 | 11 | 12 | _ + 13 =>
        cases evalSymS O mm env irE hist a <;> rfl
  · simp only [hUnd, ↓reduceIte] at hRes
    by_cases hB : symInferScalar inTy varTy a = some .bool ∧ symInferScalar inTy varTy b = some .bool
    · simp only [hB] at hRes
      have ha := svalHasScalar_bool_cases (evalSymS_symInferScalar O mm env cfg irE hist inTy varTy hEnv hInTy hVarTy hScTy a .bool hB.1)
      have hb := svalHasScalar_bool_cases (evalSymS_symInferScalar O mm env cfg irE hist inTy varTy hEnv hInTy hVarTy hScTy b .bool hB.2)
      match opCode with
      | 10 =>
        cases hRes; simp only [evalSymS, evalSymBinary]
        rcases ha with ha | ⟨x, ha⟩ <;> rcases hb with hb | ⟨y, hb⟩ <;> simp [ha, hb, evalAirBinopCode]
      | 11 =>
        cases hRes; simp only [evalSymS, evalSymBinary]
        rcases ha with ha | ⟨x, ha⟩ <;> rcases hb with hb | ⟨y, hb⟩ <;> simp [ha, hb, evalAirBinopCode]
      | 12 =>
        cases hRes; rw [evalSymS_mkBoolXor]; simp only [evalSymS, evalSymBinary]
        rcases ha with ha | ⟨x, ha⟩ <;> rcases hb with hb | ⟨y, hb⟩ <;> simp [ha, hb, evalAirBinopCode]
      | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | _ + 13 =>
        cases hRes; simp only [evalSymS, evalSymLeaf]
        rcases ha with ha | ⟨x, ha⟩ <;> rcases hb with hb | ⟨y, hb⟩ <;> simp [ha, hb, evalAirBinopCode]
    · simp only [hB, ↓reduceIte] at hRes
      by_cases hI : (symInferScalar inTy varTy a = some .int32 ∨ symInferScalar inTy varTy a = some .uint32) ∧
                    (symInferScalar inTy varTy b = some .int32 ∨ symInferScalar inTy varTy b = some .uint32)
      · simp only [hI] at hRes
        have ha : evalSymS O mm env irE hist a = .vUndef ∨ ∃ w, evalSymS O mm env irE hist a = .vI32 w := by
          rcases hI.1 with h1 | h1
          · exact svalHasScalar_int_cases (t := .int32) rfl
              (evalSymS_symInferScalar O mm env cfg irE hist inTy varTy hEnv hInTy hVarTy hScTy a .int32 h1)
          · exact svalHasScalar_int_cases (t := .uint32) rfl
              (evalSymS_symInferScalar O mm env cfg irE hist inTy varTy hEnv hInTy hVarTy hScTy a .uint32 h1)
        have hb : evalSymS O mm env irE hist b = .vUndef ∨ ∃ w, evalSymS O mm env irE hist b = .vI32 w := by
          rcases hI.2 with h1 | h1
          · exact svalHasScalar_int_cases (t := .int32) rfl
              (evalSymS_symInferScalar O mm env cfg irE hist inTy varTy hEnv hInTy hVarTy hScTy b .int32 h1)
          · exact svalHasScalar_int_cases (t := .uint32) rfl
              (evalSymS_symInferScalar O mm env cfg irE hist inTy varTy hEnv hInTy hVarTy hScTy b .uint32 h1)
        match opCode with
        | 0 | 1 | 2 | 3 | 7 | 8 | 9 | 10 | 11 | 12 =>
          cases hRes; rw [evalSymS_symIbin]; simp only [evalSymBinary]
          rcases ha with ha | ⟨x, ha⟩ <;> rcases hb with hb | ⟨y, hb⟩ <;> simp [ha, hb, evalIntBinOp, evalAirBinopCode]
        | 4 | 5 | 6 | _ + 13 =>
          cases hRes; simp only [evalSymS, evalSymLeaf]
          rcases ha with ha | ⟨x, ha⟩ <;> rcases hb with hb | ⟨y, hb⟩ <;> simp [ha, hb, evalAirBinopCode]
      · simp only [hI, ↓reduceIte] at hRes
        by_cases hF : symInferScalar inTy varTy a = some .float32 ∧ symInferScalar inTy varTy b = some .float32
        · simp only [hF] at hRes
          have ha := svalHasScalar_f32_cases (evalSymS_symInferScalar O mm env cfg irE hist inTy varTy hEnv hInTy hVarTy hScTy a .float32 hF.1)
          have hb := svalHasScalar_f32_cases (evalSymS_symInferScalar O mm env cfg irE hist inTy varTy hEnv hInTy hVarTy hScTy b .float32 hF.2)
          match opCode with
          | 0 =>
            cases hRes; simp only [evalSymS, evalSymBinary]
            rcases ha with ha | ⟨x, ha⟩ <;> rcases hb with hb | ⟨y, hb⟩ <;> simp [ha, hb, evalAirBinopCode]
          | 1 =>
            cases hRes; rw [evalSymS_mkFsub O hL]; simp only [evalSymS, evalSymBinary]
            rcases ha with ha | ⟨x, ha⟩ <;> rcases hb with hb | ⟨y, hb⟩ <;> simp [ha, hb, evalAirBinopCode]
          | 2 =>
            cases hRes; rw [evalSymS_mkFmul O hL]; simp only [evalSymS, evalSymBinary]
            rcases ha with ha | ⟨x, ha⟩ <;> rcases hb with hb | ⟨y, hb⟩ <;> simp [ha, hb, evalAirBinopCode]
          | 4 =>
            cases hArcp : arcpOnly
            · simp only [hArcp, Bool.false_eq_true, and_self, ↓reduceIte, Option.some.injEq] at hRes
              subst hRes; rw [evalSymS_mkFdiv O hL mm env irE hist vlk hVlk]; simp only [evalSymS, evalSymBinary]
              rcases ha with ha | ⟨x, ha⟩ <;> rcases hb with hb | ⟨y, hb⟩ <;> simp [ha, hb, evalAirBinopCode]
            · simp only [hArcp, ↓reduceIte] at hRes
              cases hmm : (mm == .fastMath)
              · simp [hmm] at hRes
              · simp only [hmm, and_self, ↓reduceIte, Option.some.injEq] at hRes
                subst hRes; simp only [evalSymS, evalSymBinary]
                rcases ha with ha | ⟨x, ha⟩ <;> rcases hb with hb | ⟨y, hb⟩ <;> simp [ha, hb, evalAirBinopCode]
          | 3 | 5 | 6 | 7 | 8 | 9 | 10 | 11 | 12 | _ + 13 =>
            cases hRes; simp only [evalSymS, evalSymLeaf]
            rcases ha with ha | ⟨x, ha⟩ <;> rcases hb with hb | ⟨y, hb⟩ <;> simp [ha, hb, evalAirBinopCode]
        · by_cases hF16 : symInferScalar inTy varTy a = some .float16 ∧ symInferScalar inTy varTy b = some .float16
          · simp only [hF16] at hRes
            have ha := evalSymS_symInferScalar O mm env cfg irE hist inTy varTy hEnv hInTy hVarTy hScTy a .float16 hF16.1
            have hb := evalSymS_symInferScalar O mm env cfg irE hist inTy varTy hEnv hInTy hVarTy hScTy b .float16 hF16.2
            have ha' : evalSymS O mm env irE hist a = .vUndef ∨ ∃ x, evalSymS O mm env irE hist a = .vF16 x := by
              cases h : evalSymS O mm env irE hist a <;> rw [h] at ha <;> simp [svalHasScalar] at ha
              · exact Or.inr ⟨_, rfl⟩
              · exact Or.inl rfl
            have hb' : evalSymS O mm env irE hist b = .vUndef ∨ ∃ y, evalSymS O mm env irE hist b = .vF16 y := by
              cases h : evalSymS O mm env irE hist b <;> rw [h] at hb <;> simp [svalHasScalar] at hb
              · exact Or.inr ⟨_, rfl⟩
              · exact Or.inl rfl
            match opCode with
            | 0 =>
              cases hRes; simp only [evalSymS, evalSymBinary]
              rcases ha' with ha' | ⟨x, ha'⟩ <;> rcases hb' with hb' | ⟨y, hb'⟩ <;> simp [ha', hb', evalAirBinopCode]
            | 1 =>
              cases hRes; rw [evalSymS_mkFsub16 O hL]; simp only [evalSymS, evalSymBinary]
              rcases ha' with ha' | ⟨x, ha'⟩ <;> rcases hb' with hb' | ⟨y, hb'⟩ <;> simp [ha', hb', evalAirBinopCode]
            | 2 =>
              cases hRes; simp only [evalSymS, evalSymBinary]
              rcases ha' with ha' | ⟨x, ha'⟩ <;> rcases hb' with hb' | ⟨y, hb'⟩ <;> simp [ha', hb', evalAirBinopCode]
            | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 | 11 | 12 | _ + 13 =>
              cases hRes; simp only [evalSymS, evalSymLeaf]
              rcases ha' with ha' | ⟨x, ha'⟩ <;> rcases hb' with hb' | ⟨y, hb'⟩ <;> simp [ha', hb', evalAirBinopCode]
          · simp [hF, hF16] at hRes

theorem evalSymS_symAirCmp2Lane (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (cfg : IrModuleCfg) (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (inTy : Nat → Option ScalarType) (varTy : Nat → Option ScalarType)
    (hEnv : envWellTyped O cfg env)
    (hInTy : ∀ iid t, inTy iid = some t → ∃ info, cfg.inputs[iid]? = some info ∧ t = irInputInfoScalar cfg.isVs info)
    (hVarTy : ∀ id lane, match varTy id with | some t => svalHasScalar t ((irE id).getD lane .vUndef) | none => True)
    (hScTy : ∀ sid ver idx lane, svalHasScalar .float32 ((hist sid ver idx).getD lane .vUndef))
    (predCode : Nat) (a b res : SymS)
    (hRes : symAirCmp2Lane inTy varTy predCode a b = some res) :
    evalSymS O mm env irE hist res =
      evalAirCmp2 O predCode (evalSymS O mm env irE hist a) (evalSymS O mm env irE hist b) := by
  unfold symAirCmp2Lane at hRes
  by_cases hUnd : a = sUndef ∨ b = sUndef
  · simp only [hUnd, ↓reduceIte, Option.some.injEq] at hRes
    subst hRes
    rcases hUnd with rfl | rfl <;> simp only [evalSymS, evalSymLeaf, evalAirCmp2] <;>
      cases FcmpPred.ofCode? predCode <;> cases IcmpPred.ofCode? predCode <;>
      cases evalSymS O mm env irE hist _ <;> rfl
  · simp only [hUnd, ↓reduceIte] at hRes
    cases hFp : FcmpPred.ofCode? predCode with
    | some fp =>
      have hIpN : IcmpPred.ofCode? predCode = none := by
        match predCode, hFp with
        | 1, _ | 2, _ | 3, _ | 4, _ | 5, _ | 6, _ | 14, _ => rfl
      simp only [hFp] at hRes
      by_cases hF32 : symInferScalar inTy varTy a = some .float32 ∧ symInferScalar inTy varTy b = some .float32
      · simp only [hF32, and_self, ↓reduceIte, Option.some.injEq] at hRes; subst hRes
        have ha := svalHasScalar_f32_cases (evalSymS_symInferScalar O mm env cfg irE hist inTy varTy hEnv hInTy hVarTy hScTy a .float32 hF32.1)
        have hb := svalHasScalar_f32_cases (evalSymS_symInferScalar O mm env cfg irE hist inTy varTy hEnv hInTy hVarTy hScTy b .float32 hF32.2)
        simp only [evalSymS, evalSymBinary, evalAirCmp2, hFp, hIpN]
        rcases ha with ha | ⟨x, ha⟩ <;> rcases hb with hb | ⟨y, hb⟩ <;> simp [ha, hb]
      · simp only [hF32, ↓reduceIte] at hRes
        by_cases hF16 : symInferScalar inTy varTy a = some .float16 ∧ symInferScalar inTy varTy b = some .float16
        · simp only [hF16, and_self, ↓reduceIte, Option.some.injEq] at hRes; subst hRes
          have ha := evalSymS_symInferScalar O mm env cfg irE hist inTy varTy hEnv hInTy hVarTy hScTy a .float16 hF16.1
          have hb := evalSymS_symInferScalar O mm env cfg irE hist inTy varTy hEnv hInTy hVarTy hScTy b .float16 hF16.2
          simp only [evalSymS, evalSymBinary, evalAirCmp2, hFp, hIpN]
          cases hA : evalSymS O mm env irE hist a <;> rw [hA] at ha <;> simp [svalHasScalar] at ha <;>
          cases hB : evalSymS O mm env irE hist b <;> rw [hB] at hb <;> simp [svalHasScalar] at hb <;> rfl
        · simp [hF16] at hRes
    | none =>
      simp only [hFp] at hRes
      cases hIp : IcmpPred.ofCode? predCode with
      | some ip =>
        simp only [hIp, Option.some.injEq] at hRes; subst hRes
        simp only [evalSymS_symIcmp, evalAirCmp2, hFp, hIp]
        cases evalSymS O mm env irE hist a <;> cases evalSymS O mm env irE hist b <;> rfl
      | none => simp [hIp] at hRes

theorem evalSymS_symAirCastLane (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (castOp dstScalar : Nat) (s : SymS) :
    evalSymS O mm env irE hist (symAirCastLane castOp dstScalar s) =
      evalAirCast O castOp dstScalar (evalSymS O mm env irE hist s) := by
  unfold symAirCastLane evalAirCast
  cases CastOp.ofCode? castOp with
  | none => rfl
  | some co =>
    cases co
    · simp only [evalSymS, evalSymUnary]; cases evalSymS O mm env irE hist s <;> rfl
    · simp only [evalSymS, evalSymUnary]; cases evalSymS O mm env irE hist s <;> rfl
    · simp only [evalSymS, evalSymUnary]; cases evalSymS O mm env irE hist s <;> rfl
    · simp only [evalSymS, evalSymUnary]; cases evalSymS O mm env irE hist s <;> rfl
    · simp only [evalSymS, evalSymUnary]; cases evalSymS O mm env irE hist s <;> rfl
    · dsimp only
      by_cases hI : (dstScalar == 2 || dstScalar == 3) = true
      · simp only [hI, ↓reduceIte, evalSymS_symBitcastToI32]
      · simp only [hI, Bool.false_eq_true, ↓reduceIte]
        by_cases hF : (dstScalar == 5) = true
        · simp only [hF, ↓reduceIte, evalSymS_symBitcastToF32]
        · simp only [hF, Bool.false_eq_true, ↓reduceIte]

theorem evalSymV_symVertexStreamDecode (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal) (cfg : IrModuleCfg)
    (stream offsetBytes d3dType : Nat)
    (hwt : ∀ slot lane, lane < 4 →
      ∃ w, svalBitcastToI32 ((env.runtimeUniform .drawVolatile slot).getD lane .vUndef) = .vI32 w) :
    evalSymV O mm env irE hist (symVertexStreamDecode mm cfg stream offsetBytes d3dType) =
      evalVertexStreamDecode O mm cfg env stream offsetBytes d3dType := by
  unfold symVertexStreamDecode evalVertexStreamDecode
  have hBase := evalSymS_symRawStreamBase O mm env irE hist cfg stream hwt
  have hAddr0 :
      evalSymS O mm env irE hist
        (symIbin .add (symRawStreamBase mm cfg stream) (sI32 (UInt32.ofNat offsetBytes))) =
      .vI32 (evalRawStreamBase cfg env stream + UInt32.ofNat offsetBytes) := by
    simp [evalSymS_symIbin, hBase, evalSymS, evalSymLeaf, evalSymBinary, evalIntBinOp]
  have hAddrN : ∀ (delta : UInt32),
      evalSymS O mm env irE hist
        (symIbin .add (symIbin .add (symRawStreamBase mm cfg stream)
          (sI32 (UInt32.ofNat offsetBytes))) (sI32 delta)) =
      .vI32 (evalRawStreamBase cfg env stream + UInt32.ofNat offsetBytes + delta) := by
    intro delta
    simp [evalSymS_symIbin, hAddr0, evalSymS, evalSymLeaf, evalSymBinary, evalIntBinOp]
  have hMul : ∀ (s : SymS) (k : F32Bits),
      evalSymS O mm env irE hist (.bin (.fbin .mul (mm == .fastMath)) s (sF32 k)) =
      match evalSymS O mm env irE hist s with
      | .vF32 x => .vF32 (O.fbin .mul (mm == .fastMath) x k)
      | _ => .vUndef := by
    intro s k; simp only [evalSymS, evalSymLeaf, evalSymBinary]; cases evalSymS O mm env irE hist s <;> rfl
  have hClamp : ∀ (s : SymS),
      evalSymS O mm env irE hist (.bin .fmax (.bin .fmin s (sF32 bitsOneF32)) (sF32 bitsNegOneF32)) =
      match evalSymS O mm env irE hist s with
      | .vF32 x => .vF32 (O.fmax (O.fmin x bitsOneF32) bitsNegOneF32)
      | _ => .vUndef := by
    intro s; simp only [evalSymS, evalSymLeaf, evalSymBinary]
    cases evalSymS O mm env irE hist s <;> rfl
  have hLoadU8 : ∀ (a : SymS),
      evalSymS O mm env irE hist (.un .uiToFp (.rawStreamLoad stream a 3)) =
      match evalSymS O mm env irE hist a with
      | .vI32 off =>
        match env.vertexStreamLoad stream off 3 with
        | .vI32 w => .vF32 (O.uiToFp w) | _ => .vUndef
      | _ => .vUndef := by
    intro a; simp only [evalSymS]
    cases evalSymS O mm env irE hist a with
    | vI32 off => dsimp only; cases env.vertexStreamLoad stream off 3 <;> rfl
    | _ => rfl
  have hLoadU16 : ∀ (a : SymS),
      evalSymS O mm env irE hist (.un .uiToFp (.rawStreamLoad stream a 4)) =
      match evalSymS O mm env irE hist a with
      | .vI32 off =>
        match env.vertexStreamLoad stream off 4 with
        | .vI32 w => .vF32 (O.uiToFp w) | _ => .vUndef
      | _ => .vUndef := by
    intro a; simp only [evalSymS]
    cases evalSymS O mm env irE hist a with
    | vI32 off => dsimp only; cases env.vertexStreamLoad stream off 4 <;> rfl
    | _ => rfl
  have hLoadI16 : ∀ (a : SymS),
      evalSymS O mm env irE hist (.un .siToFp (.rawStreamLoad stream a 4)) =
      match evalSymS O mm env irE hist a with
      | .vI32 off =>
        match env.vertexStreamLoad stream off 4 with
        | .vI32 w => .vF32 (O.siToFp w) | _ => .vUndef
      | _ => .vUndef := by
    intro a; simp only [evalSymS]
    cases evalSymS O mm env irE hist a with
    | vI32 off => dsimp only; cases env.vertexStreamLoad stream off 4 <;> rfl
    | _ => rfl
  have hLoadF16 : ∀ (a : SymS),
      evalSymS O mm env irE hist (.un .fpExt (.rawStreamLoad stream a 2)) =
      match evalSymS O mm env irE hist a with
      | .vI32 off =>
        match env.vertexStreamLoad stream off 2 with
        | .vF16 h => .vF32 (O.fpExt h) | _ => .vUndef
      | _ => .vUndef := by
    intro a; simp only [evalSymS]
    cases evalSymS O mm env irE hist a with
    | vI32 off => dsimp only; cases env.vertexStreamLoad stream off 2 <;> rfl
    | _ => rfl
  match d3dType with
  | 0 | 1 | 2 | 3 =>
    simp [evalSymV, evalSymS, hAddr0, hAddrN, evalSymLeaf]
  | 4 | 8 =>
    simp only [evalSymV, List.map_cons, List.map_nil, hMul, hLoadU8,
               show ((1 : UInt32) = 0) = False by decide,
               show ((2 : UInt32) = 0) = False by decide,
               show ((3 : UInt32) = 0) = False by decide,
               ↓reduceIte, hAddr0, hAddrN, UInt32.add_zero]; rfl
  | 11 | 12 =>
    simp only [evalSymV, List.map_cons, List.map_nil, hMul, hLoadU16,
               show ((2 : UInt32) = 0) = False by decide,
               show ((4 : UInt32) = 0) = False by decide,
               show ((6 : UInt32) = 0) = False by decide,
               ↓reduceIte, hAddr0, hAddrN, UInt32.add_zero]; rfl
  | 5 =>
    simp only [evalSymV, List.map_cons, List.map_nil, hLoadU8,
               show ((1 : UInt32) = 0) = False by decide,
               show ((2 : UInt32) = 0) = False by decide,
               show ((3 : UInt32) = 0) = False by decide,
               ↓reduceIte, hAddr0, hAddrN, UInt32.add_zero]; rfl
  | 6 | 7 =>
    simp only [evalSymV, List.map_cons, List.map_nil, hLoadI16,
               show ((2 : UInt32) = 0) = False by decide,
               show ((4 : UInt32) = 0) = False by decide,
               show ((6 : UInt32) = 0) = False by decide,
               ↓reduceIte, hAddr0, hAddrN, UInt32.add_zero]; rfl
  | 15 | 16 =>
    simp only [evalSymV, List.map_cons, List.map_nil, hLoadF16,
               show ((2 : UInt32) = 0) = False by decide,
               show ((4 : UInt32) = 0) = False by decide,
               show ((6 : UInt32) = 0) = False by decide,
               ↓reduceIte, hAddr0, hAddrN, UInt32.add_zero]; rfl
  | 9 | 10 =>
    simp only [evalSymV, List.map_cons, List.map_nil, hClamp, hMul, hLoadI16,
               show ((2 : UInt32) = 0) = False by decide,
               show ((4 : UInt32) = 0) = False by decide,
               show ((6 : UInt32) = 0) = False by decide,
               ↓reduceIte, hAddr0, hAddrN, UInt32.add_zero]; rfl
  | 13 =>
    simp only [evalSymV, List.map_cons, List.map_nil, evalSymS, evalSymLeaf,
               evalSymS_symIbin, ↓reduceIte, hAddr0, UInt32.add_zero]
    cases env.vertexStreamLoad stream (evalRawStreamBase cfg env stream + UInt32.ofNat offsetBytes) 1 <;> rfl
  | 14 =>
    simp only [evalSymV, List.map_cons, List.map_nil, evalSymS, evalSymLeaf,
               evalSymS_symIbin, ↓reduceIte, hAddr0, UInt32.add_zero]
    cases env.vertexStreamLoad stream (evalRawStreamBase cfg env stream + UInt32.ofNat offsetBytes) 1 <;> rfl
  | _ + 17 => rfl

theorem evalSymV_symLoadRuntimeUniform (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal) (cfg : IrModuleCfg)
    (src : RuntimeUniformSource) (field : RuntimeUniformField) (idx : Nat)
    (hLen : (env.runtimeUniform src (field.f4Index idx)).length = 4) :
    evalSymV O mm env irE hist (symLoadRuntimeUniform src field idx) =
      (match field with
       | .rawFloat4 | .ffpPsTextureFactor | .ffpPsStageConstant
       | .ffpPsBumpEnvMat | .progVsClipPlanes | .ffpPsFogColor =>
         env.runtimeUniform src (field.f4Index idx)
       | .ffpVsScalarU32 =>
         [svalBitcastToI32 ((env.runtimeUniform src (field.f4Index idx)).getD (idx &&& 3) .vUndef)]
       | .samplerLodBiasValue =>
         [(env.runtimeUniform src (field.f4Index idx)).getD (idx &&& 3) .vUndef]
       | .ffpPsBumpEnvLum =>
         let bl := (idx &&& 1) * 2
         [(env.runtimeUniform src (field.f4Index idx)).getD bl .vUndef,
          (env.runtimeUniform src (field.f4Index idx)).getD (bl + 1) .vUndef,
          .vF32 bitsZeroF32, .vF32 bitsZeroF32]
       | .progVsHalfPixelFixup =>
         [(env.runtimeUniform src (field.f4Index idx)).getD 0 .vUndef,
          (env.runtimeUniform src (field.f4Index idx)).getD 1 .vUndef]
       | .progVsClipPlaneMask | .ffpPsFogMode | .drawVolatileVertexStreamStride
       | .fsVolatileSampleMask =>
         [svalBitcastToI32 ((env.runtimeUniform src (field.f4Index idx)).getD 2 .vUndef)]
       | .ffpPsFogEnd => [(env.runtimeUniform src (field.f4Index idx)).getD 2 .vUndef]
       | .progVsPointSize | .ffpPsFogDensity =>
         [(env.runtimeUniform src (field.f4Index idx)).getD 3 .vUndef]
       | .ffpPsFogSource | .drawVolatileVsBoolMask | .fsVolatilePsBoolMask =>
         [svalBitcastToI32 ((env.runtimeUniform src (field.f4Index idx)).getD 3 .vUndef)]
       | .progVsPointSizeMin => [(env.runtimeUniform src (field.f4Index idx)).getD 0 .vUndef]
       | .drawVolatileVertexBaseIndex | .fsVolatileAlphaTest =>
         [svalBitcastToI32 ((env.runtimeUniform src (field.f4Index idx)).getD 0 .vUndef)]
       | .progVsPointSizeMax | .ffpPsFogStart | .fsVolatileAlphaRef =>
         [(env.runtimeUniform src (field.f4Index idx)).getD 1 .vUndef]
       | .drawVolatileVertexStreamOffset =>
         [svalBitcastToI32 ((env.runtimeUniform src (field.f4Index idx)).getD 1 .vUndef)]
       | .drawVolatileStreamInstanceDivisor =>
         [svalBitcastToI32 ((env.runtimeUniform src (field.f4Index idx)).getD (idx &&& 3) .vUndef)]) := by
  have _ := cfg
  have hF4 : evalSymV O mm env irE hist ((List.range 4).map fun c =>
      .leaf (.runtimeUniform src (field.f4Index idx) c)) =
      env.runtimeUniform src (field.f4Index idx) := by
    simp only [evalSymV, List.map_map, Function.comp_def, evalSymS, evalSymLeaf]
    apply List.ext_getElem
    · simp [hLen]
    · intro i h1 h2
      simp only [List.getElem_map, List.getElem_range, List.getD, List.getElem?_eq_getElem h2, Option.getD_some]
  have hGet : ∀ k, k < 4 →
      evalSymS O mm env irE hist (((List.range 4).map fun c =>
        SymS.leaf (.runtimeUniform src (field.f4Index idx) c)).getD k sUndef) =
      (env.runtimeUniform src (field.f4Index idx)).getD k .vUndef := by
    intro k hk
    rw [← evalSymS_getD_map, hF4]
  have hMod4 : (idx &&& 3) < 4 := by rw [Nat.and_two_pow_sub_one_eq_mod idx 2]; omega
  have hMod2 : (idx &&& 1) * 2 + 1 < 4 := by rw [Nat.and_two_pow_sub_one_eq_mod idx 1]; omega
  cases field <;> first
    | exact hF4
    | simp only [symLoadRuntimeUniform, evalSymV, List.map_cons, List.map_nil,
                 evalSymS_symBitcastToI32, evalSymS, evalSymLeaf,
                 hGet 0 (by omega), hGet 1 (by omega), hGet 2 (by omega), hGet 3 (by omega),
                 hGet (idx &&& 3) hMod4, hGet ((idx &&& 1) * 2) (by omega), hGet ((idx &&& 1) * 2 + 1) hMod2]

theorem evalSymS_symSampleMeta (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (sid : Nat) (kind : SampleKind) (tt : TexType) (isD isSh isHf : Bool)
    (coord : List SymS) (biasOpt : Option SymS) (ddxOpt ddyOpt : Option (List SymS))
    (lane : Nat) (sRefOpt : Option SymS)
    (hCoordLen : coord.length ≤ 4)
    (hBoth : ddxOpt.isSome = ddyOpt.isSome)
    (hDeriv : ∀ dx dy, ddxOpt = some dx → ddyOpt = some dy → 0 < dx.length ∧ dx.length = dy.length ∧ dx.length ≤ 3) :
    evalSymS O mm env irE hist
      (mkSampleSym sid kind tt isD isSh isHf coord biasOpt ddxOpt ddyOpt lane sRefOpt) =
    (O.sampleTex { samplerIdx := sid, kind := kind, texType := tt, isDepth := isD,
                   isShadow := isSh, isHalf := isHf,
                   coord := evalSymV O mm env irE hist coord,
                   biasOrLod := biasOpt.map (evalSymS O mm env irE hist),
                   ddx := ddxOpt.map (evalSymV O mm env irE hist),
                   ddy := ddyOpt.map (evalSymV O mm env irE hist),
                   shadowRef := sRefOpt.map (evalSymS O mm env irE hist) }).getD lane .vUndef := by
  have hTake4 : ∀ (xs : List SymS), xs.length ≤ 4 →
      [evalSymS O mm env irE hist (xs.getD 0 sUndef),
       evalSymS O mm env irE hist (xs.getD 1 sUndef),
       evalSymS O mm env irE hist (xs.getD 2 sUndef),
       evalSymS O mm env irE hist (xs.getD 3 sUndef)].take (min 4 xs.length) =
      evalSymV O mm env irE hist xs := by
    intro xs hle
    rw [Nat.min_eq_right hle]
    match xs with
    | [] | [_] | [_, _] | [_, _, _] | [_, _, _, _] => simp [evalSymV, List.getD]
    | _ :: _ :: _ :: _ :: _ :: _ => simp at hle
  have hTake3 : ∀ (xs : List SymS) (n : Nat), xs.length = n → n ≤ 3 →
      [evalSymS O mm env irE hist (xs.getD 0 sUndef),
       evalSymS O mm env irE hist (xs.getD 1 sUndef),
       evalSymS O mm env irE hist (xs.getD 2 sUndef)].take n =
      evalSymV O mm env irE hist xs := by
    intro xs n hlen hle
    subst hlen
    match xs with
    | [] | [_] | [_, _] | [_, _, _] => simp [evalSymV, List.getD]
    | _ :: _ :: _ :: _ :: _ => simp at hle
  unfold mkSampleSym evalSymS
  simp only [hTake4 coord hCoordLen]
  cases ddxOpt with
  | none =>
    cases ddyOpt with
    | none => cases biasOpt <;> cases sRefOpt <;> simp [Option.map_none, Option.map_some]
    | some _ => cases hBoth
  | some dx =>
    cases ddyOpt with
    | none => cases hBoth
    | some dy =>
      rcases hDeriv dx dy rfl rfl with ⟨hgt, heq, hle⟩
      have hmin : min 3 (max dx.length dy.length) = dx.length := by omega
      simp only [Option.map_some, hmin, hgt, ↓reduceIte,
        hTake3 dx dx.length rfl hle, hTake3 dy dx.length heq.symm hle]
      cases biasOpt <;> cases sRefOpt <;> rfl

private theorem eval_isBoolConstSym_eq (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal) (v : List SymS)
    (h : isBoolConstSym (v.getD 0 sUndef) = true) :
    scalarBool (evalSymV O mm env irE hist v) 0 = (v.getD 0 sUndef == sBool true) := by
  cases v with
  | nil => simp [List.getD, isBoolConstSym] at h
  | cons x xs =>
    cases x with
    | leaf ll =>
      cases ll with
      | bool bv =>
        cases bv
        · simp only [scalarBool, evalSymV, evalSymS, evalSymLeaf, List.getD, List.getElem?_cons_zero, Option.getD_some,
                     List.map_cons, sBool]
          decide
        · simp only [scalarBool, evalSymV, evalSymS, evalSymLeaf, List.getD, List.getElem?_cons_zero, Option.getD_some,
                     List.map_cons, sBool]
          decide
      | _ => simp [List.getD, isBoolConstSym] at h
    | _ => simp [List.getD, isBoolConstSym] at h

private def symPtrIsTexture : SymPtr → Bool
  | .texture .. => true
  | _ => false

private theorem evalSymPtr_non_texture (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (p : SymPtr) (hp : symPtrIsTexture p = false) :
    ∀ idx d sh hf tt, evalSymPtr O mm env irE hist p ≠ some (.texture idx d sh hf tt) := by
  intro idx d sh hf tt heq
  cases p with
  | scratch _ _ => simp only [evalSymPtr] at heq; split at heq <;> cases heq
  | constBuf _ _ => simp only [evalSymPtr] at heq; split at heq <;> cases heq
  | constBank _ _ _ => simp only [evalSymPtr] at heq; split at heq <;> cases heq
  | constBankChain _ _ =>
    simp only [evalSymPtr] at heq
    split at heq
    · split at heq <;> cases heq
    · cases heq
  | constBankDyn _ _ _ => simp only [evalSymPtr] at heq; split at heq <;> cases heq
  | runtimeUniform _ _ => simp only [evalSymPtr] at heq; cases heq
  | rawStream _ _ => simp only [evalSymPtr] at heq; split at heq <;> cases heq
  | funcConst _ => simp only [evalSymPtr] at heq; cases heq
  | texture _ _ _ _ _ => cases hp
  | sampler _ => simp only [evalSymPtr] at heq; cases heq

theorem evalSymVal_symAirCall (O : ExtOracle) (hL : LawfulOracle O) (mm : MathMode)
    (env : RuntimeEnv) (cfg : IrModuleCfg) (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (vlk : Nat → Nat → Nat) (hVlk : vlkSound O irE vlk)
    (hEnv : envWellTyped O cfg env)
    (fnName : String) (symArgs : List SymVal) (res : SymVal)
    (hCall : symAirCall mm vlk fnName symArgs = some (some res)) :
    evalAirCall O fnName (symArgs.map (evalSymVal O mm env irE hist)) =
      some (evalSymVal O mm env irE hist res) := by
  have hSmpLen := hEnv.2.2.2.2.2.2.2.2.2.2.2.2.2.2.1
  have hArgVec : ∀ i, ((symArgs.map (evalSymVal O mm env irE hist)).getD i (.vec [])).asVec =
      evalSymV O mm env irE hist ((symArgs.getD i (.vec [])).asVec) := by
    intro i
    simp only [List.getD, List.getElem?_map]
    cases h : symArgs[i]? with
    | none => simp [evalSymV, AirVal.asVec, SymVal.asVec]
    | some v =>
      cases v with
      | ptr p =>
        simp only [Option.map_some, Option.getD_some, evalSymVal, SymVal.asVec]
        cases evalSymPtr O mm env irE hist p <;> rfl
      | vec v => simp [evalSymVal, evalSymV, AirVal.asVec, SymVal.asVec]
      | agg fs => simp [evalSymVal, evalSymV, AirVal.asVec, SymVal.asVec]
  have hArgPtr : ∀ i, ((symArgs.map (evalSymVal O mm env irE hist)).getD i (.vec [])).asPtr =
      match (symArgs.getD i (.vec [])).asPtr with
      | some p => evalSymPtr O mm env irE hist p
      | none => none := by
    intro i
    simp only [List.getD, List.getElem?_map]
    cases h : symArgs[i]? with
    | none => simp [AirVal.asPtr, SymVal.asPtr]
    | some v =>
      cases v with
      | ptr p =>
        simp only [Option.map_some, Option.getD_some, evalSymVal, SymVal.asPtr]
        cases evalSymPtr O mm env irE hist p <;> rfl
      | vec _ | agg _ => simp [evalSymVal, AirVal.asPtr, SymVal.asPtr]
  have hZip2 : ∀ (fS : SymS → SymS → SymS) (fV : SVal → SVal → SVal)
      (hF : ∀ x y, evalSymS O mm env irE hist (fS x y) = fV (evalSymS O mm env irE hist x) (evalSymS O mm env irE hist y))
      (xs ys : List SymS),
      List.zipWith fV (evalSymV O mm env irE hist xs) (evalSymV O mm env irE hist ys) =
        evalSymV O mm env irE hist (List.zipWith fS xs ys) := by
    intro fS fV hF xs
    induction xs with
    | nil => intro ys; simp [evalSymV]
    | cons x xr ih =>
      intro ys; cases ys with
      | nil => simp [evalSymV]
      | cons y yr =>
        simp only [evalSymV, List.map_cons, List.zipWith_cons_cons, hF x y]
        exact congrArg (List.cons _) (ih yr)
  have hZip3 : ∀ (fS : SymS → SymS → SymS → SymS) (fV : SVal → SVal → SVal → SVal)
      (hF : ∀ x y z, evalSymS O mm env irE hist (fS x y z) =
        fV (evalSymS O mm env irE hist x) (evalSymS O mm env irE hist y) (evalSymS O mm env irE hist z))
      (xs ys zs : List SymS),
      zipWith3 fV (evalSymV O mm env irE hist xs) (evalSymV O mm env irE hist ys) (evalSymV O mm env irE hist zs) =
        evalSymV O mm env irE hist (symZipWith3 fS xs ys zs) := by
    intro fS fV hF xs
    induction xs with
    | nil => intro ys zs; simp [symZipWith3, zipWith3, evalSymV]
    | cons x xr ih =>
      intro ys zs; cases ys with
      | nil => simp [symZipWith3, zipWith3, evalSymV]
      | cons y yr => cases zs with
        | nil => simp [symZipWith3, zipWith3, evalSymV]
        | cons z zr =>
          simp only [evalSymV, List.map_cons, symZipWith3, zipWith3, hF x y z]
          exact congrArg (List.cons _) (ih yr zr)
  have hMapF32 : ∀ (op : SymUnaryOp) (f : F32Bits → F32Bits)
      (hf : ∀ x, evalSymUnary O op x = match x with | .vF32 v => .vF32 (f v) | _ => .vUndef)
      (i : Nat),
      ((symArgs.map (evalSymVal O mm env irE hist)).getD i (AirVal.vec [])).asVec.map
        (fun s => match s with | .vF32 v => .vF32 (f v) | _ => .vUndef) =
      evalSymV O mm env irE hist (((symArgs.getD i (SymVal.vec [])).asVec).map (.un op)) := by
    intro op f hf i
    rw [hArgVec i]
    simp only [evalSymV, List.map_map, Function.comp_def, evalSymS, hf]
  unfold symAirCall at hCall
  unfold evalAirCall
  by_cases hDisc : (fnName == "air.discard_fragment") = true
  · simp [hDisc] at hCall
  simp only [hDisc, Bool.false_eq_true, ↓reduceIte] at hCall ⊢
  by_cases h : fnName.startsWith "air.fabs" = true
  · simp only [h, ↓reduceIte] at hCall ⊢
    by_cases hf : fnName.endsWith "f16" = true
    · simp only [hf, ↓reduceIte, Option.some.injEq] at hCall ⊢; subst hCall
      simp only [evalSymVal, hArgVec, evalSymV, List.map_map, Function.comp_def, evalSymS]
      congr 2; funext x; cases evalSymS O mm env irE hist x <;> rfl
    · simp only [hf, Bool.false_eq_true, ↓reduceIte, Option.some.injEq] at hCall ⊢; subst hCall
      simp only [evalSymVal]; exact congrArg AirVal.vec (hMapF32 .fabs O.fabs (fun x => by cases x <;> rfl) 0)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall ⊢
  by_cases h : fnName.startsWith "air.fast_rsqrt" = true
  · simp only [h, ↓reduceIte, Option.some.injEq] at hCall ⊢; subst hCall
    have h1 : evalSymV O mm env irE hist (((symArgs.getD 0 (SymVal.vec [])).asVec).map (mkRsqVlk mm vlk)) =
        evalSymV O mm env irE hist (((symArgs.getD 0 (SymVal.vec [])).asVec).map (.un .frsq)) := by
      simp only [evalSymV, List.map_map, Function.comp_def, evalSymS_mkRsqVlk O hL mm env irE hist vlk hVlk]
    simp only [evalSymVal, h1]; exact congrArg AirVal.vec (hMapF32 .frsq O.frsq (fun x => by cases x <;> rfl) 0)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall ⊢
  by_cases h : fnName.startsWith "air.fast_sqrt" = true
  · simp only [h, ↓reduceIte, Option.some.injEq] at hCall ⊢; subst hCall
    have h1 : evalSymV O mm env irE hist (((symArgs.getD 0 (SymVal.vec [])).asVec).map mkSqrt) =
        evalSymV O mm env irE hist (((symArgs.getD 0 (SymVal.vec [])).asVec).map (.un .fsqrt)) := by
      simp only [evalSymV, List.map_map, Function.comp_def, evalSymS_mkSqrt O hL]
    simp only [evalSymVal, h1]; exact congrArg AirVal.vec (hMapF32 .fsqrt O.fsqrt (fun x => by cases x <;> rfl) 0)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall ⊢
  by_cases h : fnName.startsWith "air.fast_exp2" = true
  · simp only [h, ↓reduceIte, Option.some.injEq] at hCall ⊢; subst hCall
    have h1 : evalSymV O mm env irE hist (((symArgs.getD 0 (SymVal.vec [])).asVec).map (mkExp2Vlk mm vlk)) =
        evalSymV O mm env irE hist (((symArgs.getD 0 (SymVal.vec [])).asVec).map (.un .fexp2)) := by
      simp only [evalSymV, List.map_map, Function.comp_def, evalSymS_mkExp2Vlk O hL mm env irE hist vlk hVlk]
    simp only [evalSymVal, h1]; exact congrArg AirVal.vec (hMapF32 .fexp2 O.fexp2 (fun x => by cases x <;> rfl) 0)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall ⊢
  by_cases h : fnName.startsWith "air.fast_log2" = true
  · simp only [h, ↓reduceIte, Option.some.injEq] at hCall ⊢; subst hCall
    have h1 : evalSymV O mm env irE hist (((symArgs.getD 0 (SymVal.vec [])).asVec).map (mkLog2Vlk mm vlk)) =
        evalSymV O mm env irE hist (((symArgs.getD 0 (SymVal.vec [])).asVec).map (.un .flog2)) := by
      simp only [evalSymV, List.map_map, Function.comp_def, evalSymS_mkLog2Vlk O hL mm env irE hist vlk hVlk]
    simp only [evalSymVal, h1]; exact congrArg AirVal.vec (hMapF32 .flog2 O.flog2 (fun x => by cases x <;> rfl) 0)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall ⊢
  by_cases h : fnName.startsWith "air.fast_fract" = true
  · simp only [h, ↓reduceIte, Option.some.injEq] at hCall ⊢; subst hCall
    simp only [evalSymVal]; exact congrArg AirVal.vec (hMapF32 .ffrc O.ffrc (fun x => by cases x <;> rfl) 0)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall ⊢
  by_cases h : fnName.startsWith "air.fast_sin" = true
  · simp only [h, ↓reduceIte, Option.some.injEq] at hCall ⊢; subst hCall
    simp only [evalSymVal]; exact congrArg AirVal.vec (hMapF32 .fsin O.fsin (fun x => by cases x <;> rfl) 0)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall ⊢
  by_cases h : fnName.startsWith "air.fast_cos" = true
  · simp only [h, ↓reduceIte, Option.some.injEq] at hCall ⊢; subst hCall
    simp only [evalSymVal]; exact congrArg AirVal.vec (hMapF32 .fcos O.fcos (fun x => by cases x <;> rfl) 0)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall ⊢
  by_cases h : fnName.startsWith "air.fast_floor" = true
  · simp only [h, ↓reduceIte, Option.some.injEq] at hCall ⊢; subst hCall
    simp only [evalSymVal]; exact congrArg AirVal.vec (hMapF32 .ffloor O.ffloor (fun x => by cases x <;> rfl) 0)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall ⊢
  by_cases h : fnName.startsWith "air.fast_round" = true
  · simp only [h, ↓reduceIte, Option.some.injEq] at hCall ⊢; subst hCall
    have h1 : evalSymV O mm env irE hist (((symArgs.getD 0 (SymVal.vec [])).asVec).map mkFround) =
        evalSymV O mm env irE hist (((symArgs.getD 0 (SymVal.vec [])).asVec).map (.un .fround)) := by
      simp only [evalSymV, List.map_map, Function.comp_def, evalSymS_mkFround O hL]
    simp only [evalSymVal, h1]; exact congrArg AirVal.vec (hMapF32 .fround O.fround (fun x => by cases x <;> rfl) 0)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall ⊢
  by_cases h : fnName.startsWith "air.saturate" = true
  · simp only [h, ↓reduceIte] at hCall ⊢
    by_cases hf : fnName.endsWith "f16" = true
    · simp only [hf, ↓reduceIte, Option.some.injEq] at hCall ⊢; subst hCall
      simp only [evalSymVal, hArgVec, evalSymV, List.map_map, Function.comp_def, evalSymS]
      congr 2; funext x; cases evalSymS O mm env irE hist x <;> rfl
    · simp only [hf, Bool.false_eq_true, ↓reduceIte, Option.some.injEq] at hCall ⊢; subst hCall
      simp only [evalSymVal]; exact congrArg AirVal.vec (hMapF32 .fsat O.fsat (fun x => by cases x <;> rfl) 0)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall ⊢
  by_cases h : fnName.startsWith "air.dfdx" = true
  · simp only [h, ↓reduceIte, Option.some.injEq] at hCall ⊢; subst hCall
    simp only [evalSymVal]; exact congrArg AirVal.vec (hMapF32 .fddx O.fddx (fun x => by cases x <;> rfl) 0)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall ⊢
  by_cases h : fnName.startsWith "air.dfdy" = true
  · simp only [h, ↓reduceIte, Option.some.injEq] at hCall ⊢; subst hCall
    simp only [evalSymVal]; exact congrArg AirVal.vec (hMapF32 .fddy O.fddy (fun x => by cases x <;> rfl) 0)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall ⊢
  by_cases h : fnName.startsWith "air.fast_fmin" = true
  · simp only [h, ↓reduceIte] at hCall ⊢
    by_cases hf : fnName.endsWith "f16" = true
    · simp only [hf, ↓reduceIte, Option.some.injEq] at hCall ⊢; subst hCall
      simp only [evalSymVal, hArgVec]
      congr 2; exact hZip2 (.bin .fmin16) (fun x y => match x, y with | .vF16 a, .vF16 b => .vF16 (O.fmin16 a b) | _, _ => .vUndef)
        (fun x y => by simp only [evalSymS, evalSymBinary]; cases evalSymS O mm env irE hist x <;> cases evalSymS O mm env irE hist y <;> rfl) _ _
    · simp only [hf, Bool.false_eq_true, ↓reduceIte, Option.some.injEq] at hCall ⊢; subst hCall
      simp only [evalSymVal, hArgVec]
      congr 2; exact hZip2 (mkFminVlk mm vlk) (fun x y => match x, y with | .vF32 a, .vF32 b => .vF32 (O.fmin a b) | _, _ => .vUndef)
        (fun x y => by rw [evalSymS_mkFminVlk O hL mm env irE hist vlk hVlk]; simp only [evalSymS, evalSymBinary]; cases evalSymS O mm env irE hist x <;> cases evalSymS O mm env irE hist y <;> rfl) _ _
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall ⊢
  by_cases h : fnName.startsWith "air.fast_fmax" = true
  · simp only [h, ↓reduceIte] at hCall ⊢
    by_cases hf : fnName.endsWith "f16" = true
    · simp only [hf, ↓reduceIte, Option.some.injEq] at hCall ⊢; subst hCall
      simp only [evalSymVal, hArgVec]
      congr 2; exact hZip2 (.bin .fmax16) (fun x y => match x, y with | .vF16 a, .vF16 b => .vF16 (O.fmax16 a b) | _, _ => .vUndef)
        (fun x y => by simp only [evalSymS, evalSymBinary]; cases evalSymS O mm env irE hist x <;> cases evalSymS O mm env irE hist y <;> rfl) _ _
    · simp only [hf, Bool.false_eq_true, ↓reduceIte, Option.some.injEq] at hCall ⊢; subst hCall
      simp only [evalSymVal, hArgVec]
      congr 2; exact hZip2 (.bin .fmax) (fun x y => match x, y with | .vF32 a, .vF32 b => .vF32 (O.fmax a b) | _, _ => .vUndef)
        (fun x y => by simp only [evalSymS, evalSymBinary]; cases evalSymS O mm env irE hist x <;> cases evalSymS O mm env irE hist y <;> rfl) _ _
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall ⊢
  by_cases h : fnName.startsWith "air.fma" = true
  · simp only [h, ↓reduceIte] at hCall ⊢
    by_cases hf : fnName.endsWith "f16" = true
    · simp only [hf, ↓reduceIte, Option.some.injEq] at hCall ⊢; subst hCall
      simp only [evalSymVal, hArgVec]
      congr 2; exact hZip3 (mkFma16 mm) (fun x y z => match x, y, z with | .vF16 a, .vF16 b, .vF16 c => .vF16 (O.fma16 a b c) | _, _, _ => .vUndef)
        (fun x y z => by rw [evalSymS_mkFma16 O hL]; simp only [evalSymS, evalSymTernary]; cases evalSymS O mm env irE hist x <;> cases evalSymS O mm env irE hist y <;> cases evalSymS O mm env irE hist z <;> rfl) _ _ _
    · simp only [hf, Bool.false_eq_true, ↓reduceIte, Option.some.injEq] at hCall ⊢; subst hCall
      simp only [evalSymVal, hArgVec]
      congr 2; exact hZip3 (mkFma mm) (fun x y z => match x, y, z with | .vF32 a, .vF32 b, .vF32 c => .vF32 (O.fma a b c) | _, _, _ => .vUndef)
        (fun x y z => by rw [evalSymS_mkFma O hL]; simp only [evalSymS, evalSymTernary]; cases evalSymS O mm env irE hist x <;> cases evalSymS O mm env irE hist y <;> cases evalSymS O mm env irE hist z <;> rfl) _ _ _
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall ⊢
  by_cases h : (fnName == "air.dot.v2f32" || fnName == "air.dot.v2f16") = true
  · simp only [h, ↓reduceIte, Option.some.injEq] at hCall ⊢; subst hCall
    simp only [evalSymVal, evalSymV, List.map_cons, List.map_nil, evalSymS, hArgVec, ← evalSymS_getD_map, evalFdot2S]
    cases evalSymS O mm env irE hist ((symArgs.getD 0 (.vec [])).asVec.getD 0 sUndef) <;>
    cases evalSymS O mm env irE hist ((symArgs.getD 0 (.vec [])).asVec.getD 1 sUndef) <;>
    cases evalSymS O mm env irE hist ((symArgs.getD 1 (.vec [])).asVec.getD 0 sUndef) <;>
    cases evalSymS O mm env irE hist ((symArgs.getD 1 (.vec [])).asVec.getD 1 sUndef) <;> rfl
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall ⊢
  by_cases h : (fnName == "air.dot.v3f32" || fnName == "air.dot.v3f16") = true
  · simp only [h, ↓reduceIte, Option.some.injEq] at hCall ⊢; subst hCall
    simp only [evalSymVal, evalSymV, List.map_cons, List.map_nil, evalSymS, hArgVec, ← evalSymS_getD_map, evalFdot3S]
    repeat (first | rfl | (cases evalSymS O mm env irE hist _))
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall ⊢
  by_cases h : (fnName == "air.dot.v4f32" || fnName == "air.dot.v4f16") = true
  · simp only [h, ↓reduceIte, Option.some.injEq] at hCall ⊢; subst hCall
    simp only [evalSymVal, evalSymV, List.map_cons, List.map_nil, evalSymS, hArgVec, ← evalSymS_getD_map, evalFdot4S]
    repeat (first | rfl | (cases evalSymS O mm env irE hist _))
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall ⊢
  by_cases h : fnName.startsWith "air.get_width_" = true
  · simp only [h, ↓reduceIte] at hCall ⊢
    rw [hArgPtr 0]
    cases hp : (symArgs.getD 0 (SymVal.vec [])).asPtr with
    | none => rw [hp] at hCall; injection hCall with h1; injection h1 with h2; subst h2; rfl
    | some p =>
      cases p
      case texture idx isD isSh isHf tt =>
        rw [hp] at hCall; injection hCall with h1; injection h1 with h2; subst h2; rfl
      all_goals
        rw [hp] at hCall; injection hCall with h1; injection h1 with h2; subst h2; dsimp only
        first
        | rfl
        | (split
           · rename_i hEq
             exact absurd hEq (evalSymPtr_non_texture O mm env irE hist _ rfl _ _ _ _ _)
           · rfl)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall ⊢
  by_cases h : fnName.startsWith "air.get_height_" = true
  · simp only [h, ↓reduceIte] at hCall ⊢
    rw [hArgPtr 0]
    cases hp : (symArgs.getD 0 (SymVal.vec [])).asPtr with
    | none => rw [hp] at hCall; injection hCall with h1; injection h1 with h2; subst h2; rfl
    | some p =>
      cases p
      case texture idx isD isSh isHf tt =>
        rw [hp] at hCall; injection hCall with h1; injection h1 with h2; subst h2; rfl
      all_goals
        rw [hp] at hCall; injection hCall with h1; injection h1 with h2; subst h2; dsimp only
        first
        | rfl
        | (split
           · rename_i hEq
             exact absurd hEq (evalSymPtr_non_texture O mm env irE hist _ rfl _ _ _ _ _)
           · rfl)
  simp only [h, Bool.false_eq_true, ↓reduceIte] at hCall ⊢
  by_cases h : (fnName.startsWith "air.sample_" || fnName.startsWith "air.gather_") = true
  · simp only [h, ↓reduceIte] at hCall ⊢
    rw [hArgPtr 0]
    cases hp : (symArgs.getD 0 (SymVal.vec [])).asPtr with
    | none => rw [hp] at hCall; injection hCall with h1; injection h1 with h2; subst h2; rfl
    | some p =>
      cases p with
      | texture idx isD isSh isHf tt =>
        rw [hp] at hCall
        simp only [evalSymPtr] at hCall ⊢
        have h4Vec : ∀ (key : SampleKey),
            (List.range 4).map (fun lane => (O.sampleTex key).getD lane .vUndef) = O.sampleTex key := by
          intro key
          apply List.ext_getElem
          · simp [hSmpLen key]
          · intro i h1 h2
            simp only [List.getElem_map, List.getElem_range, List.getD, List.getElem?_eq_getElem h2, Option.getD_some]
        by_cases hG : fnName.startsWith "air.gather_" = true
        · simp only [hG, ↓reduceIte] at hCall ⊢
          by_cases hLen : (symArgs.getD (if isD then 3 else 2) (SymVal.vec [])).asVec.length ≤ 4
          · simp only [hLen, ↓reduceIte, Option.some.injEq] at hCall; subst hCall
            simp only [evalSymVal, List.map_cons, List.map_nil, hArgVec]
            have hM : evalSymV O mm env irE hist ((List.range 4).map (fun lane =>
                mkSampleSym idx .fetch4 tt isD false false ((symArgs.getD (if isD then 3 else 2) (SymVal.vec [])).asVec) none none none lane)) =
                (List.range 4).map (fun lane => (O.sampleTex
                  { samplerIdx := idx, kind := .fetch4, texType := tt, isDepth := isD, isShadow := false, isHalf := false,
                    coord := evalSymV O mm env irE hist ((symArgs.getD (if isD then 3 else 2) (SymVal.vec [])).asVec),
                    biasOrLod := none, ddx := none, ddy := none }).getD lane .vUndef) := by
              simp only [evalSymV, List.map_map, Function.comp_def]
              apply List.map_congr_left; intro lane _
              exact evalSymS_symSampleMeta O mm env irE hist idx .fetch4 tt isD false false _ none none none lane none hLen rfl (by simp)
            rw [hM, h4Vec]
          · simp only [hLen, ↓reduceIte] at hCall; cases hCall
        · simp only [hG, Bool.false_eq_true, ↓reduceIte] at hCall ⊢
          cases isSh
          · simp only [Bool.false_eq_true, ↓reduceIte] at hCall ⊢
            by_cases hGr : (fnName.splitOn "_grad").length > 1
            · simp only [hGr, ↓reduceIte] at hCall ⊢
              by_cases hCond :
                  (symArgs.getD (if isD then 3 else 2) (SymVal.vec [])).asVec.length ≤ 4 ∧
                  0 < (symArgs.getD ((if isD then 3 else 2) + 1) (SymVal.vec [])).asVec.length ∧
                  (symArgs.getD ((if isD then 3 else 2) + 1) (SymVal.vec [])).asVec.length =
                    (symArgs.getD ((if isD then 3 else 2) + 2) (SymVal.vec [])).asVec.length ∧
                  (symArgs.getD ((if isD then 3 else 2) + 1) (SymVal.vec [])).asVec.length ≤ 3
              · rcases hCond with ⟨hCL, hPos, hDEq, hDL⟩
                have hT : (decide ((symArgs.getD (if isD then 3 else 2) (SymVal.vec [])).asVec.length ≤ 4) &&
                    decide (0 < (symArgs.getD ((if isD then 3 else 2) + 1) (SymVal.vec [])).asVec.length) &&
                    ((symArgs.getD ((if isD then 3 else 2) + 1) (SymVal.vec [])).asVec.length ==
                      (symArgs.getD ((if isD then 3 else 2) + 2) (SymVal.vec [])).asVec.length) &&
                    decide ((symArgs.getD ((if isD then 3 else 2) + 1) (SymVal.vec [])).asVec.length ≤ 3)) = true := by
                  simp only [decide_eq_true hCL, decide_eq_true hPos, decide_eq_true hDL,
                             beq_iff_eq.mpr hDEq, Bool.and_self]
                rw [hT] at hCall
                simp only [↓reduceIte, Option.some.injEq] at hCall; subst hCall
                cases isD
                · simp only [Bool.false_eq_true, ↓reduceIte, evalSymVal, List.map_cons, List.map_nil, hArgVec]
                  have hM : evalSymV O mm env irE hist ((List.range 4).map (fun lane =>
                      mkSampleSym idx .grad tt false false isHf
                        ((symArgs.getD 2 (SymVal.vec [])).asVec) none
                        (some ((symArgs.getD 3 (SymVal.vec [])).asVec))
                        (some ((symArgs.getD 4 (SymVal.vec [])).asVec)) lane)) =
                      (List.range 4).map (fun lane => (O.sampleTex
                        { samplerIdx := idx, kind := .grad, texType := tt, isDepth := false, isShadow := false, isHalf := isHf,
                          coord := evalSymV O mm env irE hist ((symArgs.getD 2 (SymVal.vec [])).asVec),
                          biasOrLod := none,
                          ddx := some (evalSymV O mm env irE hist ((symArgs.getD 3 (SymVal.vec [])).asVec)),
                          ddy := some (evalSymV O mm env irE hist ((symArgs.getD 4 (SymVal.vec [])).asVec)) }).getD lane .vUndef) := by
                    simp only [evalSymV, List.map_map, Function.comp_def]
                    apply List.map_congr_left; intro lane _
                    exact evalSymS_symSampleMeta O mm env irE hist idx .grad tt false false isHf _ none (some _) (some _) lane none hCL rfl
                      (fun dx dy hx hy => by cases hx; cases hy; exact ⟨hPos, hDEq, hDL⟩)
                  rw [hM, h4Vec]
                · simp only [↓reduceIte, evalSymVal, List.map_cons, List.map_nil, hArgVec]
                  have h0 := evalSymS_symSampleMeta O mm env irE hist idx .grad tt true false false
                    ((symArgs.getD 3 (SymVal.vec [])).asVec) none
                    (some ((symArgs.getD 4 (SymVal.vec [])).asVec))
                    (some ((symArgs.getD 5 (SymVal.vec [])).asVec)) 0 none hCL rfl
                    (fun dx dy hx hy => by cases hx; cases hy; exact ⟨hPos, hDEq, hDL⟩)
                  simp only [evalSymV, List.map_cons, List.map_nil, h0, Option.map_some, Option.map_none]
              · simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at hCall
                rw [ite_eq_right (fun ⟨⟨⟨h1, h2⟩, h3⟩, h4⟩ => hCond ⟨h1, h2, h3, h4⟩)] at hCall
                cases hCall
            · simp only [hGr, ↓reduceIte] at hCall ⊢
              by_cases hCond :
                  (symArgs.getD (if isD then 3 else 2) (SymVal.vec [])).asVec.length ≤ 4 ∧
                  isBoolConstSym ((symArgs.getD (if tt == TexType.cube then 3 else if isD then 6 else 5) (SymVal.vec [])).asVec.getD 0 sUndef) = true
              · rcases hCond with ⟨hCL, hIsB⟩
                have hBoolEq := eval_isBoolConstSym_eq O mm env irE hist
                  ((symArgs.getD (if tt == TexType.cube then 3 else if isD then 6 else 5) (SymVal.vec [])).asVec) hIsB
                simp only [hCL, hIsB, decide_true, Bool.and_self, ↓reduceIte, Option.some.injEq] at hCall; subst hCall
                cases isD
                · simp only [Bool.false_eq_true, ↓reduceIte] at hBoolEq ⊢
                  simp only [evalSymVal, List.map_cons, List.map_nil, hArgVec, hBoolEq]
                  have hM : evalSymV O mm env irE hist ((List.range 4).map (fun lane =>
                      mkSampleSym idx
                        (if ((symArgs.getD (if tt == TexType.cube then 3 else 5) (SymVal.vec [])).asVec.getD 0 sUndef == sBool true) then .lod else .plain)
                        tt false false isHf
                        ((symArgs.getD 2 (SymVal.vec [])).asVec)
                        (some ((symArgs.getD ((if tt == TexType.cube then 3 else 5) + 1) (SymVal.vec [])).asVec.getD 0 sUndef))
                        none none lane)) =
                      (List.range 4).map (fun lane => (O.sampleTex
                        { samplerIdx := idx,
                          kind := if ((symArgs.getD (if tt == TexType.cube then 3 else 5) (SymVal.vec [])).asVec.getD 0 sUndef == sBool true) then .lod else .plain,
                          texType := tt, isDepth := false, isShadow := false, isHalf := isHf,
                          coord := evalSymV O mm env irE hist ((symArgs.getD 2 (SymVal.vec [])).asVec),
                          biasOrLod := some (evalSymS O mm env irE hist ((symArgs.getD ((if tt == TexType.cube then 3 else 5) + 1) (SymVal.vec [])).asVec.getD 0 sUndef)),
                          ddx := none, ddy := none }).getD lane .vUndef) := by
                    simp only [evalSymV, List.map_map, Function.comp_def]
                    apply List.map_congr_left; intro lane _
                    exact evalSymS_symSampleMeta O mm env irE hist idx _ tt false false isHf _ (some _) none none lane none hCL rfl (by simp)
                  rw [hM, h4Vec, evalSymS_getD_map]
                · simp only [↓reduceIte] at hBoolEq ⊢
                  simp only [evalSymVal, List.map_cons, List.map_nil, hArgVec, hBoolEq]
                  have h0 := evalSymS_symSampleMeta O mm env irE hist idx
                    (if ((symArgs.getD (if tt == TexType.cube then 3 else 6) (SymVal.vec [])).asVec.getD 0 sUndef == sBool true) then .lod else .plain)
                    tt true false false ((symArgs.getD 3 (SymVal.vec [])).asVec)
                    (some ((symArgs.getD ((if tt == TexType.cube then 3 else 6) + 1) (SymVal.vec [])).asVec.getD 0 sUndef))
                    none none 0 none hCL rfl (by simp)
                  simp only [evalSymV, List.map_cons, List.map_nil, h0, Option.map_some, Option.map_none]
                  have hG0 : ∀ (xs : List SymS),
                      (List.map (evalSymS O mm env irE hist) xs).getD 0 .vUndef =
                      evalSymS O mm env irE hist (xs.getD 0 sUndef) :=
                    fun xs => evalSymS_getD_map O mm env irE hist xs 0
                  simp only [hG0]
              · simp only [Bool.and_eq_true, decide_eq_true_eq] at hCall
                rw [ite_eq_right hCond] at hCall
                cases hCall
          · simp only [↓reduceIte] at hCall ⊢
            by_cases hCond :
                (symArgs.getD 3 (SymVal.vec [])).asVec.length ≤ 4 ∧
                isBoolConstSym ((symArgs.getD 7 (SymVal.vec [])).asVec.getD 0 sUndef) = true
            · rcases hCond with ⟨hCL, hIsB⟩
              have hBoolEq := eval_isBoolConstSym_eq O mm env irE hist ((symArgs.getD 7 (SymVal.vec [])).asVec) hIsB
              simp only [hCL, hIsB, decide_true, Bool.and_self, ↓reduceIte, Option.some.injEq] at hCall; subst hCall
              simp only [evalSymVal, List.map_cons, List.map_nil, hArgVec]
              rw [hBoolEq]
              have h0 := evalSymS_symSampleMeta O mm env irE hist idx
                (if ((symArgs.getD 7 (SymVal.vec [])).asVec.getD 0 sUndef == sBool true) then .lod else .plain)
                tt true true false ((symArgs.getD 3 (SymVal.vec [])).asVec)
                (some ((symArgs.getD 8 (SymVal.vec [])).asVec.getD 0 sUndef))
                none none 0 (some ((symArgs.getD 4 (SymVal.vec [])).asVec.getD 0 sUndef)) hCL rfl (by simp)
              simp only [evalSymV, List.map_cons, List.map_nil, h0, Option.map_some, Option.map_none]
              have hG : ∀ (xs : List SymS),
                  (List.map (evalSymS O mm env irE hist) xs).getD 0 .vUndef =
                  evalSymS O mm env irE hist (xs.getD 0 sUndef) :=
                fun xs => evalSymS_getD_map O mm env irE hist xs 0
              simp only [hG]
            · have hF : (decide ((symArgs.getD 3 (SymVal.vec [])).asVec.length ≤ 4) &&
                  isBoolConstSym ((symArgs.getD 7 (SymVal.vec [])).asVec.getD 0 sUndef)) = false := by
                rw [Bool.eq_false_iff]; intro hT
                simp only [Bool.and_eq_true, decide_eq_true_eq] at hT
                exact hCond hT
              rw [hF] at hCall; simp only [Bool.false_eq_true, ↓reduceIte] at hCall; cases hCall
      | _ =>
        rw [hp] at hCall; injection hCall with h1; injection h1 with h2; subst h2; dsimp only
        first
        | rfl
        | (split
           · rename_i hEq
             exact absurd hEq (evalSymPtr_non_texture O mm env irE hist _ rfl _ _ _ _ _)
           · rfl)
  · simp [h] at hCall

theorem symAirState_scratch_ty (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (sc0 : Nat → Nat → VecVal)
    (hSc0 : ∀ sid idx lane, svalHasScalar .float32 ((sc0 sid idx).getD lane .vUndef))
    (log : List ScratchWrite) :
    (∀ w ∈ log, ∀ s ∈ [w.v0, w.v1, w.v2, w.v3],
      ∀ hist, (∀ sid ver idx lane, svalHasScalar .float32 ((hist sid ver idx).getD lane .vUndef)) →
      svalHasScalar .float32 (evalSymS O mm env irE hist s)) →
    ∀ sid ver idx lane,
      svalHasScalar .float32 (((evalScratchHistory O mm env irE sc0 log).2 sid ver idx).getD lane .vUndef) := by
  induction log with
  | nil =>
    intro _ sid _ idx lane; exact hSc0 sid idx lane
  | cons w rest ih =>
    intro hW sid ver idx lane
    have hRest := ih (fun w' hw' => hW w' (List.mem_cons_of_mem w hw'))
    simp only [evalScratchHistory]
    split
    · exact hRest sid ver idx lane
    · unfold applyScratchStep
      cases evalSymS O mm env irE (evalScratchHistory O mm env irE sc0 rest).2 w.idx with
      | vI32 i =>
        dsimp only
        unfold setScratch
        split
        · match lane with
          | 0 => exact hW w (List.mem_cons_self ..) w.v0 (by simp) _ hRest
          | 1 => exact hW w (List.mem_cons_self ..) w.v1 (by simp) _ hRest
          | 2 => exact hW w (List.mem_cons_self ..) w.v2 (by simp) _ hRest
          | 3 => exact hW w (List.mem_cons_self ..) w.v3 (by simp) _ hRest
          | _ + 4 => simp [List.getD, svalHasScalar]
        · exact hRest sid _ idx lane
      | _ => exact hRest sid _ idx lane

end Dxmt9AirValidator
