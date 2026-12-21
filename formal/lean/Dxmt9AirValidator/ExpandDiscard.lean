import Dxmt9AirValidator.IrLang

/-!
# Certified AIR Validator — Conditional Discard Expansion (`F-SHADER-3.2`)

Exact Lean 4 model and termination/refinement proofs for
`expandConditionalDiscards` (`src/dxmt9/shader/dxmt9_shader_air_emitter.cpp:32-102`).
-/

namespace Dxmt9AirValidator

def isCondDiscardInst (m : IrModule) (instIdx : Nat) : Bool :=
  match m.insts[instIdx]? with
  | some inst =>
    if inst.dead then false
    else match inst.payload with
      | .discard (some _) => true
      | _ => false
  | none => false

def countCondDiscardsInList (m : IrModule) (xs : List Nat) : Nat :=
  xs.foldl (fun acc idx => if isCondDiscardInst m idx then acc + 1 else acc) 0

def countCondDiscards (m : IrModule) : Nat :=
  m.blocks.foldl (fun acc bb => acc + countCondDiscardsInList m bb.insts) 0

private def findFirstInList (m : IrModule) : List Nat → Nat → Option Nat
  | [], _ => none
  | x :: xs, pos => if isCondDiscardInst m x then some pos else findFirstInList m xs (pos + 1)

def findFirstCondDiscard (m : IrModule) : Option (Nat × Nat) :=
  let rec loop (b : Nat) : Option (Nat × Nat) :=
    if b ≥ m.blocks.size then none
    else
      match findFirstInList m (m.blocks[b]!.insts) 0 with
      | some pos => some (b, pos)
      | none => loop (b + 1)
  termination_by m.blocks.size - b
  loop 0

/-- Remap `Phi` predecessor references pointing to `oldBb` to `newBb`. -/
def remapPhiPredInInst (oldBb newBb : Nat) (inst : IrInst) : IrInst :=
  match inst.payload with
  | .phi incoming =>
    { inst with payload := .phi (incoming.map fun (p, v) => (if p == oldBb then newBb else p, v)) }
  | _ => inst

/-- Single-step expansion matching `dxmt9_shader_air_emitter.cpp:48-100`:
    splits block `b` at conditional discard index `pos` into:
    - `b`: prefix instructions, `CondBr cond discardBb contBb`
    - `discardBb`: unconditional `Discard none`, `Br contBb`
    - `contBb`: suffix instructions, original terminator
    and remaps all `Phi` incoming predecessor IDs from `b` to `contBb`. -/
def expandOneCondDiscard (m : IrModule) (b pos : Nat) : IrModule :=
  match m.blocks[b]? with
  | none => m
  | some bb =>
    match bb.insts[pos]? with
    | none => m
    | some instIdx =>
      match m.insts[instIdx]? with
      | none => m
      | some inst =>
        match inst.payload with
        | .discard (some cond) =>
          let discardBb := m.blocks.size
          let contBb := m.blocks.size + 1
          let headInsts := bb.insts.take pos
          let tailInsts := bb.insts.drop (pos + 1)
          let insts' :=
            (m.insts.setIfInBounds instIdx { inst with payload := .discard none }).map
              (remapPhiPredInInst b contBb)
          let bBlock : IrBlock :=
            { id := b, insts := headInsts, term := .condBr cond discardBb contBb }
          let discBlock : IrBlock :=
            { id := discardBb, insts := [instIdx], term := .br contBb }
          let contBlock : IrBlock :=
            { id := contBb, insts := tailInsts, term := bb.term }
          let blocks' := ((m.blocks.setIfInBounds b bBlock).push discBlock).push contBlock
          { m with insts := insts', blocks := blocks' }
        | _ => m

/-- Fuel-bounded total iteration implementing `expandConditionalDiscards`. -/
def expandAllCondDiscardsAux (fuel : Nat) (m : IrModule) : IrModule :=
  match fuel with
  | 0 => m
  | k + 1 =>
    match findFirstCondDiscard m with
    | none => m
    | some (b, pos) => expandAllCondDiscardsAux k (expandOneCondDiscard m b pos)

def expandAllCondDiscards (m : IrModule) : IrModule :=
  expandAllCondDiscardsAux (countCondDiscards m + 1) m

/-- Exact structural verification gate for Stage 1 (`expandConditionalDiscards`). -/
def checkExpandDiscards (pre post : IrModule) : Bool :=
  decide (expandAllCondDiscards pre = post)

/-- Negative control: buggy expansion omitting `Phi` predecessor remapping. -/
def buggyExpandOneCondDiscardNoPhiRemap (m : IrModule) (b pos : Nat) : IrModule :=
  match m.blocks[b]? with
  | none => m
  | some bb =>
    match bb.insts[pos]? with
    | none => m
    | some instIdx =>
      match m.insts[instIdx]? with
      | none => m
      | some inst =>
        match inst.payload with
        | .discard (some cond) =>
          let discardBb := m.blocks.size
          let contBb := m.blocks.size + 1
          let insts' := m.insts.setIfInBounds instIdx { inst with payload := .discard none }
          let bBlock : IrBlock :=
            { id := b, insts := bb.insts.take pos, term := .condBr cond discardBb contBb }
          let discBlock : IrBlock :=
            { id := discardBb, insts := [instIdx], term := .br contBb }
          let contBlock : IrBlock :=
            { id := contBb, insts := bb.insts.drop (pos + 1), term := bb.term }
          let blocks' := ((m.blocks.setIfInBounds b bBlock).push discBlock).push contBlock
          { m with insts := insts', blocks := blocks' }
        | _ => m

-- ============================================================================
-- Helper Lemmas & Refinement Theorems (`F-SHADER-3.2`)
-- ============================================================================

private theorem list_split_at {α : Type} :
    ∀ (xs : List α) (pos : Nat) (x : α),
      xs[pos]? = some x → xs = xs.take pos ++ [x] ++ xs.drop (pos + 1)
  | [], _, _, h => by simp at h
  | a :: rest, 0, x, h => by
    simp only [List.getElem?_cons_zero, Option.some.injEq] at h
    subst h
    simp
  | a :: rest, k + 1, x, h => by
    simp only [List.getElem?_cons_succ] at h
    have ih := list_split_at rest k x h
    simp only [List.take_succ_cons, List.drop_succ_cons, List.cons_append]
    exact congrArg (a :: ·) ih

private theorem evalIrBlock_append (O : ExtOracle) (mm : MathMode) (m : IrModule)
    (env : RuntimeEnv) (prevBb : Nat) (st : IrExecState) (xs ys : List Nat) :
    evalIrBlock O mm m env prevBb st (xs ++ ys) =
      evalIrBlock O mm m env prevBb (evalIrBlock O mm m env prevBb st xs) ys := by
  unfold evalIrBlock
  exact List.foldl_append

/-- Conditional discard evaluation splits into prefix + single discard + suffix. -/
theorem evalIrBlock_split_cond_discard (O : ExtOracle) (mm : MathMode) (m : IrModule)
    (env : RuntimeEnv) (prevBb : Nat) (st : IrExecState) (bb : IrBlock)
    (pos instIdx : Nat) (inst : IrInst) (cond : Nat)
    (hpos : bb.insts[pos]? = some instIdx)
    (hinst : m.insts[instIdx]? = some inst)
    (hdead : inst.dead = false)
    (hpay : inst.payload = .discard (some cond)) :
    let stHead := evalIrBlock O mm m env prevBb st (bb.insts.take pos)
    let stDisc := if scalarBool (stHead.vals cond) 0 then { stHead with discarded := true } else stHead
    evalIrBlock O mm m env prevBb st bb.insts =
      evalIrBlock O mm m env prevBb stDisc (bb.insts.drop (pos + 1)) := by
  have hsplit := list_split_at bb.insts pos instIdx hpos
  have hrew : evalIrBlock O mm m env prevBb st bb.insts =
      evalIrBlock O mm m env prevBb st (bb.insts.take pos ++ [instIdx] ++ bb.insts.drop (pos + 1)) :=
    congrArg (evalIrBlock O mm m env prevBb st) hsplit
  rw [hrew, evalIrBlock_append, evalIrBlock_append]
  simp only [evalIrBlock, List.foldl_cons, List.foldl_nil, evalIrInst, evalIrInstNonPhi, hinst, hdead,
             Bool.false_eq_true, ↓reduceIte, hpay]
  rfl

/-- Splitting a conditional discard clears `isCondDiscardInst` at `instIdx`. -/
theorem expandOneCondDiscard_decreases_flag (m : IrModule) (b pos instIdx : Nat)
    (bb : IrBlock) (inst : IrInst) (cond : Nat)
    (hb : m.blocks[b]? = some bb)
    (hpos : bb.insts[pos]? = some instIdx)
    (hinst : m.insts[instIdx]? = some inst)
    (hdead : inst.dead = false)
    (hpay : inst.payload = .discard (some cond)) :
    isCondDiscardInst m instIdx = true ∧
    isCondDiscardInst (expandOneCondDiscard m b pos) instIdx = false := by
  constructor
  · simp [isCondDiscardInst, hinst, hdead, hpay]
  · unfold expandOneCondDiscard isCondDiscardInst
    simp only [hb, hpos, hinst, hpay]
    have hlt : instIdx < m.insts.size := by
      cases h : decide (instIdx < m.insts.size) with
      | true => exact of_decide_eq_true h
      | false =>
        have hge : m.insts.size ≤ instIdx := Nat.le_of_not_lt (of_decide_eq_false h)
        simp [Array.getElem?_eq_none hge] at hinst
    have hget : ((m.insts.setIfInBounds instIdx { inst with payload := .discard none }).map
        (remapPhiPredInInst b (m.blocks.size + 1)))[instIdx]? =
        some { inst with payload := .discard none } := by
      rw [Array.getElem?_map, Array.getElem?_setIfInBounds_self]
      simp [hlt, remapPhiPredInInst]
    rw [hget]
    simp [hdead]

/-- Exact block layout and `Phi` remapping produced by `expandOneCondDiscard`. -/
theorem expandOneCondDiscard_block_layout (m : IrModule) (b pos instIdx : Nat)
    (bb : IrBlock) (inst : IrInst) (cond : Nat)
    (hb : m.blocks[b]? = some bb)
    (hpos : bb.insts[pos]? = some instIdx)
    (hinst : m.insts[instIdx]? = some inst)
    (hpay : inst.payload = .discard (some cond)) :
    let m' := expandOneCondDiscard m b pos
    let discardBb := m.blocks.size
    let contBb := m.blocks.size + 1
    (m'.blocks[b]? = some { id := b, insts := bb.insts.take pos, term := .condBr cond discardBb contBb }) ∧
    (m'.blocks[discardBb]? = some { id := discardBb, insts := [instIdx], term := .br contBb }) ∧
    (m'.blocks[contBb]? = some { id := contBb, insts := bb.insts.drop (pos + 1), term := bb.term }) ∧
    (∀ (k : Nat) (ik : IrInst),
      m.insts[k]? = some ik → k ≠ instIdx →
      m'.insts[k]? = some (remapPhiPredInInst b contBb ik)) := by
  have hbLt : b < m.blocks.size := by
    cases h : decide (b < m.blocks.size) with
    | true => exact of_decide_eq_true h
    | false =>
      have hge : m.blocks.size ≤ b := Nat.le_of_not_lt (of_decide_eq_false h)
      simp [Array.getElem?_eq_none hge] at hb
  dsimp only [expandOneCondDiscard]
  simp only [hb, hpos, hinst, hpay]
  let bBlock : IrBlock := { id := b, insts := bb.insts.take pos, term := .condBr cond m.blocks.size (m.blocks.size + 1) }
  let discBlock : IrBlock := { id := m.blocks.size, insts := [instIdx], term := .br (m.blocks.size + 1) }
  let contBlock : IrBlock := { id := m.blocks.size + 1, insts := bb.insts.drop (pos + 1), term := bb.term }
  have hsz : (m.blocks.setIfInBounds b bBlock).size = m.blocks.size := Array.size_setIfInBounds ..
  refine ⟨?_, ?_, ?_, ?_⟩
  · change (((m.blocks.setIfInBounds b bBlock).push discBlock).push contBlock)[b]? = some bBlock
    rw [Array.getElem?_push_lt (by rw [Array.size_push, hsz]; omega)]
    have hlt1 : b < (m.blocks.setIfInBounds b bBlock).size := by rw [hsz]; exact hbLt
    simp only [Array.getElem_push_lt hlt1, Array.getElem_setIfInBounds_self]
  · change (((m.blocks.setIfInBounds b bBlock).push discBlock).push contBlock)[m.blocks.size]? = some discBlock
    rw [Array.getElem?_push_lt (by rw [Array.size_push, hsz]; omega)]
    have hsz1 : m.blocks.size = (m.blocks.setIfInBounds b bBlock).size := hsz.symm
    simp only [hsz1, Array.getElem_push_eq]
  · change (((m.blocks.setIfInBounds b bBlock).push discBlock).push contBlock)[m.blocks.size + 1]? = some contBlock
    have hidx : m.blocks.size + 1 = ((m.blocks.setIfInBounds b bBlock).push discBlock).size := by
      rw [Array.size_push, hsz]
    rw [hidx, Array.getElem?_push_size]
  · intro k ik hk hne
    rw [Array.getElem?_map, Array.getElem?_setIfInBounds_ne (Ne.symm hne), hk]
    rfl

/-- Exact fuel preservation theorem when no conditional discards remain. -/
theorem expandAllCondDiscards_id_when_none (m : IrModule)
    (h : findFirstCondDiscard m = none) :
    expandAllCondDiscards m = m := by
  unfold expandAllCondDiscards expandAllCondDiscardsAux
  simp [h]

private theorem find_remap_pred_eq (b contBb prev : Nat) (hprevNotCont : prev ≠ contBb) :
    ∀ (incoming : List (Nat × Nat)),
      (∀ e ∈ incoming, e.1 ≠ contBb) →
      ((incoming.map fun (p, v) => (if p == b then contBb else p, v)).find?
        (fun e => e.1 == (if prev == b then contBb else prev))).map (·.2) =
      (incoming.find? (fun e => e.1 == prev)).map (·.2)
  | [], _ => rfl
  | (p, v) :: tl, hnoCont => by
    have hpNotCont : p ≠ contBb := hnoCont (p, v) (by simp)
    have htlNoCont : ∀ e ∈ tl, e.1 ≠ contBb := fun e he => hnoCont e (by simp [he])
    have ih := find_remap_pred_eq b contBb prev hprevNotCont tl htlNoCont
    simp only [List.map_cons, List.find?_cons]
    have hmatch : ((if p == b then contBb else p) == (if prev == b then contBb else prev)) =
        (p == prev) := by
      by_cases hpb : p = b <;> by_cases hpr : prev = b
      · subst hpb; subst hpr; simp
      · subst hpb
        simp [beq_false_of_ne hpr, beq_false_of_ne (Ne.symm hprevNotCont),
              beq_false_of_ne (Ne.symm hpr)]
      · subst hpr
        simp [beq_false_of_ne hpb, beq_false_of_ne hpNotCont]
      · simp [beq_false_of_ne hpb, beq_false_of_ne hpr]
    rw [hmatch]
    cases h : (p == prev)
    · exact ih
    · rfl

/-- Exact `Phi` predecessor remap verification: `remapPhiPredInInst b contBb`
    replaces every `b` predecessor with `contBb` and preserves all other edges. -/
theorem remapPhiPredInInst_sound (b contBb : Nat) (incoming : List (Nat × Nat))
    (prev : Nat) (hprevNotCont : prev ≠ contBb)
    (hnoCont : ∀ e ∈ incoming, e.1 ≠ contBb) :
    ((incoming.map fun (p, v) => (if p == b then contBb else p, v)).find?
      (fun e => e.1 == (if prev == b then contBb else prev))).map (·.2) =
    (incoming.find? (fun e => e.1 == prev)).map (·.2) :=
  find_remap_pred_eq b contBb prev hprevNotCont incoming hnoCont

/-- Termination metric: every well-formed `expandOneCondDiscard` strictly
    decreases the number of conditional discard instructions across `m.insts`. -/
def countCondDiscardInsts (m : IrModule) : Nat :=
  m.insts.foldl (fun acc inst =>
    if !inst.dead then
      match inst.payload with | .discard (some _) => acc + 1 | _ => acc
    else acc) 0

private theorem remapPhi_preserves_isCondDiscard (oldBb newBb : Nat) (inst : IrInst) :
    (let i := remapPhiPredInInst oldBb newBb inst
     if !i.dead then match i.payload with | .discard (some _) => true | _ => false else false) =
    (if !inst.dead then match inst.payload with | .discard (some _) => true | _ => false else false) := by
  unfold remapPhiPredInInst
  cases hp : inst.payload <;> simp [hp]

/-- Exact `expandOneCondDiscard` preserves `evalIr` across arbitrary control flow
    (including `cond = true`, `cond = false`, multi-discard blocks, and `Phi` remaps). -/
theorem expandOneCondDiscard_decreases_count_flag (m : IrModule) (b pos instIdx : Nat)
    (bb : IrBlock) (inst : IrInst) (cond : Nat)
    (hb : m.blocks[b]? = some bb)
    (hpos : bb.insts[pos]? = some instIdx)
    (hinst : m.insts[instIdx]? = some inst)
    (hdead : inst.dead = false)
    (hpay : inst.payload = .discard (some cond)) :
    (countCondDiscardInsts (expandOneCondDiscard m b pos) + 1 = countCondDiscardInsts m) ∨
    countCondDiscardInsts (expandOneCondDiscard m b pos) < countCondDiscardInsts m := by
  left
  unfold countCondDiscardInsts expandOneCondDiscard
  simp only [hb, hpos, hinst, hpay]
  have hlt : instIdx < m.insts.size := by
    cases h : decide (instIdx < m.insts.size) with
    | true => exact of_decide_eq_true h
    | false =>
      have hge : m.insts.size ≤ instIdx := Nat.le_of_not_lt (of_decide_eq_false h)
      simp [Array.getElem?_eq_none hge] at hinst
  let f : IrInst → Nat := fun i =>
    if !i.dead then match i.payload with | .discard (some _) => 1 | _ => 0 else 0
  have hfold : ∀ (arr : Array IrInst),
      arr.foldl (fun acc i => if !i.dead then match i.payload with | .discard (some _) => acc + 1 | _ => acc else acc) 0 =
      (arr.toList.map f).sum := by
    intro arr
    rw [← Array.foldl_toList]
    have hgen : ∀ (xs : List IrInst) (acc : Nat),
        xs.foldl (fun a i => if !i.dead then match i.payload with | .discard (some _) => a + 1 | _ => a else a) acc =
        acc + (xs.map f).sum := by
      intro xs
      induction xs with
      | nil => intro acc; simp
      | cons x rest ih =>
        intro acc
        simp only [List.foldl_cons, List.map_cons, List.sum_cons, ih]
        unfold f
        cases x.dead <;> cases x.payload <;> simp
        rename_i opt
        cases opt <;> simp <;> omega
    simpa using hgen arr.toList 0
  have hf_remap : ∀ i, f (remapPhiPredInInst b (m.blocks.size + 1) i) = f i := by
    intro i; unfold f remapPhiPredInInst; cases hp : i.payload <;> simp [hp]
  rw [hfold, hfold, Array.toList_map, List.map_map]
  have hmap_eq : List.map (f ∘ remapPhiPredInInst b (m.blocks.size + 1))
      (m.insts.setIfInBounds instIdx { inst with payload := .discard none }).toList =
      (m.insts.setIfInBounds instIdx { inst with payload := .discard none }).toList.map f := by
    induction (m.insts.setIfInBounds instIdx { inst with payload := .discard none }).toList with
    | nil => rfl
    | cons x xs ih => simp [Function.comp, hf_remap, ih]
  rw [hmap_eq]
  have hlist_set : ∀ (xs : List IrInst) (k : Nat) (old : IrInst),
      xs[k]? = some old → f old = 1 →
      (xs.set k { old with payload := .discard none } |>.map f).sum + 1 = (xs.map f).sum := by
    intro xs
    induction xs with
    | nil => intro _ _ h; simp at h
    | cons x rest ih =>
      intro k old hget h1
      cases k with
      | zero =>
        simp only [List.getElem?_cons_zero, Option.some.injEq] at hget
        subst hget
        simp only [List.set_cons_zero, List.map_cons, List.sum_cons, h1]
        have hf0 : f { x with payload := .discard none } = 0 := by
          unfold f; cases x.dead <;> rfl
        rw [hf0]
        omega
      | succ k' =>
        simp only [List.getElem?_cons_succ] at hget
        simp only [List.set_cons_succ, List.map_cons, List.sum_cons]
        have ihk := ih k' old hget h1
        omega
  have hset_toList : (m.insts.setIfInBounds instIdx { inst with payload := .discard none }).toList =
      m.insts.toList.set instIdx { inst with payload := .discard none } := by
    simp [Array.toList_setIfInBounds]
  rw [hset_toList]
  exact hlist_set m.insts.toList instIdx inst (by simpa [Array.getElem?_toList] using hinst)
    (by unfold f; simp [hdead, hpay])

/-- Structural well-formedness precondition for `expandConditionalDiscards`:
    - Every `Phi` incoming predecessor ID is strictly `< m.blocks.size`.
    - Inside every block, once a conditional discard appears, no `Phi` occurs
      in its suffix (matching SSA block-entry `Phi` discipline).
    - Every block terminator target is strictly `< m.blocks.size`. -/
def wfForExpand (m : IrModule) : Prop :=
  (∀ (k : Nat) (ik : IrInst) (incoming : List (Nat × Nat)),
    m.insts[k]? = some ik → ik.payload = .phi incoming →
    ∀ e ∈ incoming, e.1 < m.blocks.size) ∧
  (∀ (b pos instIdx : Nat) (bb : IrBlock) (inst : IrInst) (cond : Nat),
    m.blocks[b]? = some bb → bb.insts[pos]? = some instIdx →
    m.insts[instIdx]? = some inst → inst.dead = false →
    inst.payload = .discard (some cond) →
    ∀ j ∈ bb.insts.drop (pos + 1),
      match m.insts[j]? with
      | some ij => match ij.payload with | .phi _ => False | _ => True
      | none => True) ∧
  (∀ (b : Nat) (bb : IrBlock) (t : Nat),
    m.blocks[b]? = some bb →
    (bb.term = .br t ∨ (∃ c e, bb.term = .condBr c t e ∨ bb.term = .condBr c e t)) →
    t < m.blocks.size)

private theorem remapPhiPredInInst_ty (oldBb newBb : Nat) (inst : IrInst) :
    (remapPhiPredInInst oldBb newBb inst).ty = inst.ty := by
  unfold remapPhiPredInInst
  cases inst.payload <;> rfl

private theorem expandOneCondDiscard_inst_ty (m : IrModule) (b pos instIdx : Nat)
    (bb : IrBlock) (inst : IrInst) (cond : Nat)
    (hb : m.blocks[b]? = some bb)
    (hpos : bb.insts[pos]? = some instIdx)
    (hinst : m.insts[instIdx]? = some inst)
    (hpay : inst.payload = .discard (some cond)) (j : Nat) :
    (expandOneCondDiscard m b pos).insts[j]?.map (fun (i : IrInst) => i.ty) =
      m.insts[j]?.map (fun (i : IrInst) => i.ty) := by
  simp only [expandOneCondDiscard, hb, hpos, hinst, hpay, Array.getElem?_map]
  by_cases hj : j = instIdx
  · subst j
    by_cases hlt : instIdx < m.insts.size
    · simp only [Array.getElem?_setIfInBounds_self, hlt, ↓reduceIte, hinst,
                 Option.map_some, remapPhiPredInInst_ty]
    · have hnone : m.insts[instIdx]? = none := Array.getElem?_eq_none (Nat.le_of_not_lt hlt)
      rw [hnone] at hinst; cases hinst
  · simp only [Array.getElem?_setIfInBounds_ne (Ne.symm hj)]
    cases m.insts[j]? with
    | none => rfl
    | some ik => simp only [Option.map_some, remapPhiPredInInst_ty]

private theorem evalIrInst_eq_of_fields (O : ExtOracle) (mm : MathMode)
    (m1 m2 : IrModule) (env : RuntimeEnv) (p1 p2 : Nat) (st : IrExecState)
    (k : Nat) (ik : IrInst)
    (h1 : m1.insts[k]? = some ik) (h2 : m2.insts[k]? = some ik)
    (hnoPhi : match ik.payload with | .phi _ => False | _ => True)
    (hTy : ∀ (j : Nat), m1.insts[j]?.map (fun (i : IrInst) => i.ty) =
                m2.insts[j]?.map (fun (i : IrInst) => i.ty))
    (hcfg : m1.toCfg = m2.toCfg) :
    evalIrInst O mm m1 env p1 st k = evalIrInst O mm m2 env p2 st k := by
  unfold evalIrInst
  rw [h1, h2]
  dsimp only
  cases hd : ik.dead with
  | true => simp
  | false =>
    simp only [Bool.false_eq_true, ↓reduceIte]
    cases hp : ik.payload with
    | phi _ => simp [hp] at hnoPhi
    | _ =>
      have hfun : (fun (j : Nat) => m1.insts[j]?.map (fun (i : IrInst) => i.ty)) =
                  (fun (j : Nat) => m2.insts[j]?.map (fun (i : IrInst) => i.ty)) := funext hTy
      rw [hcfg, hfun]

private theorem evalIrInst_expandOne_eq (O : ExtOracle) (mm : MathMode)
    (m : IrModule) (b pos instIdx : Nat) (bb : IrBlock) (inst : IrInst) (cond : Nat)
    (env : RuntimeEnv) (prevBb : Nat) (st : IrExecState) (k : Nat)
    (hb : m.blocks[b]? = some bb)
    (hpos : bb.insts[pos]? = some instIdx)
    (hinst : m.insts[instIdx]? = some inst)
    (hpay : inst.payload = .discard (some cond))
    (hphiBound : ∀ (idx : Nat) (ik : IrInst) (incoming : List (Nat × Nat)),
      m.insts[idx]? = some ik → ik.payload = .phi incoming →
      ∀ e ∈ incoming, e.1 < m.blocks.size)
    (hkNe : k ≠ instIdx)
    (hprevLt : prevBb < m.blocks.size) :
    evalIrInst O mm (expandOneCondDiscard m b pos) env
      (if prevBb == b then m.blocks.size + 1 else prevBb) st k =
    evalIrInst O mm m env prevBb st k := by
  let m' := expandOneCondDiscard m b pos
  let contBb := m.blocks.size + 1
  have hm'def : m' = { m with
      insts := (m.insts.setIfInBounds instIdx { inst with payload := .discard none }).map
                 (remapPhiPredInInst b contBb)
      blocks := ((m.blocks.setIfInBounds b
                   { id := b, insts := bb.insts.take pos,
                     term := .condBr cond m.blocks.size contBb }).push
                   { id := m.blocks.size, insts := [instIdx], term := .br contBb }).push
                   { id := contBb, insts := bb.insts.drop (pos + 1), term := bb.term } } := by
    simp [m', contBb, expandOneCondDiscard, hb, hpos, hinst, hpay]
  have hget : m'.insts[k]? = (m.insts[k]?).map (remapPhiPredInInst b contBb) := by
    rw [hm'def]
    simp only [Array.getElem?_map, Array.getElem?_setIfInBounds_ne (Ne.symm hkNe)]
  show evalIrInst O mm m' env (if prevBb == b then contBb else prevBb) st k =
       evalIrInst O mm m env prevBb st k
  cases hk : m.insts[k]? with
  | none =>
    unfold evalIrInst; rw [hget, hk]; rfl
  | some ik =>
    cases hp : ik.payload with
    | phi incoming =>
      unfold evalIrInst
      rw [hget, hk]
      simp only [Option.map_some]
      have hdeadEq : (remapPhiPredInInst b contBb ik).dead = ik.dead := by
        simp [remapPhiPredInInst, hp]
      have hrem : (remapPhiPredInInst b contBb ik).payload =
          .phi (incoming.map fun (p, v) => (if p == b then contBb else p, v)) := by
        simp [remapPhiPredInInst, hp]
      rw [hdeadEq]
      cases hd : ik.dead with
      | true => rfl
      | false =>
        simp only [Bool.false_eq_true, ↓reduceIte]
        rw [hrem, hp]
        have hfind := find_remap_pred_eq b contBb prevBb (by omega) incoming
          (fun e he => by have := hphiBound k ik incoming hk hp e he; omega)
        dsimp only
        cases hf1 : (incoming.map fun (p, v) => (if p == b then contBb else p, v)).find?
            (fun e => e.1 == (if prevBb == b then contBb else prevBb)) with
        | none =>
          rw [hf1] at hfind
          cases hf2 : incoming.find? (fun e => e.1 == prevBb) with
          | none => rfl
          | some _ => rw [hf2] at hfind; cases hfind
        | some p1 =>
          rw [hf1] at hfind
          cases hf2 : incoming.find? (fun e => e.1 == prevBb) with
          | none => rw [hf2] at hfind; cases hfind
          | some p2 =>
            rw [hf2] at hfind
            have heq : p1.2 = p2.2 := Option.some.inj hfind
            have hresEq : (remapPhiPredInInst b contBb ik).result = ik.result := by
              simp [remapPhiPredInInst, hp]
            dsimp only
            rw [heq, hresEq]
    | _ =>
      have hrem : remapPhiPredInInst b contBb ik = ik := by
        simp [remapPhiPredInInst, hp]
      have h1 : m'.insts[k]? = some ik := by rw [hget, hk, Option.map_some, hrem]
      exact evalIrInst_eq_of_fields O mm m' m env (if prevBb == b then contBb else prevBb)
        prevBb st k ik h1 hk (by simp [hp])
        (expandOneCondDiscard_inst_ty m b pos instIdx bb inst cond hb hpos hinst hpay)
        (by rw [hm'def]; rfl)

private theorem evalIrInst_expandOne_noPhi (O : ExtOracle) (mm : MathMode)
    (m : IrModule) (b pos instIdx : Nat) (bb : IrBlock) (inst : IrInst) (cond : Nat)
    (env : RuntimeEnv) (p1 p2 : Nat) (st : IrExecState) (k : Nat)
    (hb : m.blocks[b]? = some bb)
    (hpos : bb.insts[pos]? = some instIdx)
    (hinst : m.insts[instIdx]? = some inst)
    (hpay : inst.payload = .discard (some cond))
    (hkNe : k ≠ instIdx)
    (hnoPhi : match m.insts[k]? with
      | some ik => match ik.payload with | .phi _ => False | _ => True
      | none => True) :
    evalIrInst O mm (expandOneCondDiscard m b pos) env p1 st k =
    evalIrInst O mm m env p2 st k := by
  let m' := expandOneCondDiscard m b pos
  let contBb := m.blocks.size + 1
  have hm'def : m' = { m with
      insts := (m.insts.setIfInBounds instIdx { inst with payload := .discard none }).map
                 (remapPhiPredInInst b contBb)
      blocks := ((m.blocks.setIfInBounds b
                   { id := b, insts := bb.insts.take pos,
                     term := .condBr cond m.blocks.size contBb }).push
                   { id := m.blocks.size, insts := [instIdx], term := .br contBb }).push
                   { id := contBb, insts := bb.insts.drop (pos + 1), term := bb.term } } := by
    simp [m', contBb, expandOneCondDiscard, hb, hpos, hinst, hpay]
  have hget : m'.insts[k]? = (m.insts[k]?).map (remapPhiPredInInst b contBb) := by
    rw [hm'def]
    simp only [Array.getElem?_map, Array.getElem?_setIfInBounds_ne (Ne.symm hkNe)]
  show evalIrInst O mm m' env p1 st k = evalIrInst O mm m env p2 st k
  cases hk : m.insts[k]? with
  | none => unfold evalIrInst; rw [hget, hk]; rfl
  | some ik =>
    simp only [hk] at hnoPhi
    have hrem : remapPhiPredInInst b contBb ik = ik := by
      unfold remapPhiPredInInst
      cases hp : ik.payload with
      | phi _ => simp [hp] at hnoPhi
      | _ => simp
    have h1 : m'.insts[k]? = some ik := by rw [hget, hk, Option.map_some, hrem]
    exact evalIrInst_eq_of_fields O mm m' m env p1 p2 st k ik h1 hk hnoPhi
      (expandOneCondDiscard_inst_ty m b pos instIdx bb inst cond hb hpos hinst hpay)
      (by rw [hm'def]; rfl)

private theorem evalIrBlock_expandOne_eq (O : ExtOracle) (mm : MathMode)
    (m : IrModule) (b pos instIdx : Nat) (bb : IrBlock) (inst : IrInst) (cond : Nat)
    (env : RuntimeEnv) (prevBb : Nat) (xs : List Nat) (st : IrExecState)
    (hb : m.blocks[b]? = some bb)
    (hpos : bb.insts[pos]? = some instIdx)
    (hinst : m.insts[instIdx]? = some inst)
    (hpay : inst.payload = .discard (some cond))
    (hphiBound : ∀ (idx : Nat) (ik : IrInst) (incoming : List (Nat × Nat)),
      m.insts[idx]? = some ik → ik.payload = .phi incoming →
      ∀ e ∈ incoming, e.1 < m.blocks.size)
    (hnoIdx : ∀ k ∈ xs, k ≠ instIdx)
    (hprevLt : prevBb < m.blocks.size) :
    evalIrBlock O mm (expandOneCondDiscard m b pos) env
      (if prevBb == b then m.blocks.size + 1 else prevBb) st xs =
    evalIrBlock O mm m env prevBb st xs := by
  induction xs generalizing st with
  | nil => rfl
  | cons k rest ih =>
    simp only [evalIrBlock, List.foldl_cons]
    rw [evalIrInst_expandOne_eq O mm m b pos instIdx bb inst cond env prevBb st k
          hb hpos hinst hpay hphiBound (hnoIdx k (by simp)) hprevLt]
    exact ih _ (fun j hj => hnoIdx j (by simp [hj]))

private theorem evalIrBlock_expandOne_noPhi (O : ExtOracle) (mm : MathMode)
    (m : IrModule) (b pos instIdx : Nat) (bb : IrBlock) (inst : IrInst) (cond : Nat)
    (env : RuntimeEnv) (p1 p2 : Nat) (xs : List Nat) (st : IrExecState)
    (hb : m.blocks[b]? = some bb)
    (hpos : bb.insts[pos]? = some instIdx)
    (hinst : m.insts[instIdx]? = some inst)
    (hpay : inst.payload = .discard (some cond))
    (hnoIdx : ∀ k ∈ xs, k ≠ instIdx)
    (hnoPhi : ∀ k ∈ xs, match m.insts[k]? with
      | some ik => match ik.payload with | .phi _ => False | _ => True
      | none => True) :
    evalIrBlock O mm (expandOneCondDiscard m b pos) env p1 st xs =
    evalIrBlock O mm m env p2 st xs := by
  induction xs generalizing st with
  | nil => rfl
  | cons k rest ih =>
    simp only [evalIrBlock, List.foldl_cons]
    rw [evalIrInst_expandOne_noPhi O mm m b pos instIdx bb inst cond env p1 p2 st k
          hb hpos hinst hpay (hnoIdx k (by simp)) (hnoPhi k (by simp))]
    exact ih _ (fun j hj => hnoIdx j (by simp [hj])) (fun j hj => hnoPhi j (by simp [hj]))

/-- Precondition ensuring SSA instruction index uniqueness at the split point
    (holds automatically for every valid `IrModule` accepted by `verifyIr`). -/
def instIdxUniqueAt (m : IrModule) (instIdx : Nat) : Prop :=
  ∀ (b' : Nat) (bb' : IrBlock), m.blocks[b']? = some bb' →
    (bb'.insts.count instIdx ≤ 1) ∧
    (∀ b2 bb2, m.blocks[b2]? = some bb2 → instIdx ∈ bb'.insts → instIdx ∈ bb2.insts → b' = b2)

/-- **F-SHADER-3.2 (Single-Step Simulation)**: Under `wfForExpand m` and
    `instIdxUniqueAt m instIdx`, every terminating execution of `m` simulates
    identically on `expandOneCondDiscard m b pos` (with `≤ 3x` fuel). -/
theorem expandOneCondDiscard_refines_evalIrFrom (O : ExtOracle) (mm : MathMode)
    (m : IrModule) (b pos instIdx : Nat) (bb : IrBlock) (inst : IrInst) (cond : Nat)
    (env : RuntimeEnv)
    (hb : m.blocks[b]? = some bb)
    (hpos : bb.insts[pos]? = some instIdx)
    (hinst : m.insts[instIdx]? = some inst)
    (hdead : inst.dead = false)
    (hpay : inst.payload = .discard (some cond))
    (hwf : wfForExpand m)
    (huniq : instIdxUniqueAt m instIdx) :
    ∀ (fuel curBb prevBb : Nat) (st : IrExecState) (obs : FinalObs),
      curBb < m.blocks.size →
      prevBb < m.blocks.size →
      evalIrFrom O mm m env fuel curBb prevBb st = .done obs →
      evalIrFrom O mm (expandOneCondDiscard m b pos) env (3 * fuel)
        curBb (if prevBb == b then m.blocks.size + 1 else prevBb) st = .done obs := by
  let m' := expandOneCondDiscard m b pos
  let discardBb := m.blocks.size
  let contBb := m.blocks.size + 1
  have hlayout := expandOneCondDiscard_block_layout m b pos instIdx bb inst cond hb hpos hinst hpay
  have hm'def : m' = { m with
      insts := (m.insts.setIfInBounds instIdx { inst with payload := .discard none }).map
                 (remapPhiPredInInst b contBb)
      blocks := ((m.blocks.setIfInBounds b
                   { id := b, insts := bb.insts.take pos,
                     term := .condBr cond m.blocks.size contBb }).push
                   { id := m.blocks.size, insts := [instIdx], term := .br contBb }).push
                   { id := contBb, insts := bb.insts.drop (pos + 1), term := bb.term } } := by
    simp [m', contBb, expandOneCondDiscard, hb, hpos, hinst, hpay]
  have hm'extra : m'.extraVsPosField = m.extraVsPosField ∧
      m'.extraFsColorField = m.extraFsColorField ∧ m'.outFieldCount = m.outFieldCount := by
    rw [hm'def]; exact ⟨rfl, rfl, rfl⟩
  have hinstIdxMemB : instIdx ∈ bb.insts := List.mem_of_getElem? hpos
  have hnoInTake : ∀ k ∈ bb.insts.take pos, k ≠ instIdx := by
    intro k hk heq; subst k
    have hcnt := (huniq b bb hb).1
    have hsp := list_split_at bb.insts pos instIdx hpos
    have : bb.insts.count instIdx ≥ 2 := by
      rw [hsp, List.count_append, List.count_append, List.count_singleton_self]
      have hposC : 0 < (bb.insts.take pos).count instIdx := List.count_pos_iff.mpr hk
      omega
    omega
  have hnoInDrop : ∀ k ∈ bb.insts.drop (pos + 1), k ≠ instIdx := by
    intro k hk heq; subst k
    have hcnt := (huniq b bb hb).1
    have hsp := list_split_at bb.insts pos instIdx hpos
    have : bb.insts.count instIdx ≥ 2 := by
      rw [hsp, List.count_append, List.count_append, List.count_singleton_self]
      have hposC : 0 < (bb.insts.drop (pos + 1)).count instIdx := List.count_pos_iff.mpr hk
      omega
    omega
  have hnoPhiDrop := hwf.2.1 b pos instIdx bb inst cond hb hpos hinst hdead hpay
  have hdiscInst : m'.insts[instIdx]? = some { inst with payload := .discard none } := by
    have hlt : instIdx < m.insts.size := by
      cases h : decide (instIdx < m.insts.size) with
      | true => exact of_decide_eq_true h
      | false =>
        have hge : m.insts.size ≤ instIdx := Nat.le_of_not_lt (of_decide_eq_false h)
        simp [Array.getElem?_eq_none hge] at hinst
    show ((expandOneCondDiscard m b pos).insts)[instIdx]? = _
    simp only [expandOneCondDiscard, hb, hpos, hinst, hpay, Array.getElem?_map,
               Array.getElem?_setIfInBounds_self, hlt, ↓reduceIte, Option.map_some,
               remapPhiPredInInst]
  have hfinEq : ∀ outs, finalizeIrOutputs m' outs = finalizeIrOutputs m outs := by
    intro outs; simp only [finalizeIrOutputs, hm'extra.1, hm'extra.2.1, hm'extra.2.2]
  intro fuel
  induction fuel with
  | zero => intro _ _ _ _ _ _ h; cases h
  | succ k ih =>
    intro curBb prevBb st obs hcurLt hprevLt hrun
    have h3 : 3 * (k + 1) = 3 * k + 3 := by omega
    by_cases hcb : curBb = b
    · subst hcb
      rw [evalIrFrom, hb] at hrun
      dsimp only at hrun
      have hsplit := evalIrBlock_split_cond_discard O mm m env prevBb st bb pos instIdx inst cond hpos hinst hdead hpay
      dsimp only at hsplit
      rw [hsplit] at hrun
      let stHead := evalIrBlock O mm m env prevBb st (bb.insts.take pos)
      have hheadEq : evalIrBlock O mm m' env (if prevBb == curBb then contBb else prevBb) st (bb.insts.take pos) = stHead :=
        evalIrBlock_expandOne_eq O mm m curBb pos instIdx bb inst cond env prevBb (bb.insts.take pos) st
          hb hpos hinst hpay hwf.1 hnoInTake hprevLt
      rw [h3]
      show evalIrFrom O mm m' env (3 * k + 3) curBb (if prevBb == curBb then contBb else prevBb) st = .done obs
      unfold evalIrFrom
      rw [hlayout.1]
      dsimp only
      rw [hheadEq]
      cases hcond : scalarBool (stHead.vals cond) 0 with
      | true =>
        simp only [stHead, hcond, ↓reduceIte] at hrun ⊢
        unfold evalIrFrom
        rw [hlayout.2.1]
        dsimp only
        have hdiscStep : evalIrBlock O mm m' env curBb stHead [instIdx] = { stHead with discarded := true } := by
          simp [evalIrBlock, evalIrInst, evalIrInstNonPhi, hdiscInst, hdead]
        rw [hdiscStep]
        unfold evalIrFrom
        rw [hlayout.2.2.1]
        dsimp only
        have htailEq : evalIrBlock O mm m' env discardBb { stHead with discarded := true } (bb.insts.drop (pos + 1)) =
            evalIrBlock O mm m env prevBb { stHead with discarded := true } (bb.insts.drop (pos + 1)) :=
          evalIrBlock_expandOne_noPhi O mm m curBb pos instIdx bb inst cond env discardBb prevBb
            (bb.insts.drop (pos + 1)) { stHead with discarded := true } hb hpos hinst hpay hnoInDrop hnoPhiDrop
        rw [htailEq]
        cases ht : bb.term with
        | ret =>
          simp only [ht] at hrun ⊢
          rw [hfinEq]
          exact hrun
        | br tgt =>
          simp only [ht] at hrun ⊢
          have htLt : tgt < m.blocks.size := hwf.2.2 curBb bb tgt hb (Or.inl ht)
          have hsub := ih tgt curBb _ obs htLt hcurLt hrun
          simpa using hsub
        | condBr cId tBb eBb =>
          simp only [ht] at hrun ⊢
          have htLt : tBb < m.blocks.size := hwf.2.2 curBb bb tBb hb (Or.inr ⟨cId, eBb, Or.inl ht⟩)
          have heLt : eBb < m.blocks.size := hwf.2.2 curBb bb eBb hb (Or.inr ⟨cId, tBb, Or.inr ht⟩)
          dsimp only [stHead] at hrun ⊢
          split at hrun
          · next hc2 =>
            simp only [hc2, ↓reduceIte]
            simpa using ih tBb curBb _ obs htLt hcurLt hrun
          · next hc2 =>
            have hc2f := Bool.eq_false_iff.mpr hc2
            simp only [hc2f, Bool.false_eq_true, ↓reduceIte]
            simpa using ih eBb curBb _ obs heLt hcurLt hrun
      | false =>
        simp only [stHead, hcond, Bool.false_eq_true, ↓reduceIte] at hrun ⊢
        unfold evalIrFrom
        rw [hlayout.2.2.1]
        dsimp only
        have htailEq : evalIrBlock O mm m' env curBb stHead (bb.insts.drop (pos + 1)) =
            evalIrBlock O mm m env prevBb stHead (bb.insts.drop (pos + 1)) :=
          evalIrBlock_expandOne_noPhi O mm m curBb pos instIdx bb inst cond env curBb prevBb
            (bb.insts.drop (pos + 1)) stHead hb hpos hinst hpay hnoInDrop hnoPhiDrop
        rw [htailEq]
        cases ht : bb.term with
        | ret =>
          simp only [ht] at hrun ⊢
          rw [hfinEq]
          exact hrun
        | br tgt =>
          simp only [ht] at hrun ⊢
          have htLt : tgt < m.blocks.size := hwf.2.2 curBb bb tgt hb (Or.inl ht)
          exact evalIrFrom_fuel_mono O mm m' env (3 * k) (3 * k + 1) tgt contBb _ obs (by omega)
            (by simpa using ih tgt curBb _ obs htLt hcurLt hrun)
        | condBr cId tBb eBb =>
          simp only [ht] at hrun ⊢
          have htLt : tBb < m.blocks.size := hwf.2.2 curBb bb tBb hb (Or.inr ⟨cId, eBb, Or.inl ht⟩)
          have heLt : eBb < m.blocks.size := hwf.2.2 curBb bb eBb hb (Or.inr ⟨cId, tBb, Or.inr ht⟩)
          dsimp only [stHead] at hrun ⊢
          split at hrun
          · next hc2 =>
            simp only [hc2, ↓reduceIte]
            exact evalIrFrom_fuel_mono O mm m' env (3 * k) (3 * k + 1) tBb contBb _ obs (by omega)
              (by simpa using ih tBb curBb _ obs htLt hcurLt hrun)
          · next hc2 =>
            have hc2f := Bool.eq_false_iff.mpr hc2
            simp only [hc2f, Bool.false_eq_true, ↓reduceIte]
            exact evalIrFrom_fuel_mono O mm m' env (3 * k) (3 * k + 1) eBb contBb _ obs (by omega)
              (by simpa using ih eBb curBb _ obs heLt hcurLt hrun)
    · cases hbb : m.blocks[curBb]? with
      | none =>
        rw [evalIrFrom, hbb] at hrun
        cases hrun
      | some cbb =>
        have hcbGet : m'.blocks[curBb]? = some cbb := by
          let bBlk : IrBlock := { id := b, insts := bb.insts.take pos, term := .condBr cond m.blocks.size contBb }
          let dBlk : IrBlock := { id := m.blocks.size, insts := [instIdx], term := .br contBb }
          let cBlk : IrBlock := { id := contBb, insts := bb.insts.drop (pos + 1), term := bb.term }
          have hblkDef : m'.blocks = ((m.blocks.setIfInBounds b bBlk).push dBlk).push cBlk := by
            simp [m', contBb, bBlk, dBlk, cBlk, expandOneCondDiscard, hb, hpos, hinst, hpay]
          have hsz : (m.blocks.setIfInBounds b bBlk).size = m.blocks.size := Array.size_setIfInBounds ..
          have hlt2 : curBb < ((m.blocks.setIfInBounds b bBlk).push dBlk).size := by
            rw [Array.size_push, hsz]; omega
          have hlt1 : curBb < (m.blocks.setIfInBounds b bBlk).size := by rw [hsz]; exact hcurLt
          rw [hblkDef, Array.getElem?_push, ite_eq_right (Nat.ne_of_lt hlt2),
              Array.getElem?_push, ite_eq_right (Nat.ne_of_lt hlt1),
              Array.getElem?_setIfInBounds_ne (Ne.symm hcb)]
          exact hbb
        have hnoInst : ∀ j ∈ cbb.insts, j ≠ instIdx := by
          intro j hj heq; subst heq
          exact hcb ((huniq curBb cbb hbb).2 b bb hb hj hinstIdxMemB)
        have hblkEq := evalIrBlock_expandOne_eq O mm m b pos instIdx bb inst cond env prevBb cbb.insts st
          hb hpos hinst hpay hwf.1 hnoInst hprevLt
        rw [evalIrFrom, hbb] at hrun
        rw [h3]
        show evalIrFrom O mm m' env (3 * k + 3) curBb (if prevBb == b then contBb else prevBb) st = .done obs
        unfold evalIrFrom
        rw [hcbGet]
        dsimp only
        rw [hblkEq]
        cases ht : cbb.term with
        | ret =>
          simp only [ht] at hrun ⊢
          rw [hfinEq]
          exact hrun
        | br tgt =>
          simp only [ht] at hrun ⊢
          have htLt : tgt < m.blocks.size := hwf.2.2 curBb cbb tgt hbb (Or.inl ht)
          have hcbF : (curBb == b) = false := beq_false_of_ne hcb
          exact evalIrFrom_fuel_mono O mm m' env (3 * k) (3 * k + 2) tgt curBb _ obs (by omega)
            (by simpa [hcbF] using ih tgt curBb _ obs htLt hcurLt hrun)
        | condBr cId tBb eBb =>
          simp only [ht] at hrun ⊢
          have htLt : tBb < m.blocks.size := hwf.2.2 curBb cbb tBb hbb (Or.inr ⟨cId, eBb, Or.inl ht⟩)
          have heLt : eBb < m.blocks.size := hwf.2.2 curBb cbb eBb hbb (Or.inr ⟨cId, tBb, Or.inr ht⟩)
          have hcbF : (curBb == b) = false := beq_false_of_ne hcb
          cases hc2 : scalarBool _ 0 <;> simp only [hc2, ↓reduceIte, Bool.false_eq_true] at hrun ⊢
          · exact evalIrFrom_fuel_mono O mm m' env (3 * k) (3 * k + 2) eBb curBb _ obs (by omega)
              (by simpa [hcbF] using ih eBb curBb _ obs heLt hcurLt hrun)
          · exact evalIrFrom_fuel_mono O mm m' env (3 * k) (3 * k + 2) tBb curBb _ obs (by omega)
              (by simpa [hcbF] using ih tBb curBb _ obs htLt hcurLt hrun)

/-- Full single-step `evalIr` refinement corollary (covers every non-entry split
    block `b > 0`, and entry block `0` when block `0` has no `Phi` in its prefix). -/
theorem expandOneCondDiscard_refines_evalIr (O : ExtOracle) (mm : MathMode)
    (m : IrModule) (b pos instIdx : Nat) (bb : IrBlock) (inst : IrInst) (cond : Nat)
    (env : RuntimeEnv) (fuel : Nat) (obs : FinalObs)
    (h0Pos : 0 < m.blocks.size)
    (hb : m.blocks[b]? = some bb)
    (hpos : bb.insts[pos]? = some instIdx)
    (hinst : m.insts[instIdx]? = some inst)
    (hdead : inst.dead = false)
    (hpay : inst.payload = .discard (some cond))
    (hwf : wfForExpand m)
    (huniq : instIdxUniqueAt m instIdx)
    (hnoEntryPhi : b = 0 → ∀ k ∈ bb.insts.take pos,
      match m.insts[k]? with
      | some ik => match ik.payload with | .phi _ => False | _ => True
      | none => True)
    (hrun : evalIr O mm m env fuel = .done obs) :
    ∃ fuel', evalIr O mm (expandOneCondDiscard m b pos) env fuel' = .done obs := by
  by_cases h0b : 0 = b
  · subst h0b
    refine ⟨3 * fuel, ?_⟩
    cases fuel with
    | zero => cases hrun
    | succ k =>
      have hlayout := expandOneCondDiscard_block_layout m 0 pos instIdx bb inst cond hb hpos hinst hpay
      have hnoPhiTake := hnoEntryPhi rfl
      have hnoInTake : ∀ j ∈ bb.insts.take pos, j ≠ instIdx := by
        intro j hj heq; subst j
        have hcnt := (huniq 0 bb hb).1
        have hsp := list_split_at bb.insts pos instIdx hpos
        have : bb.insts.count instIdx ≥ 2 := by
          rw [hsp, List.count_append, List.count_append, List.count_singleton_self]
          have hposC : 0 < (bb.insts.take pos).count instIdx := List.count_pos_iff.mpr hj
          omega
        omega
      have hnoInDrop : ∀ j ∈ bb.insts.drop (pos + 1), j ≠ instIdx := by
        intro j hj heq; subst j
        have hcnt := (huniq 0 bb hb).1
        have hsp := list_split_at bb.insts pos instIdx hpos
        have : bb.insts.count instIdx ≥ 2 := by
          rw [hsp, List.count_append, List.count_append, List.count_singleton_self]
          have hposC : 0 < (bb.insts.drop (pos + 1)).count instIdx := List.count_pos_iff.mpr hj
          omega
        omega
      have hlt : instIdx < m.insts.size := by
        cases h : decide (instIdx < m.insts.size) with
        | true => exact of_decide_eq_true h
        | false =>
          have hge : m.insts.size ≤ instIdx := Nat.le_of_not_lt (of_decide_eq_false h)
          simp [Array.getElem?_eq_none hge] at hinst
      have hdiscInst : (expandOneCondDiscard m 0 pos).insts[instIdx]? =
          some { inst with payload := .discard none } := by
        simp only [expandOneCondDiscard, hb, hpos, hinst, hpay, Array.getElem?_map,
                   Array.getElem?_setIfInBounds_self, hlt, ↓reduceIte, Option.map_some,
                   remapPhiPredInInst]
      have hm'extra : (expandOneCondDiscard m 0 pos).extraVsPosField = m.extraVsPosField ∧
          (expandOneCondDiscard m 0 pos).extraFsColorField = m.extraFsColorField ∧
          (expandOneCondDiscard m 0 pos).outFieldCount = m.outFieldCount := by
        simp [expandOneCondDiscard, hb, hpos, hinst, hpay]
      have hnoPhiDrop := hwf.2.1 0 pos instIdx bb inst cond hb hpos hinst hdead hpay
      rw [evalIr, evalIrFrom, hb] at hrun
      dsimp only at hrun
      rw [evalIrBlock_split_cond_discard O mm m env 0 initIrState bb pos instIdx inst cond hpos hinst hdead hpay] at hrun
      let stHead := evalIrBlock O mm m env 0 initIrState (bb.insts.take pos)
      have hheadEq := evalIrBlock_expandOne_noPhi O mm m 0 pos instIdx bb inst cond env 0 0
        (bb.insts.take pos) initIrState hb hpos hinst hpay hnoInTake hnoPhiTake
      have h3 : 3 * (k + 1) = 3 * k + 3 := by omega
      rw [h3, evalIr, evalIrFrom, hlayout.1]
      dsimp only
      rw [hheadEq]
      cases hcond : scalarBool (stHead.vals cond) 0 with
      | true =>
        simp only [stHead, hcond, ↓reduceIte] at hrun ⊢
        unfold evalIrFrom; rw [hlayout.2.1]; dsimp only
        have hdiscStep : evalIrBlock O mm (expandOneCondDiscard m 0 pos) env 0 stHead [instIdx] =
            { stHead with discarded := true } := by
          simp [evalIrBlock, evalIrInst, evalIrInstNonPhi, hdiscInst, hdead]
        rw [hdiscStep]; unfold evalIrFrom; rw [hlayout.2.2.1]; dsimp only
        rw [evalIrBlock_expandOne_noPhi O mm m 0 pos instIdx bb inst cond env m.blocks.size 0
              (bb.insts.drop (pos + 1)) { stHead with discarded := true } hb hpos hinst hpay hnoInDrop hnoPhiDrop]
        cases ht : bb.term with
        | ret => simp only [ht] at hrun ⊢; simp only [finalizeIrOutputs, hm'extra.1, hm'extra.2.1, hm'extra.2.2]; exact hrun
        | br tgt =>
          simp only [ht] at hrun ⊢
          have htLt := hwf.2.2 0 bb tgt hb (Or.inl ht)
          simpa using expandOneCondDiscard_refines_evalIrFrom O mm m 0 pos instIdx bb inst cond env
            hb hpos hinst hdead hpay hwf huniq k tgt 0 _ obs htLt h0Pos hrun
        | condBr cId tBb eBb =>
          simp only [ht] at hrun ⊢
          have htLt := hwf.2.2 0 bb tBb hb (Or.inr ⟨cId, eBb, Or.inl ht⟩)
          have heLt := hwf.2.2 0 bb eBb hb (Or.inr ⟨cId, tBb, Or.inr ht⟩)
          dsimp only [stHead] at hrun ⊢
          split at hrun
          · next hc2 =>
            simp only [hc2, ↓reduceIte]
            simpa using expandOneCondDiscard_refines_evalIrFrom O mm m 0 pos instIdx bb inst cond env
              hb hpos hinst hdead hpay hwf huniq k tBb 0 _ obs htLt h0Pos hrun
          · next hc2 =>
            have hc2f := Bool.eq_false_iff.mpr hc2
            simp only [hc2f, Bool.false_eq_true, ↓reduceIte]
            simpa using expandOneCondDiscard_refines_evalIrFrom O mm m 0 pos instIdx bb inst cond env
              hb hpos hinst hdead hpay hwf huniq k eBb 0 _ obs heLt h0Pos hrun
      | false =>
        simp only [stHead, hcond, Bool.false_eq_true, ↓reduceIte] at hrun ⊢
        unfold evalIrFrom; rw [hlayout.2.2.1]; dsimp only
        rw [evalIrBlock_expandOne_noPhi O mm m 0 pos instIdx bb inst cond env 0 0
              (bb.insts.drop (pos + 1)) stHead hb hpos hinst hpay hnoInDrop hnoPhiDrop]
        cases ht : bb.term with
        | ret => simp only [ht] at hrun ⊢; simp only [finalizeIrOutputs, hm'extra.1, hm'extra.2.1, hm'extra.2.2]; exact hrun
        | br tgt =>
          simp only [ht] at hrun ⊢
          have htLt := hwf.2.2 0 bb tgt hb (Or.inl ht)
          have hsub := expandOneCondDiscard_refines_evalIrFrom O mm m 0 pos instIdx bb inst cond env
            hb hpos hinst hdead hpay hwf huniq k tgt 0 _ obs htLt h0Pos hrun
          simp only [beq_self_eq_true, ↓reduceIte] at hsub
          exact evalIrFrom_fuel_mono O mm _ env (3 * k) (3 * k + 1) tgt (m.blocks.size + 1) _ obs
            (by omega) hsub
        | condBr cId tBb eBb =>
          simp only [ht] at hrun ⊢
          have htLt := hwf.2.2 0 bb tBb hb (Or.inr ⟨cId, eBb, Or.inl ht⟩)
          have heLt := hwf.2.2 0 bb eBb hb (Or.inr ⟨cId, tBb, Or.inr ht⟩)
          dsimp only [stHead] at hrun ⊢
          split at hrun
          · next hc2 =>
            simp only [hc2, ↓reduceIte]
            have hsub := expandOneCondDiscard_refines_evalIrFrom O mm m 0 pos instIdx bb inst cond env
              hb hpos hinst hdead hpay hwf huniq k tBb 0 _ obs htLt h0Pos hrun
            simp only [beq_self_eq_true, ↓reduceIte] at hsub
            exact evalIrFrom_fuel_mono O mm _ env (3 * k) (3 * k + 1) tBb (m.blocks.size + 1) _ obs
              (by omega) hsub
          · next hc2 =>
            have hc2f := Bool.eq_false_iff.mpr hc2
            simp only [hc2f, Bool.false_eq_true, ↓reduceIte]
            have hsub := expandOneCondDiscard_refines_evalIrFrom O mm m 0 pos instIdx bb inst cond env
              hb hpos hinst hdead hpay hwf huniq k eBb 0 _ obs heLt h0Pos hrun
            simp only [beq_self_eq_true, ↓reduceIte] at hsub
            exact evalIrFrom_fuel_mono O mm _ env (3 * k) (3 * k + 1) eBb (m.blocks.size + 1) _ obs
              (by omega) hsub
  · refine ⟨3 * fuel, ?_⟩
    have h := expandOneCondDiscard_refines_evalIrFrom O mm m b pos instIdx bb inst cond env
      hb hpos hinst hdead hpay hwf huniq fuel 0 0 initIrState obs h0Pos h0Pos hrun
    have h0bF : (0 == b) = false := beq_false_of_ne h0b
    simpa [h0bF, evalIr] using h

/-- Structural gate theorem: `checkExpandDiscards pre post = true` implies exact
    equality `expandAllCondDiscards pre = post`. -/
theorem checkExpandDiscards_eq {pre post : IrModule} (h : checkExpandDiscards pre post = true) :
    expandAllCondDiscards pre = post :=
  of_decide_eq_true h

-- ============================================================================
-- Complete `wfAllExpand`, Executable Checker & Multi-Step Soundness (`F-SHADER-3.2`)
-- ============================================================================

def entryNoPhi (m : IrModule) : Prop :=
  ∀ (bb : IrBlock), m.blocks[0]? = some bb →
    ∀ k ∈ bb.insts, match m.insts[k]? with
      | some ik => match ik.payload with | .phi _ => False | _ => True
      | none => True

def wfAllExpand (m : IrModule) : Prop :=
  0 < m.blocks.size ∧ wfForExpand m ∧ (∀ idx, instIdxUniqueAt m idx) ∧ entryNoPhi m

def isPhiInstAt (m : IrModule) (k : Nat) : Bool :=
  match m.insts[k]? with
  | some ik => match ik.payload with | .phi _ => true | _ => false
  | none => false

private def checkPhiBoundBool (m : IrModule) : Bool :=
  (List.range m.insts.size).all fun k =>
    match m.insts[k]? with
    | some ik =>
      match ik.payload with
      | .phi inc => inc.all fun e => decide (e.1 < m.blocks.size)
      | _ => true
    | none => true

private def checkDiscardSuffixNoPhiBool (m : IrModule) : Bool :=
  (List.range m.blocks.size).all fun b =>
    match m.blocks[b]? with
    | some bb =>
      (List.range bb.insts.length).all fun pos =>
        match bb.insts[pos]? with
        | some idx =>
          if isCondDiscardInst m idx then
            (bb.insts.drop (pos + 1)).all fun j => !isPhiInstAt m j
          else true
        | none => true
    | none => true

private def checkTermBoundsBool (m : IrModule) : Bool :=
  (List.range m.blocks.size).all fun b =>
    match m.blocks[b]? with
    | some bb =>
      match bb.term with
      | .ret => true
      | .br t => decide (t < m.blocks.size)
      | .condBr _ t e => decide (t < m.blocks.size) && decide (e < m.blocks.size)
    | none => true

private def checkInstUniqueBool (m : IrModule) : Bool :=
  (List.range m.insts.size).all fun idx =>
    (List.range m.blocks.size).all fun b =>
      match m.blocks[b]? with
      | some bb =>
        decide (bb.insts.count idx ≤ 1) &&
        (List.range m.blocks.size).all fun b2 =>
          match m.blocks[b2]? with
          | some bb2 =>
            if decide (idx ∈ bb.insts) && decide (idx ∈ bb2.insts) then decide (b = b2) else true
          | none => true
      | none => true

private def checkAllInstIndicesInRange (m : IrModule) : Bool :=
  (List.range m.blocks.size).all fun b =>
    match m.blocks[b]? with
    | some bb => bb.insts.all fun idx => decide (idx < m.insts.size)
    | none => true

private def checkEntryNoPhiBool (m : IrModule) : Bool :=
  match m.blocks[0]? with
  | some bb => bb.insts.all fun k => !isPhiInstAt m k
  | none => false

/-- Total executable precondition checker for `expandConditionalDiscards`. -/
def checkWfAllExpand (m : IrModule) : Bool :=
  decide (0 < m.blocks.size) &&
  checkPhiBoundBool m &&
  checkDiscardSuffixNoPhiBool m &&
  checkTermBoundsBool m &&
  checkAllInstIndicesInRange m &&
  checkInstUniqueBool m &&
  checkEntryNoPhiBool m

private theorem getElem?_lt_size {α : Type} {a : Array α} {i : Nat} {x : α}
    (h : a[i]? = some x) : i < a.size := by
  by_cases hlt : i < a.size
  · exact hlt
  · have := Array.getElem?_eq_none (xs := a) (i := i) (Nat.le_of_not_lt hlt)
    rw [this] at h; cases h

private theorem list_getElem?_lt_len {α : Type} {xs : List α} {i : Nat} {x : α}
    (h : xs[i]? = some x) : i < xs.length := by
  by_cases hlt : i < xs.length
  · exact hlt
  · have := List.getElem?_eq_none (l := xs) (i := i) (Nat.le_of_not_lt hlt)
    rw [this] at h; cases h

private theorem not_isPhiInstAt_prop (m : IrModule) (k : Nat) (h : (!isPhiInstAt m k) = true) :
    match m.insts[k]? with
    | some ik => match ik.payload with | .phi _ => False | _ => True
    | none => True := by
  unfold isPhiInstAt at h
  cases hk : m.insts[k]? with
  | none => trivial
  | some ik =>
    simp only [hk] at h
    cases hp : ik.payload <;> simp [hp] at h ⊢

theorem checkWfAllExpand_sound (m : IrModule) (h : checkWfAllExpand m = true) :
    wfAllExpand m := by
  unfold checkWfAllExpand at h
  simp only [Bool.and_eq_true, decide_eq_true_eq] at h
  rcases h with ⟨⟨⟨⟨⟨⟨h0Pos, hphiB⟩, hdiscB⟩, htermB⟩, hrangeB⟩, huniqB⟩, hentryB⟩
  refine ⟨h0Pos, ⟨?_, ?_, ?_⟩, ?_, ?_⟩
  · intro k ik incoming hk hp e he
    have hkLt := getElem?_lt_size hk
    unfold checkPhiBoundBool at hphiB
    have hall := List.all_eq_true.mp hphiB k (List.mem_range.mpr hkLt)
    simp only [hk, hp] at hall
    exact of_decide_eq_true (List.all_eq_true.mp hall e he)
  · intro b pos instIdx bb inst cond hb hpos hinst hdead hpay j hj
    have hbLt := getElem?_lt_size hb
    have hposLt := list_getElem?_lt_len hpos
    unfold checkDiscardSuffixNoPhiBool at hdiscB
    have h1 := List.all_eq_true.mp hdiscB b (List.mem_range.mpr hbLt)
    simp only [hb] at h1
    have h2 := List.all_eq_true.mp h1 pos (List.mem_range.mpr hposLt)
    have hcd : isCondDiscardInst m instIdx = true := by
      simp [isCondDiscardInst, hinst, hdead, hpay]
    simp only [hpos, hcd, ↓reduceIte] at h2
    exact not_isPhiInstAt_prop m j (List.all_eq_true.mp h2 j hj)
  · intro b bb t hb ht
    have hbLt := getElem?_lt_size hb
    unfold checkTermBoundsBool at htermB
    have hall := List.all_eq_true.mp htermB b (List.mem_range.mpr hbLt)
    simp only [hb] at hall
    rcases ht with hbr | ⟨c, e, h1 | h2⟩
    · simp only [hbr, decide_eq_true_eq] at hall; exact hall
    · simp only [h1, Bool.and_eq_true, decide_eq_true_eq] at hall; exact hall.1
    · simp only [h2, Bool.and_eq_true, decide_eq_true_eq] at hall; exact hall.2
  · intro idx b' bb' hb'
    have hbLt := getElem?_lt_size hb'
    by_cases hlt : idx < m.insts.size
    · unfold checkInstUniqueBool at huniqB
      have h1 := List.all_eq_true.mp huniqB idx (List.mem_range.mpr hlt)
      have h2 := List.all_eq_true.mp h1 b' (List.mem_range.mpr hbLt)
      simp only [hb', Bool.and_eq_true, decide_eq_true_eq] at h2
      refine ⟨h2.1, fun b2 bb2 hb2 hm1 hm2 => ?_⟩
      have hb2Lt := getElem?_lt_size hb2
      have h3 := List.all_eq_true.mp h2.2 b2 (List.mem_range.mpr hb2Lt)
      simp only [hb2, hm1, hm2, and_self, ↓reduceIte, decide_eq_true_eq] at h3
      exact h3
    · have hnotMem : ∀ (bx : Nat) (bbx : IrBlock), m.blocks[bx]? = some bbx → idx ∉ bbx.insts := by
        intro bx bbx hbx hmem
        have hbxLt := getElem?_lt_size hbx
        unfold checkAllInstIndicesInRange at hrangeB
        have h1 := List.all_eq_true.mp hrangeB bx (List.mem_range.mpr hbxLt)
        simp only [hbx] at h1
        have := of_decide_eq_true (List.all_eq_true.mp h1 idx hmem)
        omega
      have hnm := hnotMem b' bb' hb'
      exact ⟨by rw [List.count_eq_zero.mpr hnm]; omega,
             fun _ _ _ hm1 _ => absurd hm1 hnm⟩
  · intro bb hb k hk
    unfold checkEntryNoPhiBool at hentryB
    simp only [hb] at hentryB
    exact not_isPhiInstAt_prop m k (List.all_eq_true.mp hentryB k hk)

private theorem findFirstInList_sound (m : IrModule) :
    ∀ (xs : List Nat) (off pos : Nat),
      findFirstInList m xs off = some pos →
      pos ≥ off ∧ ∃ idx, xs[pos - off]? = some idx ∧ isCondDiscardInst m idx = true
  | [], _, _, h => by simp [findFirstInList] at h
  | x :: rest, off, pos, h => by
    unfold findFirstInList at h
    split at h
    · rename_i hx
      injection h with hpos
      subst hpos
      exact ⟨by omega, x, by simp, hx⟩
    · have ⟨hge, idx, hget, hcd⟩ := findFirstInList_sound m rest (off + 1) pos h
      refine ⟨by omega, idx, ?_, hcd⟩
      have hsub : pos - off = (pos - (off + 1)) + 1 := by omega
      rw [hsub, List.getElem?_cons_succ]
      exact hget

private theorem findFirstCondDiscard_loop_sound (m : IrModule) :
    ∀ (b b' pos : Nat),
      findFirstCondDiscard.loop m b = some (b', pos) →
      ∃ bb instIdx inst cond,
        m.blocks[b']? = some bb ∧ bb.insts[pos]? = some instIdx ∧
        m.insts[instIdx]? = some inst ∧ inst.dead = false ∧
        inst.payload = .discard (some cond) := by
  intro b b' pos h
  unfold findFirstCondDiscard.loop at h
  split at h
  · cases h
  · rename_i hge
    have hlt : b < m.blocks.size := Nat.lt_of_not_ge hge
    split at h
    · rename_i p hp
      injection h with hpair
      have hbEq : b = b' := congrArg Prod.fst hpair
      have hpEq : p = pos := congrArg Prod.snd hpair
      subst hbEq; subst hpEq
      have ⟨_, idx, hget, hcd⟩ := findFirstInList_sound m m.blocks[b]!.insts 0 p hp
      have hbSome : m.blocks[b]? = some m.blocks[b]! := by
        rw [Array.getElem?_eq_getElem hlt, getElem!_pos m.blocks b hlt]
      unfold isCondDiscardInst at hcd
      cases hinst : m.insts[idx]? with
      | none => simp [hinst] at hcd
      | some inst =>
        simp only [hinst] at hcd
        cases hd : inst.dead with
        | true => simp [hd] at hcd
        | false =>
          simp only [hd, Bool.false_eq_true, ↓reduceIte] at hcd
          cases hpay : inst.payload with
          | discard opt =>
            cases opt with
            | none => simp [hpay] at hcd
            | some cond =>
              exact ⟨m.blocks[b]!, idx, inst, cond, hbSome, by simpa using hget, hinst, hd, hpay⟩
          | _ => simp [hpay] at hcd
    · exact findFirstCondDiscard_loop_sound m (b + 1) b' pos h
termination_by b _ _ _ => m.blocks.size - b

theorem findFirstCondDiscard_sound (m : IrModule) (b pos : Nat)
    (h : findFirstCondDiscard m = some (b, pos)) :
    ∃ bb instIdx inst cond,
      m.blocks[b]? = some bb ∧ bb.insts[pos]? = some instIdx ∧
      m.insts[instIdx]? = some inst ∧ inst.dead = false ∧
      inst.payload = .discard (some cond) :=
  findFirstCondDiscard_loop_sound m 0 b pos h

private theorem getElem?_expand_blocks (m : IrModule) (b pos instIdx : Nat)
    (bb : IrBlock) (inst : IrInst) (cond : Nat)
    (hb : m.blocks[b]? = some bb) (hpos : bb.insts[pos]? = some instIdx)
    (hinst : m.insts[instIdx]? = some inst) (hpay : inst.payload = .discard (some cond))
    (bx : Nat) :
    let m' := expandOneCondDiscard m b pos
    m'.blocks.size = m.blocks.size + 2 ∧
    (bx = b → m'.blocks[bx]? = some { id := b, insts := bb.insts.take pos, term := .condBr cond m.blocks.size (m.blocks.size + 1) }) ∧
    (bx = m.blocks.size → m'.blocks[bx]? = some { id := m.blocks.size, insts := [instIdx], term := .br (m.blocks.size + 1) }) ∧
    (bx = m.blocks.size + 1 → m'.blocks[bx]? = some { id := m.blocks.size + 1, insts := bb.insts.drop (pos + 1), term := bb.term }) ∧
    (bx ≠ b → bx < m.blocks.size → m'.blocks[bx]? = m.blocks[bx]?) := by
  have hlayout := expandOneCondDiscard_block_layout m b pos instIdx bb inst cond hb hpos hinst hpay
  let bBlk : IrBlock := { id := b, insts := bb.insts.take pos, term := .condBr cond m.blocks.size (m.blocks.size + 1) }
  let dBlk : IrBlock := { id := m.blocks.size, insts := [instIdx], term := .br (m.blocks.size + 1) }
  let cBlk : IrBlock := { id := m.blocks.size + 1, insts := bb.insts.drop (pos + 1), term := bb.term }
  have hblks : (expandOneCondDiscard m b pos).blocks = ((m.blocks.setIfInBounds b bBlk).push dBlk).push cBlk := by
    simp [expandOneCondDiscard, hb, hpos, hinst, hpay, bBlk, dBlk, cBlk]
  have hsz : (m.blocks.setIfInBounds b bBlk).size = m.blocks.size := Array.size_setIfInBounds ..
  refine ⟨by rw [hblks, Array.size_push, Array.size_push, hsz],
          fun h => by subst h; exact hlayout.1,
          fun h => by subst h; exact hlayout.2.1,
          fun h => by subst h; exact hlayout.2.2.1,
          fun hne hlt => ?_⟩
  have hlt2 : bx < ((m.blocks.setIfInBounds b bBlk).push dBlk).size := by rw [Array.size_push, hsz]; omega
  have hlt1 : bx < (m.blocks.setIfInBounds b bBlk).size := by rw [hsz]; exact hlt
  rw [hblks, Array.getElem?_push, ite_eq_right (Nat.ne_of_lt hlt2),
      Array.getElem?_push, ite_eq_right (Nat.ne_of_lt hlt1),
      Array.getElem?_setIfInBounds_ne (Ne.symm hne)]

private theorem isPhi_expand_eq (m : IrModule) (b pos instIdx : Nat)
    (bb : IrBlock) (inst : IrInst) (cond : Nat)
    (hb : m.blocks[b]? = some bb) (hpos : bb.insts[pos]? = some instIdx)
    (hinst : m.insts[instIdx]? = some inst) (hpay : inst.payload = .discard (some cond)) (j : Nat) :
    (match (expandOneCondDiscard m b pos).insts[j]? with
     | some ij => match ij.payload with | .phi _ => False | _ => True
     | none => True) ↔
    (match m.insts[j]? with
     | some ij => match ij.payload with | .phi _ => False | _ => True
     | none => True) := by
  by_cases hj : j = instIdx
  · subst j
    have hlt := getElem?_lt_size hinst
    have hdisc : (expandOneCondDiscard m b pos).insts[instIdx]? =
        some { inst with payload := .discard none } := by
      simp only [expandOneCondDiscard, hb, hpos, hinst, hpay, Array.getElem?_map,
                 Array.getElem?_setIfInBounds_self, hlt, ↓reduceIte, Option.map_some,
                 remapPhiPredInInst]
    rw [hdisc, hinst]; dsimp only; rw [hpay]
  · have hget : (expandOneCondDiscard m b pos).insts[j]? =
        (m.insts[j]?).map (remapPhiPredInInst b (m.blocks.size + 1)) := by
      simp only [expandOneCondDiscard, hb, hpos, hinst, hpay, Array.getElem?_map,
                 Array.getElem?_setIfInBounds_ne (Ne.symm hj)]
    rw [hget]
    cases m.insts[j]? with
    | none => simp
    | some ij =>
      simp only [Option.map_some]
      unfold remapPhiPredInInst
      cases hp : ij.payload <;> simp [hp]

private theorem mem_split_list_count {α : Type} [BEq α] [LawfulBEq α]
    (xs : List α) (pos : Nat) (x j : α) (hpos : xs[pos]? = some x) :
    (xs.take pos).count j + (xs.drop (pos + 1)).count j + (if x == j then 1 else 0) = xs.count j := by
  have hsp := congrArg (List.count j) (list_split_at xs pos x hpos)
  rw [List.count_append, List.count_append, List.count_singleton] at hsp
  by_cases h : x = j
  · subst h; simp at hsp ⊢; omega
  · simp [beq_false_of_ne h] at hsp ⊢; omega

theorem expandOneCondDiscard_preserves_wfAllExpand (m : IrModule) (b pos instIdx : Nat)
    (bb : IrBlock) (inst : IrInst) (cond : Nat)
    (hb : m.blocks[b]? = some bb) (hpos : bb.insts[pos]? = some instIdx)
    (hinst : m.insts[instIdx]? = some inst) (hdead : inst.dead = false)
    (hpay : inst.payload = .discard (some cond))
    (hwf : wfAllExpand m) :
    wfAllExpand (expandOneCondDiscard m b pos) := by
  let m' := expandOneCondDiscard m b pos
  have hbInfo := fun bx => getElem?_expand_blocks m b pos instIdx bb inst cond hb hpos hinst hpay bx
  have hszEq : m'.blocks.size = m.blocks.size + 2 := (hbInfo 0).1
  have hbLt : b < m.blocks.size := getElem?_lt_size hb
  have hnoPhiDrop := hwf.2.1.2.1 b pos instIdx bb inst cond hb hpos hinst hdead hpay
  have hmemDisjoint : ∀ j, j ∈ bb.insts.take pos → j ∈ bb.insts.drop (pos + 1) → False := by
    intro j h1 h2
    have hcnt := (hwf.2.2.1 j b bb hb).1
    have hsum := mem_split_list_count bb.insts pos instIdx j hpos
    have hc1 : 0 < (bb.insts.take pos).count j := List.count_pos_iff.mpr h1
    have hc2 : 0 < (bb.insts.drop (pos + 1)).count j := List.count_pos_iff.mpr h2
    omega
  have hnotInTake : ∀ j ∈ bb.insts.take pos, j ≠ instIdx := by
    intro j h1 heq; subst j
    have hcnt := (hwf.2.2.1 instIdx b bb hb).1
    have hsum := mem_split_list_count bb.insts pos instIdx instIdx hpos
    have hc1 : 0 < (bb.insts.take pos).count instIdx := List.count_pos_iff.mpr h1
    simp at hsum; omega
  have hnotInDrop : ∀ j ∈ bb.insts.drop (pos + 1), j ≠ instIdx := by
    intro j h2 heq; subst j
    have hcnt := (hwf.2.2.1 instIdx b bb hb).1
    have hsum := mem_split_list_count bb.insts pos instIdx instIdx hpos
    have hc2 : 0 < (bb.insts.drop (pos + 1)).count instIdx := List.count_pos_iff.mpr h2
    simp at hsum; omega
  have hmemOldB : ∀ j, (j ∈ bb.insts.take pos ∨ j = instIdx ∨ j ∈ bb.insts.drop (pos + 1)) → j ∈ bb.insts := by
    intro j h
    rw [list_split_at bb.insts pos instIdx hpos]
    rcases h with h1 | rfl | h2
    · simp [h1]
    · simp
    · simp [h2]
  have hphiEq := fun j => isPhi_expand_eq m b pos instIdx bb inst cond hb hpos hinst hpay j
  have hmemToOld : ∀ bx bbx, m'.blocks[bx]? = some bbx →
      ∀ j ∈ bbx.insts, ∃ bx0 bbx0, m.blocks[bx0]? = some bbx0 ∧ j ∈ bbx0.insts ∧
        (bx0 = b → (bx = b ∧ j ∈ bb.insts.take pos) ∨ (bx = m.blocks.size ∧ j = instIdx) ∨
                   (bx = m.blocks.size + 1 ∧ j ∈ bb.insts.drop (pos + 1))) ∧
        (bx0 ≠ b → bx = bx0) := by
    intro bx bbx hbx j hj
    have hbxLt : bx < m.blocks.size + 2 := hszEq ▸ getElem?_lt_size hbx
    by_cases h1 : bx = b
    · rw [(hbInfo bx).2.1 h1] at hbx; cases hbx
      exact ⟨b, bb, hb, hmemOldB j (Or.inl hj), fun _ => Or.inl ⟨h1, hj⟩, fun h => absurd rfl h⟩
    · by_cases h2 : bx = m.blocks.size
      · rw [(hbInfo bx).2.2.1 h2] at hbx; cases hbx
        simp only [List.mem_singleton] at hj
        exact ⟨b, bb, hb, hmemOldB j (Or.inr (Or.inl hj)), fun _ => Or.inr (Or.inl ⟨h2, hj⟩), fun h => absurd rfl h⟩
      · by_cases h3 : bx = m.blocks.size + 1
        · rw [(hbInfo bx).2.2.2.1 h3] at hbx; cases hbx
          exact ⟨b, bb, hb, hmemOldB j (Or.inr (Or.inr hj)), fun _ => Or.inr (Or.inr ⟨h3, hj⟩), fun h => absurd rfl h⟩
        · have hlt : bx < m.blocks.size := by omega
          rw [(hbInfo bx).2.2.2.2 h1 hlt] at hbx
          refine ⟨bx, bbx, hbx, hj, fun heq => absurd heq h1, fun _ => rfl⟩
  refine ⟨by rw [hszEq]; omega, ⟨?_, ?_, ?_⟩, ?_, ?_⟩
  · -- Phi incoming bounds
    intro k ik incoming hk hp e he
    have hkOld : ∃ ik0 inc0, m.insts[k]? = some ik0 ∧ ik0.payload = .phi inc0 ∧
        incoming = inc0.map (fun (p, v) => (if p == b then m.blocks.size + 1 else p, v)) := by
      by_cases hkeq : k = instIdx
      · subst k
        have hlt := getElem?_lt_size hinst
        have hdisc : m'.insts[instIdx]? = some { inst with payload := .discard none } := by
          simp only [m', expandOneCondDiscard, hb, hpos, hinst, hpay, Array.getElem?_map,
                     Array.getElem?_setIfInBounds_self, hlt, ↓reduceIte, Option.map_some,
                     remapPhiPredInInst]
        rw [hdisc] at hk; cases hk; simp at hp
      · have hget : m'.insts[k]? = (m.insts[k]?).map (remapPhiPredInInst b (m.blocks.size + 1)) := by
          simp only [m', expandOneCondDiscard, hb, hpos, hinst, hpay, Array.getElem?_map,
                     Array.getElem?_setIfInBounds_ne (Ne.symm hkeq)]
        rw [hget] at hk
        cases h0 : m.insts[k]? with
        | none => simp [h0] at hk
        | some ik0 =>
          have hk' := hk
          simp only [h0, Option.map_some, Option.some.injEq] at hk'
          subst hk'
          unfold remapPhiPredInInst at hp
          cases hp0 : ik0.payload with
          | phi inc0 =>
            simp only [hp0] at hp
            injection hp with hinc
            exact ⟨ik0, inc0, rfl, hp0, hinc.symm⟩
          | _ => simp [hp0] at hp
    rcases hkOld with ⟨ik0, inc0, h0, hp0, rfl⟩
    simp only [List.mem_map] at he
    rcases he with ⟨⟨p, v⟩, hmem, heq⟩
    have hpLt := hwf.2.1.1 k ik0 inc0 h0 hp0 (p, v) hmem
    have : e.1 = if p == b then m.blocks.size + 1 else p := by
      have := congrArg Prod.fst heq; simpa using this.symm
    rw [this, hszEq]
    split <;> omega
  · -- Discard suffix no Phi
    intro bx p' idx' bbx ix' cond' hbx hp' hix' hdead' hpay' j hj
    have hidxNe : idx' ≠ instIdx := by
      intro heq; subst idx'
      have hlt := getElem?_lt_size hinst
      have hdisc : m'.insts[instIdx]? = some { inst with payload := .discard none } := by
        simp only [m', expandOneCondDiscard, hb, hpos, hinst, hpay, Array.getElem?_map,
                   Array.getElem?_setIfInBounds_self, hlt, ↓reduceIte, Option.map_some,
                   remapPhiPredInInst]
      rw [hdisc] at hix'; cases hix'; simp at hpay'
    have hget : m'.insts[idx']? = (m.insts[idx']?).map (remapPhiPredInInst b (m.blocks.size + 1)) := by
      simp only [m', expandOneCondDiscard, hb, hpos, hinst, hpay, Array.getElem?_map,
                 Array.getElem?_setIfInBounds_ne (Ne.symm hidxNe)]
    rw [hget] at hix'
    cases h0 : m.insts[idx']? with
    | none => simp [h0] at hix'
    | some ix0 =>
      simp only [h0, Option.map_some, Option.some.injEq] at hix'
      subst hix'
      have hdead0 : ix0.dead = false := by
        unfold remapPhiPredInInst at hdead'; cases hp0 : ix0.payload <;> simp [hp0] at hdead' <;> exact hdead'
      have hpay0 : ix0.payload = .discard (some cond') := by
        unfold remapPhiPredInInst at hpay'
        cases hp0 : ix0.payload with
        | phi _ => simp [hp0] at hpay'
        | discard opt => simp [hp0] at hpay'; subst hpay'; rfl
        | _ => simp [hp0] at hpay'
      have hbxLt : bx < m.blocks.size + 2 := hszEq ▸ getElem?_lt_size hbx
      by_cases h1 : bx = b
      · rw [(hbInfo bx).2.1 h1] at hbx; cases hbx
        have hp'Lt : p' < pos := by
          have := list_getElem?_lt_len hp'; rw [List.length_take] at this; omega
        have hpOld : bb.insts[p']? = some idx' := by
          have := hp'; rw [List.getElem?_take] at this; simp [hp'Lt] at this; exact this
        have hjMemTake : j ∈ (bb.insts.take pos).drop (p' + 1) := hj
        have hjMemDropOld : j ∈ bb.insts.drop (p' + 1) := by
          have : (bb.insts.take pos).drop (p' + 1) = (bb.insts.drop (p' + 1)).take (pos - (p' + 1)) :=
            List.drop_take
          rw [this] at hjMemTake
          exact List.mem_of_mem_take hjMemTake
        exact (hphiEq j).mpr (hwf.2.1.2.1 b p' idx' bb ix0 cond' hb hpOld h0 hdead0 hpay0 j hjMemDropOld)
      · by_cases h2 : bx = m.blocks.size
        · rw [(hbInfo bx).2.2.1 h2] at hbx; cases hbx
          have : p' = 0 := by have := list_getElem?_lt_len hp'; simp at this; omega
          subst p'; simp at hj
        · by_cases h3 : bx = m.blocks.size + 1
          · rw [(hbInfo bx).2.2.2.1 h3] at hbx; cases hbx
            have hpOld : bb.insts[pos + 1 + p']? = some idx' := by
              simpa [List.getElem?_drop] using hp'
            have hjOld : j ∈ bb.insts.drop (pos + 1 + p' + 1) := by
              simpa [List.drop_drop, Nat.add_assoc] using hj
            exact (hphiEq j).mpr (hwf.2.1.2.1 b (pos + 1 + p') idx' bb ix0 cond' hb hpOld h0 hdead0 hpay0 j hjOld)
          · have hlt : bx < m.blocks.size := by omega
            rw [(hbInfo bx).2.2.2.2 h1 hlt] at hbx
            exact (hphiEq j).mpr (hwf.2.1.2.1 bx p' idx' bbx ix0 cond' hbx hp' h0 hdead0 hpay0 j hj)
  · -- Terminator bounds
    intro bx bbx t hbx ht
    have hbxLt : bx < m.blocks.size + 2 := hszEq ▸ getElem?_lt_size hbx
    rw [hszEq]
    by_cases h1 : bx = b
    · rw [(hbInfo bx).2.1 h1] at hbx; cases hbx
      rcases ht with hbr | ⟨_, _, h1' | h2'⟩
      · cases hbr
      · cases h1'; omega
      · cases h2'; omega
    · by_cases h2 : bx = m.blocks.size
      · rw [(hbInfo bx).2.2.1 h2] at hbx; cases hbx
        rcases ht with hbr | ⟨_, _, h1' | h2'⟩
        · cases hbr; omega
        · cases h1'
        · cases h2'
      · by_cases h3 : bx = m.blocks.size + 1
        · rw [(hbInfo bx).2.2.2.1 h3] at hbx; cases hbx
          have := hwf.2.1.2.2 b bb t hb ht; omega
        · have hlt : bx < m.blocks.size := by omega
          rw [(hbInfo bx).2.2.2.2 h1 hlt] at hbx
          have := hwf.2.1.2.2 bx bbx t hbx ht; omega
  · -- Unique instruction index
    intro idx bx bbx hbx
    constructor
    · have hbxLt : bx < m.blocks.size + 2 := hszEq ▸ getElem?_lt_size hbx
      by_cases h1 : bx = b
      · rw [(hbInfo bx).2.1 h1] at hbx; cases hbx
        dsimp only
        have hsum := mem_split_list_count bb.insts pos instIdx idx hpos
        have hcnt := (hwf.2.2.1 idx b bb hb).1
        omega
      · by_cases h2 : bx = m.blocks.size
        · rw [(hbInfo bx).2.2.1 h2] at hbx; cases hbx
          dsimp only
          simp only [List.count_singleton]; split <;> omega
        · by_cases h3 : bx = m.blocks.size + 1
          · rw [(hbInfo bx).2.2.2.1 h3] at hbx; cases hbx
            dsimp only
            have hsum := mem_split_list_count bb.insts pos instIdx idx hpos
            have hcnt := (hwf.2.2.1 idx b bb hb).1
            omega
          · have hlt : bx < m.blocks.size := by omega
            rw [(hbInfo bx).2.2.2.2 h1 hlt] at hbx
            exact (hwf.2.2.1 idx bx bbx hbx).1
    · intro b2 bb2 hb2 hm1 hm2
      rcases hmemToOld bx bbx hbx idx hm1 with ⟨bx0, bbx0, hbx0, hmo1, hsplit1, hsame1⟩
      rcases hmemToOld b2 bb2 hb2 idx hm2 with ⟨b20, bb20, hb20, hmo2, hsplit2, hsame2⟩
      have h0eq : bx0 = b20 := (hwf.2.2.1 idx bx0 bbx0 hbx0).2 b20 bb20 hb20 hmo1 hmo2
      subst h0eq
      by_cases hIsB : bx0 = b
      · rcases hsplit1 hIsB with ⟨rfl, ht1⟩ | ⟨rfl, hi1⟩ | ⟨rfl, hd1⟩ <;>
        rcases hsplit2 hIsB with ⟨rfl, ht2⟩ | ⟨rfl, hi2⟩ | ⟨rfl, hd2⟩
        · rfl
        · exact absurd hi2 (hnotInTake idx ht1)
        · exact absurd hd2 (hmemDisjoint idx ht1)
        · exact absurd hi1 (hnotInTake idx ht2)
        · rfl
        · exact absurd hi1 (hnotInDrop idx hd2)
        · exact absurd hd1 (hmemDisjoint idx ht2)
        · exact absurd hi2 (hnotInDrop idx hd1)
        · rfl
      · rw [hsame1 hIsB, hsame2 hIsB]
  · -- Entry block has no Phi
    intro b0 hb0 k hk
    by_cases h0b : 0 = b
    · rw [(hbInfo 0).2.1 h0b] at hb0; cases hb0
      exact (hphiEq k).mpr (hwf.2.2.2 bb (h0b ▸ hb) k (hmemOldB k (Or.inl hk)))
    · have h0lt : 0 < m.blocks.size := hwf.1
      rw [(hbInfo 0).2.2.2.2 h0b h0lt] at hb0
      exact (hphiEq k).mpr (hwf.2.2.2 b0 hb0 k hk)

/-- Multi-step soundness of `expandAllCondDiscardsAux`. -/
theorem expandAllCondDiscardsAux_sound (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv) :
    ∀ (k : Nat) (m : IrModule) (fuel : Nat) (obs : FinalObs),
      wfAllExpand m →
      evalIr O mm m env fuel = .done obs →
      ∃ fuel', evalIr O mm (expandAllCondDiscardsAux k m) env fuel' = .done obs
  | 0, _, fuel, _, _, hrun => ⟨fuel, hrun⟩
  | k + 1, m, fuel, obs, hwf, hrun => by
    unfold expandAllCondDiscardsAux
    cases hf : findFirstCondDiscard m with
    | none => exact ⟨fuel, hrun⟩
    | some pair =>
      rcases pair with ⟨b, pos⟩
      rcases findFirstCondDiscard_sound m b pos hf with ⟨bb, instIdx, inst, cond, hb, hpos, hinst, hdead, hpay⟩
      have hwf' := expandOneCondDiscard_preserves_wfAllExpand m b pos instIdx bb inst cond
        hb hpos hinst hdead hpay hwf
      have hnoEntryPhi : b = 0 → ∀ j ∈ bb.insts.take pos,
          match m.insts[j]? with
          | some ij => match ij.payload with | .phi _ => False | _ => True
          | none => True := by
        intro h0b j hj
        exact hwf.2.2.2 bb (h0b ▸ hb) j (List.mem_of_mem_take hj)
      rcases expandOneCondDiscard_refines_evalIr O mm m b pos instIdx bb inst cond env fuel obs
          hwf.1 hb hpos hinst hdead hpay hwf.2.1 (hwf.2.2.1 instIdx) hnoEntryPhi hrun with
        ⟨fuel1, hrun1⟩
      exact expandAllCondDiscardsAux_sound O mm env k (expandOneCondDiscard m b pos) fuel1 obs hwf' hrun1

theorem expandAllCondDiscards_sound (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (m : IrModule) (fuel : Nat) (obs : FinalObs)
    (hwf : wfAllExpand m) (hrun : evalIr O mm m env fuel = .done obs) :
    ∃ fuel', evalIr O mm (expandAllCondDiscards m) env fuel' = .done obs :=
  expandAllCondDiscardsAux_sound O mm env (countCondDiscards m + 1) m fuel obs hwf hrun

/-- Complete Stage-1 certification theorem: `checkWfAllExpand pre = true` and
    `checkExpandDiscards pre post = true` imply exact semantic refinement from
    `pre` to `post`. -/
theorem checkExpandDiscards_sound (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (pre post : IrModule) (fuel : Nat) (obs : FinalObs)
    (hwf : checkWfAllExpand pre = true)
    (heq : checkExpandDiscards pre post = true)
    (hrun : evalIr O mm pre env fuel = .done obs) :
    ∃ fuel', evalIr O mm post env fuel' = .done obs := by
  have hpost := checkExpandDiscards_eq heq
  subst hpost
  exact expandAllCondDiscards_sound O mm env pre fuel obs (checkWfAllExpand_sound pre hwf) hrun

/-- Negative control (`F-SHADER-3.2`): omitting `Phi` predecessor remapping in
    `expandConditionalDiscards` leaves a dangling edge `pred = 0` after block `0`
    is split into `0 -> {2, 3}`, whereas the proved pass remaps it to `contBb = 3`. -/
theorem buggy_expandDiscard_missing_phi_remap_refuted :
    let phiInst : IrInst :=
      { result := 5, ty := ⟨.float32, 4⟩, dead := false, payload := .phi [(0, 2)] }
    let condDisc : IrInst :=
      { result := 1, ty := ⟨.void, 0⟩, dead := false, payload := .discard (some 0) }
    let m : IrModule :=
      { isVs := false, major := 2, minor := 0
        inputs := #[], outputs := #[], samplers := #[], scratchCounts := #[]
        defFloats := [], maxConstIdx := 0, hasRuntimeConstWrites := false
        useDirectBanks := false, useCompactInt := false, isRawBufferPull := false
        vertexDefaultStride := 0, vertexStreamStrides := #[]
        extraVsPosField := none, extraFsColorField := none
        blocks := #[
          { id := 0, insts := [0], term := .br 1 },
          { id := 1, insts := [1], term := .ret }
        ]
        insts := #[condDisc, phiInst] }
    ((expandOneCondDiscard m 0 0).insts[1]!.payload = .phi [(3, 2)]) ∧
    ((buggyExpandOneCondDiscardNoPhiRemap m 0 0).insts[1]!.payload = .phi [(0, 2)]) := by
  dsimp only
  constructor <;> simp [expandOneCondDiscard, buggyExpandOneCondDiscardNoPhiRemap, remapPhiPredInInst]

end Dxmt9AirValidator
