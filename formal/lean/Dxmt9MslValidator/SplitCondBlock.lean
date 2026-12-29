import Dxmt9AirValidator.IrLang
import Dxmt9AirValidator.ValidatorCore

/-!
# Certified Conditional-Block Scheduling Split (`splitHeavyCondBlocks`)

Exact Lean 4 model and core-only semantic refinement proof for splitting a
single-block pure `then` arm of `if (cond) { head; tail } else { ... }` into
two sequential `if (cond)` blocks joined by `joinBb`:

  condBb:  condBr cond thenBb joinBb
  thenBb:  head; br joinBb
  joinBb:  phi[(thenBb, v), (condBb, zero(v))]; condBr cond then1Bb eBb
  then1Bb: subst(tail); br mergeBb

Zero side effects inside `thenBb` (`phi`/`discard`/`storeScratch`/`storeOutput`
forbidden), unique predecessor `condBb` for `thenBb`, no definition of `cond`
inside `thenBb`, no forward reference within `head`, and exact `Phi` remapping
on both `thenBb -> then1Bb` and empty-`else` `condBb -> joinBb` edges.
-/

namespace Dxmt9MslValidator

open Dxmt9AirValidator

/-- Non-phi operand IDs read by an IR instruction payload. -/
def instNonPhiUses : IrPayload → List Nat
  | .loadConstFloat _ (some r) => [r]
  | .loadScratch _ idx => [idx]
  | .storeScratch _ idx val _ => [idx, val]
  | .unaryOp _ s => [s]
  | .binaryOp _ l r => [l, r]
  | .ternaryOp _ a b c => [a, b, c]
  | .swizzle s _ _ _ _ _ => [s]
  | .extractLane s _ => [s]
  | .constructVec e0 e1 e2 e3 cnt => [e0, e1, e2, e3].take cnt
  | .writeMaskMerge b val _ => [b, val]
  | .sampleTex _ _ c bias dx dy _ _ _ bd => c :: ([bias, dx, dy, bd].filterMap id)
  | .discard (some c) => [c]
  | .storeOutput _ val => [val]
  | _ => []

/-- True iff `p` is permitted inside a splittable `thenBb` (no Phi/side effects). -/
def isPureSplittablePayload : IrPayload → Bool
  | .phi _ | .discard _ | .storeScratch .. | .storeOutput .. => false
  | _ => true

/-- Supported zero-constant value types for `joinBb` false-edge Phi inputs. -/
def isSupportedZeroType : ValueType → Bool
  | ⟨.float32, 1⟩ | ⟨.float32, 2⟩ | ⟨.float32, 3⟩ | ⟨.float32, 4⟩
  | ⟨.int32, 1⟩ | ⟨.uint32, 1⟩ | ⟨.bool, 1⟩ => true
  | _ => false

/-- Check duplicate-freeness without `Mathlib`. -/
def listNodupNatB : List Nat → Bool
  | [] => true
  | x :: xs => !xs.contains x && listNodupNatB xs

/-- Substitute operand IDs using `phiMap`. -/
def substValId (phiMap : List (Nat × Nat)) (id : Nat) : Nat :=
  match phiMap.find? (fun e => e.1 == id) with
  | some (_, p) => p
  | none => id

def substPayload (phiMap : List (Nat × Nat)) (p : IrPayload) : IrPayload :=
  let s := substValId phiMap
  let so := Option.map s
  match p with
  | .loadConstFloat idx r => .loadConstFloat idx (so r)
  | .loadScratch sid idx => .loadScratch sid (s idx)
  | .storeScratch sid idx val m => .storeScratch sid (s idx) (s val) m
  | .unaryOp op x => .unaryOp op (s x)
  | .binaryOp op l r => .binaryOp op (s l) (s r)
  | .ternaryOp op a b c => .ternaryOp op (s a) (s b) (s c)
  | .swizzle src l0 l1 l2 l3 ol => .swizzle (s src) l0 l1 l2 l3 ol
  | .extractLane src l => .extractLane (s src) l
  | .constructVec e0 e1 e2 e3 cnt =>
    .constructVec
      (if 0 < cnt then s e0 else e0)
      (if 1 < cnt then s e1 else e1)
      (if 2 < cnt then s e2 else e2)
      (if 3 < cnt then s e3 else e3)
      cnt
  | .writeMaskMerge b val m => .writeMaskMerge (s b) (s val) m
  | .sampleTex sid k c bias dx dy proj fl allow bd =>
    .sampleTex sid k (s c) (so bias) (so dx) (so dy) proj fl allow (so bd)
  | .discard c => .discard (so c)
  | .storeOutput oid val => .storeOutput oid (s val)
  | other => other

/-- Rewrite existing Phi incoming edges on split of `(condBb, thenBb) -> (joinBb, then1Bb)`. -/
def remapExistingPhi (condBb thenBb eBb joinBb then1Bb : Nat) (phiMap : List (Nat × Nat))
    (blockId : Nat) (inst : IrInst) : IrInst :=
  match inst.payload with
  | .phi inc =>
    let inc' := inc.map fun (pred, val) =>
      if pred == thenBb then (then1Bb, substValId phiMap val)
      else if blockId == eBb && pred == condBb then (joinBb, val)
      else (pred, val)
    { inst with payload := .phi inc' }
  | _ => inst

/-- True iff `v` is live and non-void in `m`. -/
def isLiveNonVoid (m : IrModule) (v : Nat) : Bool :=
  match m.insts[v]? with
  | some inst => !inst.dead && inst.ty.scalar != .void
  | none => false

/-- True iff `v` is used in `tail` or in a `(thenBb, v)` Phi edge of `mergeBb`. -/
def isUsedOutsideHead (m : IrModule) (thenBb : Nat) (tail : List Nat) (mergeBb : Nat)
    (v : Nat) : Bool :=
  let inTail := tail.any fun tid =>
    match m.insts[tid]? with
    | some inst => !inst.dead && (instNonPhiUses inst.payload).contains v
    | none => false
  let inMergePhi :=
    match m.blocks[mergeBb]? with
    | none => false
    | some mbb =>
      mbb.insts.any fun mid =>
        match m.insts[mid]? with
        | some inst =>
          if inst.dead then false
          else match inst.payload with
            | .phi inc => inc.any fun (p, x) => p == thenBb && x == v
            | _ => false
        | none => false
  inTail || inMergePhi

/-- Check that `inst` is a live `.phi`. -/
def isLivePhiInst (m : IrModule) (idx : Nat) : Bool :=
  match m.insts[idx]? with
  | some inst =>
    if inst.dead then false
    else match inst.payload with | .phi _ => true | _ => false
  | none => false

/-- Check that no live instruction in `xs` references a later or dead element of `head`. -/
def checkNoFwdHeadRead (m : IrModule) (head : List Nat) : List Nat → List Nat → Bool
  | _, [] => true
  | defs, x :: xs =>
    let (ok, defs') :=
      match m.insts[x]? with
      | some inst =>
        if inst.dead then (true, defs)
        else
          ((instNonPhiUses inst.payload).all (fun u =>
              u < m.insts.size && (!head.contains u || defs.contains u)),
           x :: defs)
      | none => (true, defs)
    ok && checkNoFwdHeadRead m head defs' xs

/-- Complete precondition predicate for `splitOneCondBlock`. -/
def wfSplitCondStep (m : IrModule) (condBb thenBb cutPos : Nat) : Bool :=
  let nBlk := m.blocks.size
  let nInst := m.insts.size
  if nBlk == 0 || condBb ≥ nBlk || thenBb ≥ nBlk || thenBb == 0 || condBb == thenBb then false
  else
    match m.blocks[condBb]?, m.blocks[thenBb]? with
    | some cbb, some tbb =>
      match cbb.term, tbb.term with
      | .condBr cond tBb eBb, .br mergeBb =>
        let basicOk :=
          tBb == thenBb && eBb != thenBb && eBb != 0 && eBb != condBb && eBb < nBlk &&
          mergeBb < nBlk && mergeBb != 0 && mergeBb != thenBb && mergeBb != condBb &&
          cond < nInst &&
          (match m.insts[cond]? with | some ci => !ci.dead | none => false) &&
          0 < cutPos && cutPos < tbb.insts.length &&
          !(tbb.insts.contains cond) &&
          listNodupNatB tbb.insts
        if !basicOk then false
        else
          let head := tbb.insts.take cutPos
          let tail := tbb.insts.drop cutPos
          let noBackToZero := (List.range nBlk).all fun b =>
            match m.blocks[b]? with
            | some bb => !(irTermSuccs bb.term).contains 0
            | none => false
          let entryNoPhi :=
            match m.blocks[0]? with
            | some b0 => b0.insts.all fun idx => !isLivePhiInst m idx
            | none => false
          let uniquePred := (List.range nBlk).all fun b =>
            match m.blocks[b]? with
            | some bb => !(irTermSuccs bb.term).contains thenBb || b == condBb
            | none => false
          let allInstResOk := (List.range nInst).all fun i =>
            match m.insts[i]? with
            | some inst => inst.dead || inst.result == i
            | none => false
          let thenPureOk := tbb.insts.all fun id =>
            id < nInst &&
            (match m.insts[id]? with
             | some inst => inst.dead || (inst.result == id && isPureSplittablePayload inst.payload)
             | none => false)
          let headUnique := (List.range nBlk).all fun b =>
            if b == thenBb then true
            else match m.blocks[b]? with
              | some bb => bb.insts.all fun id => !head.contains id
              | none => false
          let tailUnique := (List.range nBlk).all fun b =>
            if b == thenBb then true
            else match m.blocks[b]? with
              | some bb => bb.insts.all fun id => !tail.contains id
              | none => false
          let succsInBounds := (List.range nBlk).all fun b =>
            match m.blocks[b]? with
            | some bb => (irTermSuccs bb.term).all fun s => s < nBlk
            | none => false
          let headLocalityOk := (List.range nBlk).all fun b =>
            if b == thenBb then true
            else match m.blocks[b]? with
              | none => false
              | some bb =>
                (irTermReads bb.term).all (fun u => !head.contains u) &&
                bb.insts.all fun id =>
                  match m.insts[id]? with
                  | none => false
                  | some inst =>
                    if inst.dead then true
                    else match inst.payload with
                      | .phi inc =>
                        inc.all fun (p, u) => !head.contains u || (b == mergeBb && p == thenBb)
                      | pay => (instNonPhiUses pay).all fun u => !head.contains u
          let exported := head.filter fun v => isLiveNonVoid m v && isUsedOutsideHead m thenBb tail mergeBb v
          let zeroTysOk := exported.all fun v =>
            match m.insts[v]? with
            | some inst => isSupportedZeroType inst.ty
            | none => false
          let phiResUnique := (List.range nBlk).all fun b =>
            match m.blocks[b]? with
            | none => false
            | some bb =>
              bb.insts.all fun id =>
                match m.insts[id]? with
                | none => false
                | some inst =>
                  if inst.dead then true
                  else match inst.payload with
                    | .phi _ =>
                      (List.range nBlk).all fun b2 =>
                        match m.blocks[b2]? with
                        | none => false
                        | some bb2 => b2 == b || !bb2.insts.contains id
                    | _ => true
          let noDeadHeadInTail := tail.all fun tid =>
            match m.insts[tid]? with
            | some inst => inst.dead || (instNonPhiUses inst.payload).all fun u =>
                !head.contains u || isLiveNonVoid m u
            | none => false
          let noDeadHeadInMergePhi :=
            match m.blocks[mergeBb]? with
            | none => false
            | some mbb =>
              mbb.insts.all fun id =>
                match m.insts[id]? with
                | none => false
                | some inst =>
                  if inst.dead then true
                  else match inst.payload with
                    | .phi inc =>
                      inc.all fun (p, u) => !(p == thenBb && head.contains u) || isLiveNonVoid m u
                    | _ => true
          let tailReadsInBounds := tail.all fun tid =>
            match m.insts[tid]? with
            | some inst => inst.dead || (instNonPhiUses inst.payload).all fun u => u < nInst
            | none => false
          let blockInstsInBounds := (List.range nBlk).all fun b =>
            match m.blocks[b]? with
            | none => false
            | some bb => bb.insts.all fun id => id < nInst
          let termCondsInBounds := (List.range nBlk).all fun b =>
            match m.blocks[b]? with
            | none => false
            | some bb => (irTermReads bb.term).all fun c => c < nInst
          let phiReadsInBounds := (List.range nBlk).all fun b =>
            match m.blocks[b]? with
            | none => false
            | some bb =>
              bb.insts.all fun id =>
                match m.insts[id]? with
                | none => false
                | some inst =>
                  if inst.dead then true
                  else match inst.payload with
                    | .phi inc => inc.all fun (p, u) => p < nBlk && u < nInst
                    | pay => (instNonPhiUses pay).all fun u => u < nInst
          let headNoFwd := checkNoFwdHeadRead m head [] head
          noBackToZero && entryNoPhi && uniquePred && allInstResOk && thenPureOk &&
            headUnique && tailUnique && succsInBounds && headLocalityOk && zeroTysOk &&
            phiResUnique && noDeadHeadInTail && noDeadHeadInMergePhi && tailReadsInBounds &&
            blockInstsInBounds && termCondsInBounds && phiReadsInBounds && headNoFwd
      | _, _ => false
    | _, _ => false

/-- State for deterministic zero-constant + join-Phi emission. -/
private structure SplitEmitAcc where
  insts : Array IrInst
  zeroPrependIds : List Nat
  zeroCache : List (ValueType × Nat)
  phiMap : List (Nat × Nat)
  joinPhiIds : List Nat

private def emitZeroCached (acc : SplitEmitAcc) (ty : ValueType) : Option (SplitEmitAcc × Nat) :=
  match acc.zeroCache.find? (fun e => e.1 == ty) with
  | some (_, zid) => some (acc, zid)
  | none =>
    let pushInst (a : SplitEmitAcc) (t : ValueType) (p : IrPayload) : SplitEmitAcc × Nat :=
      let id := a.insts.size
      let inst : IrInst := { result := id, ty := t, dead := false, payload := p }
      ({ a with insts := a.insts.push inst, zeroPrependIds := a.zeroPrependIds ++ [id] }, id)
    match ty with
    | ⟨.float32, 1⟩ =>
      let (a1, z) := pushInst acc ty (.constFloat bitsZeroF32)
      some ({ a1 with zeroCache := (ty, z) :: a1.zeroCache }, z)
    | ⟨.float32, 4⟩ =>
      let (a1, z) := pushInst acc ty (.constFloat4 bitsZeroF32 bitsZeroF32 bitsZeroF32 bitsZeroF32)
      some ({ a1 with zeroCache := (ty, z) :: a1.zeroCache }, z)
    | ⟨.int32, 1⟩ =>
      let (a1, z) := pushInst acc ty (.constInt 0)
      some ({ a1 with zeroCache := (ty, z) :: a1.zeroCache }, z)
    | ⟨.uint32, 1⟩ =>
      let (a1, z) := pushInst acc ty (.constUInt 0)
      some ({ a1 with zeroCache := (ty, z) :: a1.zeroCache }, z)
    | ⟨.bool, 1⟩ =>
      let (a1, z) := pushInst acc ty (.constBool false)
      some ({ a1 with zeroCache := (ty, z) :: a1.zeroCache }, z)
    | ⟨.float32, 2⟩ =>
      let (a1, zs) :=
        match acc.zeroCache.find? (fun e => e.1 == ⟨.float32, 1⟩) with
        | some (_, z0) => (acc, z0)
        | none =>
          let (a0, z0) := pushInst acc ⟨.float32, 1⟩ (.constFloat bitsZeroF32)
          ({ a0 with zeroCache := (⟨.float32, 1⟩, z0) :: a0.zeroCache }, z0)
      let (a2, zv) := pushInst a1 ty (.constructVec zs zs 0 0 2)
      some ({ a2 with zeroCache := (ty, zv) :: a2.zeroCache }, zv)
    | ⟨.float32, 3⟩ =>
      let (a1, zs) :=
        match acc.zeroCache.find? (fun e => e.1 == ⟨.float32, 1⟩) with
        | some (_, z0) => (acc, z0)
        | none =>
          let (a0, z0) := pushInst acc ⟨.float32, 1⟩ (.constFloat bitsZeroF32)
          ({ a0 with zeroCache := (⟨.float32, 1⟩, z0) :: a0.zeroCache }, z0)
      let (a2, zv) := pushInst a1 ty (.constructVec zs zs zs 0 3)
      some ({ a2 with zeroCache := (ty, zv) :: a2.zeroCache }, zv)
    | _ => none

private def buildJoinPhis (condBb thenBb : Nat) :
    List Nat → SplitEmitAcc → Option SplitEmitAcc
  | [], acc => some acc
  | v :: rest, acc =>
    match acc.insts[v]? with
    | none => none
    | some vi =>
      match emitZeroCached acc vi.ty with
      | none => none
      | some (acc1, zId) =>
        let phiId := acc1.insts.size
        let phiInst : IrInst := {
          result := phiId, ty := vi.ty, dead := false
          payload := .phi [(thenBb, v), (condBb, zId)]
        }
        let acc2 : SplitEmitAcc := {
          acc1 with
          insts := acc1.insts.push phiInst
          phiMap := acc1.phiMap ++ [(v, phiId)]
          joinPhiIds := acc1.joinPhiIds ++ [phiId]
        }
        buildJoinPhis condBb thenBb rest acc2

private def rewriteExistingInsts (oldBlocks : Array IrBlock) (condBb thenBb eBb joinBb then1Bb : Nat)
    (tail : List Nat) (phiMap : List (Nat × Nat)) (insts : Array IrInst) : Array IrInst :=
  let afterTail := tail.foldl (fun arr tid =>
    match arr[tid]? with
    | none => arr
    | some inst =>
      if inst.dead then arr
      else arr.setIfInBounds tid { inst with payload := substPayload phiMap inst.payload }) insts
  (List.range oldBlocks.size).foldl (fun arr b =>
    match oldBlocks[b]? with
    | none => arr
    | some bb =>
      bb.insts.foldl (fun a id =>
        match a[id]? with
        | none => a
        | some inst =>
          if inst.dead then a
          else match inst.payload with
            | .phi _ =>
              a.setIfInBounds id (remapExistingPhi condBb thenBb eBb joinBb then1Bb phiMap b inst)
            | _ => a) arr) afterTail

/-- Exact deterministic single-step conditional-block split matching C++
    `applySplitOneCondBlock`. -/
def splitOneCondBlock (m : IrModule) (condBb thenBb cutPos : Nat) : Option IrModule :=
  if !wfSplitCondStep m condBb thenBb cutPos then none
  else
    match m.blocks[condBb]?, m.blocks[thenBb]? with
    | some cbb, some tbb =>
      match cbb.term, tbb.term with
      | .condBr cond _ eBb, .br mergeBb =>
        let head := tbb.insts.take cutPos
        let tail := tbb.insts.drop cutPos
        let exported := head.filter fun v => isLiveNonVoid m v && isUsedOutsideHead m thenBb tail mergeBb v
        let joinBb := m.blocks.size
        let then1Bb := m.blocks.size + 1
        let acc0 : SplitEmitAcc := {
          insts := m.insts, zeroPrependIds := [], zeroCache := [], phiMap := [], joinPhiIds := []
        }
        match buildJoinPhis condBb thenBb exported acc0 with
        | none => none
        | some acc =>
          let insts' := rewriteExistingInsts m.blocks condBb thenBb eBb joinBb then1Bb tail acc.phiMap acc.insts
          let b0 := m.blocks[0]!
          let blocks1 := m.blocks.setIfInBounds 0 { b0 with insts := acc.zeroPrependIds ++ b0.insts }
          let cbb' := blocks1[condBb]!
          let blocks2 := blocks1.setIfInBounds condBb { cbb' with term := .condBr cond thenBb joinBb }
          let blocks3 := blocks2.setIfInBounds thenBb { id := thenBb, insts := head, term := .br joinBb }
          let joinBlock : IrBlock := { id := joinBb, insts := acc.joinPhiIds, term := .condBr cond then1Bb eBb }
          let then1Block : IrBlock := { id := then1Bb, insts := tail, term := .br mergeBb }
          some { m with insts := insts', blocks := (blocks3.push joinBlock).push then1Block }
      | _, _ => none
    | _, _ => none

/-- Iteratively apply a list of `(condBb, thenBb, cutPos)` split steps. -/
def applySplitSteps (m : IrModule) : List (Nat × Nat × Nat) → Option IrModule
  | [] => some m
  | (c, t, p) :: rest => do
    let m' ← splitOneCondBlock m c t p
    applySplitSteps m' rest

/-- Exact structural verification gate for Pass 5 (`splitHeavyCondBlocks`). -/
def checkSplitCondSteps (pre post : IrModule) (steps : List (Nat × Nat × Nat)) : Bool :=
  match applySplitSteps pre steps with
  | some m' => decide (m' = post)
  | none => false

-- ============================================================================
-- Helper Lemmas
-- ============================================================================

private theorem evalIrBlock_append (O : ExtOracle) (mm : MathMode) (m : IrModule) (env : RuntimeEnv)
    (prevBb : Nat) (st : IrExecState) (xs ys : List Nat) :
    evalIrBlock O mm m env prevBb st (xs ++ ys) =
      evalIrBlock O mm m env prevBb (evalIrBlock O mm m env prevBb st xs) ys := by
  simp [evalIrBlock, List.foldl_append]

private theorem getElem?_push_lt {α : Type} (arr : Array α) (x : α) (i : Nat) (hi : i < arr.size) :
    (arr.push x)[i]? = arr[i]? := by
  simp [Array.getElem?_push, Nat.ne_of_lt hi]

private theorem getElem?_setIfInBounds_eq {α : Type} (arr : Array α) (i : Nat) (x : α)
    (hi : i < arr.size) : (arr.setIfInBounds i x)[i]? = some x := by
  simp [hi]

private theorem getElem?_setIfInBounds_ne {α : Type} (arr : Array α) (i j : Nat) (x : α)
    (hne : j ≠ i) : (arr.setIfInBounds i x)[j]? = arr[j]? := by
  simp [Ne.symm hne]

private theorem listNodupNatB_sound : ∀ {xs : List Nat}, listNodupNatB xs = true → xs.Nodup
  | [], _ => List.nodup_nil
  | x :: xs, h => by
    simp only [listNodupNatB, Bool.and_eq_true, Bool.not_eq_true', List.contains_eq_mem] at h
    exact List.nodup_cons.mpr ⟨by simpa using h.1, listNodupNatB_sound h.2⟩

private theorem find?_pair_eq_some_of_nodup {xs : List (Nat × Nat)} {a b : Nat}
    (hnd : (xs.map Prod.fst).Nodup) (hm : (a, b) ∈ xs) :
    xs.find? (fun e => e.1 == a) = some (a, b) := by
  induction xs with
  | nil => cases hm
  | cons x rest ih =>
    simp only [List.map_cons, List.nodup_cons] at hnd
    rcases List.mem_cons.mp hm with rfl | hm'
    · simp [List.find?]
    · have hne : x.1 ≠ a := fun heq => by
        subst heq; exact hnd.1 (List.mem_map.mpr ⟨(x.1, b), hm', rfl⟩)
      simp [List.find?, beq_false_of_ne hne, ih hnd.2 hm']

private theorem lt_of_getElem?_eq_some {α : Type} {arr : Array α} {i : Nat} {x : α}
    (h : arr[i]? = some x) : i < arr.size :=
  (Array.getElem?_eq_some_iff.mp h).1

private theorem substValId_of_not_in {phiMap : List (Nat × Nat)} {u : Nat}
    (h : u ∉ phiMap.map Prod.fst) : substValId phiMap u = u := by
  unfold substValId
  cases hf : phiMap.find? (fun e => e.1 == u) with
  | none => rfl
  | some pr =>
    have hbeq : (pr.1 == u) = true := (List.find?_eq_some_iff_append.mp hf).1
    have heq : pr.1 = u := eq_of_beq hbeq
    exact absurd (List.mem_map.mpr ⟨pr, List.mem_of_find?_eq_some hf, heq⟩) h

private theorem substValId_of_mem {phiMap : List (Nat × Nat)} {v p : Nat}
    (hnd : (phiMap.map Prod.fst).Nodup) (hm : (v, p) ∈ phiMap) : substValId phiMap v = p := by
  unfold substValId; rw [find?_pair_eq_some_of_nodup hnd hm]

private theorem evalIrInstNonPhi_subst_ok (O : ExtOracle) (mm : MathMode)
    (cfg : IrModuleCfg) (ty1 ty2 : Nat → Option ValueType)
    (phiMap : List (Nat × Nat)) (env : RuntimeEnv)
    (st1 st2 : IrExecState) (inst : IrInst) (Q : Nat → Prop)
    (hSc : st2.scratches = st1.scratches)
    (hOut : st2.outputs = st1.outputs)
    (hDisc : st2.discarded = st1.discarded)
    (hVal : ∀ u ∈ instNonPhiUses inst.payload, st2.vals (substValId phiMap u) = st1.vals u)
    (hTy : ∀ u ∈ instNonPhiUses inst.payload, ty2 (substValId phiMap u) = ty1 u)
    (hKeep : ∀ id, Q id → st2.vals id = st1.vals id)
    (hPhiOk : ∀ pr ∈ phiMap, pr.1 ≠ inst.result ∧ pr.2 ≠ inst.result)
    (hPhiKeep : ∀ pr ∈ phiMap, st2.vals pr.2 = st1.vals pr.1) :
    let r1 := evalIrInstNonPhi O mm cfg ty1 env st1 inst
    let r2 := evalIrInstNonPhi O mm cfg ty2 env st2 { inst with payload := substPayload phiMap inst.payload }
    r2.scratches = r1.scratches ∧ r2.outputs = r1.outputs ∧ r2.discarded = r1.discarded ∧
    (∀ id, Q id → r2.vals id = r1.vals id) ∧
    (∀ pr ∈ phiMap, r2.vals pr.2 = r1.vals pr.1) ∧
    (isPureSplittablePayload inst.payload = true → r2.vals inst.result = r1.vals inst.result) := by
  rcases inst with ⟨res, ty, dead, pay⟩
  simp only [instNonPhiUses] at hVal hTy
  have hS : ∀ u ∈ instNonPhiUses pay,
      (match (ty2 (substValId phiMap u)).map ValueType.scalar with
       | some .float16 => (st2.vals (substValId phiMap u)).map (toF32 O)
       | _ => st2.vals (substValId phiMap u)) =
      (match (ty1 u).map ValueType.scalar with
       | some .float16 => (st1.vals u).map (toF32 O)
       | _ => st1.vals u) := by
    intro u hu; rw [hVal u hu, hTy u hu]
  have hF16Eq : ∀ u ∈ instNonPhiUses pay,
      (match (ty2 (substValId phiMap u)).map ValueType.scalar with
       | some .float32 => (st2.vals (substValId phiMap u)).map (toF16 O)
       | _ => st2.vals (substValId phiMap u)) =
      (match (ty1 u).map ValueType.scalar with
       | some .float32 => (st1.vals u).map (toF16 O)
       | _ => st1.vals u) := by
    intro u hu; rw [hVal u hu, hTy u hu]
  have hOptS : ∀ (x : Option Nat), (∀ u, x = some u → u ∈ instNonPhiUses pay) →
      Option.map (fun e => match (ty2 e).map ValueType.scalar with
        | some .float16 => (st2.vals e).map (toF32 O) | _ => st2.vals e)
        (Option.map (substValId phiMap) x) =
      Option.map (fun e => match (ty1 e).map ValueType.scalar with
        | some .float16 => (st1.vals e).map (toF32 O) | _ => st1.vals e) x := by
    intro x hx; cases x with | none => rfl | some u => simp only [Option.map_some, hS u (hx u rfl)]
  have hSet : ∀ (v : VecVal),
      (∀ id, Q id → setVal st2.vals res v id = setVal st1.vals res v id) ∧
      (∀ pr ∈ phiMap, setVal st2.vals res v pr.2 = setVal st1.vals res v pr.1) ∧
      (isPureSplittablePayload pay = true → setVal st2.vals res v res = setVal st1.vals res v res) := fun v =>
    ⟨fun id hq => by by_cases he : id = res <;> simp [setVal, he, hKeep id hq],
     fun pr hpr => by have ⟨h1, h2⟩ := hPhiOk pr hpr; simp [setVal, h1, h2, hPhiKeep pr hpr],
     fun _ => by simp [setVal]⟩
  have hMatchEq : ∀ (x : Option VecVal),
      (match x with | some outV => { st2 with vals := setVal st2.vals res outV } | none => st2).scratches =
      (match x with | some outV => { st1 with vals := setVal st1.vals res outV } | none => st1).scratches ∧
      (match x with | some outV => { st2 with vals := setVal st2.vals res outV } | none => st2).outputs =
      (match x with | some outV => { st1 with vals := setVal st1.vals res outV } | none => st1).outputs ∧
      (match x with | some outV => { st2 with vals := setVal st2.vals res outV } | none => st2).discarded =
      (match x with | some outV => { st1 with vals := setVal st1.vals res outV } | none => st1).discarded ∧
      (∀ id, Q id →
        (match x with | some outV => { st2 with vals := setVal st2.vals res outV } | none => st2).vals id =
        (match x with | some outV => { st1 with vals := setVal st1.vals res outV } | none => st1).vals id) ∧
      (∀ pr ∈ phiMap,
        (match x with | some outV => { st2 with vals := setVal st2.vals res outV } | none => st2).vals pr.2 =
        (match x with | some outV => { st1 with vals := setVal st1.vals res outV } | none => st1).vals pr.1) ∧
      (∀ w, x = some w →
        (match x with | some outV => { st2 with vals := setVal st2.vals res outV } | none => st2).vals res =
        (match x with | some outV => { st1 with vals := setVal st1.vals res outV } | none => st1).vals res) := by
    intro x; cases x with
    | none => exact ⟨hSc, hOut, hDisc, hKeep, hPhiKeep, fun _ h => by cases h⟩
    | some w => exact ⟨hSc, hOut, hDisc, (hSet w).1, (hSet w).2.1, fun _ _ => by simp [setVal]⟩
  cases pay with
  | constFloat _ | constFloat4 _ _ _ _ =>
    unfold evalIrInstNonPhi substPayload; dsimp only
    cases (ty.scalar == .float16) <;> simp only [Bool.false_eq_true, ↓reduceIte] <;>
      exact ⟨hSc, hOut, hDisc, hSet _⟩
  | constInt _ | constUInt _ | constBool _
  | loadInput _ | loadConstInt _ | loadConstBool _
  | loadFunctionConstant _ | loadVertexStream _ _ _ _ _ =>
    unfold evalIrInstNonPhi substPayload; dsimp only
    exact ⟨hSc, hOut, hDisc, hSet _⟩
  | loadRuntimeUniform _ field _ =>
    unfold evalIrInstNonPhi substPayload; dsimp only
    cases field <;> exact ⟨hSc, hOut, hDisc, hSet _⟩
  | phi _ =>
    unfold evalIrInstNonPhi substPayload; dsimp only
    exact ⟨hSc, hOut, hDisc, hKeep, hPhiKeep, fun h => by simp [isPureSplittablePayload] at h⟩
  | loadConstFloat idx r =>
    cases r with
    | none =>
      simp only [evalIrInstNonPhi, substPayload, Option.map_none]
      by_cases hw : (!cfg.hasRuntimeConstWrites) = true
      · simp only [hw, ↓reduceIte]
        cases hld : lookupDefFloat cfg.defFloats idx <;> exact ⟨hSc, hOut, hDisc, hSet _⟩
      · simp only [hw, Bool.false_eq_true, ↓reduceIte]
        exact ⟨hSc, hOut, hDisc, hSet _⟩
    | some rv =>
      have hv := hVal rv (by simp)
      simp only [evalIrInstNonPhi, substPayload, Option.map_some, hv]
      cases (st1.vals rv).getD 0 .vUndef with
      | vI32 rw =>
        by_cases hw : (!cfg.hasRuntimeConstWrites) = true <;>
          simp only [hw, ↓reduceIte, Bool.false_eq_true] <;> exact ⟨hSc, hOut, hDisc, hSet _⟩
      | _ => exact ⟨hSc, hOut, hDisc, hSet _⟩
  | loadScratch sid idx =>
    have hv := hVal idx (by simp)
    simp only [evalIrInstNonPhi, substPayload, hv, hSc]
    cases (st1.vals idx).getD 0 .vUndef <;> exact ⟨rfl, hOut, hDisc, hSet _⟩
  | storeScratch sid idx val msk =>
    have hi := hVal idx (by simp)
    have hv := hVal val (by simp)
    have ht := hTy val (by simp)
    simp only [evalIrInstNonPhi, substPayload, hi, hv, ht, hSc]
    by_cases hm : (msk == 0) = true
    · simp only [hm, ↓reduceIte]
      exact ⟨hSc, hOut, hDisc, hKeep, hPhiKeep, fun h => by simp [isPureSplittablePayload] at h⟩
    · simp only [hm, Bool.false_eq_true, ↓reduceIte]
      cases (st1.vals idx).getD 0 .vUndef with
      | vI32 iw =>
        by_cases hm2 : (msk == 0xf) = true <;>
          simp only [hm2, ↓reduceIte, Bool.false_eq_true] <;>
          exact ⟨trivial, hOut, hDisc, hKeep, hPhiKeep, fun h => by simp [isPureSplittablePayload] at h⟩
      | _ =>
        dsimp only
        exact ⟨hSc, hOut, hDisc, hKeep, hPhiKeep, fun h => by simp [isPureSplittablePayload] at h⟩
  | unaryOp op x =>
    have hv := hVal x (by simp)
    have ht := hTy x (by simp)
    simp only [evalIrInstNonPhi, substPayload, hv, ht]
    exact ⟨hSc, hOut, hDisc, hSet _⟩
  | binaryOp op l r =>
    have hlv := hVal l (by simp)
    have hlt := hTy l (by simp)
    have hrv := hVal r (by simp)
    have hrt := hTy r (by simp)
    unfold evalIrInstNonPhi substPayload; dsimp only
    cases op <;> simp only [hlv, hlt, hrv, hrt] <;> exact ⟨hSc, hOut, hDisc, hSet _⟩
  | ternaryOp op a b c =>
    have hav := hVal a (by simp)
    have hat := hTy a (by simp)
    have hbv := hVal b (by simp)
    have hbt := hTy b (by simp)
    have hcv := hVal c (by simp)
    have hct := hTy c (by simp)
    unfold evalIrInstNonPhi substPayload; dsimp only
    cases op <;> simp only [hav, hat, hbv, hbt, hcv, hct]
    all_goals try exact ⟨hSc, hOut, hDisc, hSet _⟩
    · by_cases hlen : (st1.vals a).length == 1
      · simp only [hlen, ↓reduceIte]
        cases (st1.vals a).getD 0 .vUndef <;> exact ⟨hSc, hOut, hDisc, hSet _⟩
      · simp only [hlen, Bool.false_eq_true, ↓reduceIte]; exact ⟨hSc, hOut, hDisc, hSet _⟩
  | swizzle src l0 l1 l2 l3 ol =>
    have hv := hVal src (by simp)
    have ht := hTy src (by simp)
    have hopt : ∀ (c : Prop) [Decidable c] (a b : List SVal),
        (if c then some a else some b) = some (if c then a else b) := by
      intros; split <;> rfl
    simp only [evalIrInstNonPhi, substPayload, hv, ht, hopt]
    exact ⟨hSc, hOut, hDisc, hSet _⟩
  | extractLane src l =>
    have hv := hVal src (by simp)
    have ht := hTy src (by simp)
    simp only [evalIrInstNonPhi, substPayload, hv, ht]
    exact ⟨hSc, hOut, hDisc, hSet _⟩
  | constructVec e0 e1 e2 e3 cnt =>
    cases hF16 : (ty.scalar == .float16)
    · have hTake :
          List.map (fun e => (match (ty2 e).map ValueType.scalar with
              | some .float16 => (st2.vals e).map (toF32 O) | _ => st2.vals e).getD 0 .vUndef)
            (List.take cnt [if 0 < cnt then substValId phiMap e0 else e0,
                            if 1 < cnt then substValId phiMap e1 else e1,
                            if 2 < cnt then substValId phiMap e2 else e2,
                            if 3 < cnt then substValId phiMap e3 else e3]) =
          List.map (fun e => (match (ty1 e).map ValueType.scalar with
              | some .float16 => (st1.vals e).map (toF32 O) | _ => st1.vals e).getD 0 .vUndef)
            (List.take cnt [e0, e1, e2, e3]) := by
        match cnt with
        | 0 => rfl
        | 1 => simp [hS e0 (by simp [instNonPhiUses])]
        | 2 => simp [hS e0 (by simp [instNonPhiUses]), hS e1 (by simp [instNonPhiUses])]
        | 3 => simp [hS e0 (by simp [instNonPhiUses]), hS e1 (by simp [instNonPhiUses]),
                     hS e2 (by simp [instNonPhiUses])]
        | n + 4 => simp [hS e0 (by simp [instNonPhiUses]), hS e1 (by simp [instNonPhiUses]),
                         hS e2 (by simp [instNonPhiUses]), hS e3 (by simp [instNonPhiUses])]
      unfold evalIrInstNonPhi substPayload; dsimp only
      simp only [hF16, Bool.false_eq_true, ↓reduceIte]
      refine ⟨hSc, hOut, hDisc, ?_⟩
      exact hTake ▸ hSet _
    · have hTake16 :
          List.map (fun e => (st2.vals e).getD 0 .vUndef)
            (List.take cnt [if 0 < cnt then substValId phiMap e0 else e0,
                            if 1 < cnt then substValId phiMap e1 else e1,
                            if 2 < cnt then substValId phiMap e2 else e2,
                            if 3 < cnt then substValId phiMap e3 else e3]) =
          List.map (fun e => (st1.vals e).getD 0 .vUndef)
            (List.take cnt [e0, e1, e2, e3]) := by
        match cnt with
        | 0 => rfl
        | 1 => simp [hVal e0 (by simp)]
        | 2 => simp [hVal e0 (by simp), hVal e1 (by simp)]
        | 3 => simp [hVal e0 (by simp), hVal e1 (by simp), hVal e2 (by simp)]
        | n + 4 => simp [hVal e0 (by simp), hVal e1 (by simp), hVal e2 (by simp),
                         hVal e3 (by simp)]
      unfold evalIrInstNonPhi substPayload; dsimp only
      simp only [hF16, ↓reduceIte]
      refine ⟨hSc, hOut, hDisc, ?_⟩
      exact hTake16 ▸ hSet _
  | writeMaskMerge b val msk =>
    have hbv := hVal b (by simp)
    have hbt := hTy b (by simp)
    have hvv := hVal val (by simp)
    have hvt := hTy val (by simp)
    simp only [evalIrInstNonPhi, substPayload, hbv, hbt, hvv, hvt]
    exact ⟨hSc, hOut, hDisc, hSet _⟩
  | sampleTex sid k c bias dx dy proj fl allow bd =>
    have hcv := hVal c (by simp)
    have hct := hTy c (by simp)
    cases bias with
    | none =>
      cases dx with
      | none =>
        cases dy with
        | none =>
          simp only [evalIrInstNonPhi, substPayload, Option.map_none, hcv, hct]
          exact ⟨hSc, hOut, hDisc, hSet _⟩
        | some vdy =>
          simp only [evalIrInstNonPhi, substPayload, Option.map_none, Option.map_some, hcv, hct,
            hVal vdy (by simp), hTy vdy (by simp)]
          exact ⟨hSc, hOut, hDisc, hSet _⟩
      | some vdx =>
        cases dy with
        | none =>
          simp only [evalIrInstNonPhi, substPayload, Option.map_none, Option.map_some, hcv, hct,
            hVal vdx (by simp), hTy vdx (by simp)]
          exact ⟨hSc, hOut, hDisc, hSet _⟩
        | some vdy =>
          simp only [evalIrInstNonPhi, substPayload, Option.map_none, Option.map_some, hcv, hct,
            hVal vdx (by simp), hTy vdx (by simp),
            hVal vdy (by simp), hTy vdy (by simp)]
          exact ⟨hSc, hOut, hDisc, hSet _⟩
    | some vb =>
      cases dx with
      | none =>
        cases dy with
        | none =>
          simp only [evalIrInstNonPhi, substPayload, Option.map_none, Option.map_some, hcv, hct,
            hVal vb (by simp), hTy vb (by simp)]
          exact ⟨hSc, hOut, hDisc, hSet _⟩
        | some vdy =>
          simp only [evalIrInstNonPhi, substPayload, Option.map_none, Option.map_some, hcv, hct,
            hVal vb (by simp), hTy vb (by simp),
            hVal vdy (by simp), hTy vdy (by simp)]
          exact ⟨hSc, hOut, hDisc, hSet _⟩
      | some vdx =>
        cases dy with
        | none =>
          simp only [evalIrInstNonPhi, substPayload, Option.map_none, Option.map_some, hcv, hct,
            hVal vb (by simp), hTy vb (by simp),
            hVal vdx (by simp), hTy vdx (by simp)]
          exact ⟨hSc, hOut, hDisc, hSet _⟩
        | some vdy =>
          simp only [evalIrInstNonPhi, substPayload, Option.map_some, hcv, hct,
            hVal vb (by simp), hTy vb (by simp),
            hVal vdx (by simp), hTy vdx (by simp),
            hVal vdy (by simp), hTy vdy (by simp)]
          exact ⟨hSc, hOut, hDisc, hSet _⟩
  | discard co =>
    cases co with
    | none =>
      simp only [evalIrInstNonPhi, substPayload, Option.map_none]
      exact ⟨hSc, hOut, trivial, hKeep, hPhiKeep, fun h => by simp [isPureSplittablePayload] at h⟩
    | some cv =>
      have hv := hVal cv (by simp)
      simp only [evalIrInstNonPhi, substPayload, Option.map_some, hv]
      cases scalarBool (st1.vals cv) 0 <;>
        exact ⟨hSc, hOut, by simp [hDisc], hKeep, hPhiKeep, fun h => by simp [isPureSplittablePayload] at h⟩
  | storeOutput oid val =>
    have hv := hVal val (by simp)
    have ht := hTy val (by simp)
    simp only [evalIrInstNonPhi, substPayload, hv, ht, hOut]
    exact ⟨hSc, trivial, hDisc, hKeep, hPhiKeep, fun h => by simp [isPureSplittablePayload] at h⟩

-- ============================================================================
-- Emission & Rewrite Invariants
-- ============================================================================

private def isZeroInitPayload : IrPayload → Bool
  | .constFloat _ | .constFloat4 .. | .constInt _ | .constUInt _
  | .constBool _ | .constructVec .. => true
  | _ => false

private def isPhiPayload : IrPayload → Bool
  | .phi _ => true
  | _ => false

private structure AccInv (nInst condBb thenBb : Nat) (oldInsts : Array IrInst)
    (acc : SplitEmitAcc) : Prop where
  size_ge : nInst ≤ acc.insts.size
  old_eq : ∀ i, i < nInst → acc.insts[i]? = oldInsts[i]?
  zero_bnd : ∀ z ∈ acc.zeroPrependIds, nInst ≤ z ∧ z < acc.insts.size
  zero_pure : ∀ z ∈ acc.zeroPrependIds,
    ∃ inst, acc.insts[z]? = some inst ∧ inst.result = z ∧ isZeroInitPayload inst.payload = true
  join_bnd : ∀ p ∈ acc.joinPhiIds, nInst ≤ p ∧ p < acc.insts.size
  map_ok : ∀ pr ∈ acc.phiMap, pr.1 < nInst ∧ nInst ≤ pr.2 ∧ pr.2 < acc.insts.size ∧
    ∃ vi zId, oldInsts[pr.1]? = some vi ∧
      acc.insts[pr.2]? = some {
        result := pr.2, ty := vi.ty, dead := false,
        payload := .phi [(thenBb, pr.1), (condBb, zId)]
      }
  join_eq : acc.joinPhiIds = acc.phiMap.map Prod.snd
  join_nd : acc.joinPhiIds.Nodup
  fst_nd : (acc.phiMap.map Prod.fst).Nodup

private theorem accInv_pushZero {nInst condBb thenBb : Nat} {oldInsts : Array IrInst}
    {acc : SplitEmitAcc} (h : AccInv nInst condBb thenBb oldInsts acc)
    (ty : ValueType) (pay : IrPayload) (hpure : isZeroInitPayload pay = true)
    (newCache : List (ValueType × Nat)) :
    let id := acc.insts.size
    let inst : IrInst := { result := id, ty := ty, dead := false, payload := pay }
    AccInv nInst condBb thenBb oldInsts {
      acc with
      insts := acc.insts.push inst
      zeroPrependIds := acc.zeroPrependIds ++ [id]
      zeroCache := newCache
    } := by
  refine ⟨by have := h.size_ge; simp; omega, ?_, ?_, ?_, ?_, ?_, h.join_eq, h.join_nd, h.fst_nd⟩
  · intro i hi; rw [getElem?_push_lt _ _ _ (by have := h.size_ge; omega)]; exact h.old_eq i hi
  · intro z hz; rcases List.mem_append.mp hz with hz' | hz'
    · have ⟨h1, h2⟩ := h.zero_bnd z hz'; exact ⟨h1, by simp; omega⟩
    · simp only [List.mem_singleton] at hz'; subst hz'; exact ⟨h.size_ge, by simp⟩
  · intro z hz; rcases List.mem_append.mp hz with hz' | hz'
    · obtain ⟨inst, hg, hr, hp⟩ := h.zero_pure z hz'
      have ⟨_, h2⟩ := h.zero_bnd z hz'
      exact ⟨inst, by rw [getElem?_push_lt _ _ _ h2]; exact hg, hr, hp⟩
    · simp only [List.mem_singleton] at hz'; subst hz'
      exact ⟨_, Array.getElem?_push_size .., rfl, hpure⟩
  · intro p hp; have ⟨h1, h2⟩ := h.join_bnd p hp; exact ⟨h1, by simp; omega⟩
  · intro pr hpr
    obtain ⟨h1, h2, h3, vi, zId, hvi, hpi⟩ := h.map_ok pr hpr
    exact ⟨h1, h2, by simp; omega, vi, zId, hvi, by rw [getElem?_push_lt _ _ _ h3]; exact hpi⟩

private theorem emitZeroCached_invariants {nInst condBb thenBb : Nat} {oldInsts : Array IrInst}
    {acc acc' : SplitEmitAcc} {ty : ValueType} {zId : Nat}
    (h : AccInv nInst condBb thenBb oldInsts acc)
    (heq : emitZeroCached acc ty = some (acc', zId)) :
    AccInv nInst condBb thenBb oldInsts acc' ∧
    acc'.phiMap = acc.phiMap ∧ acc'.joinPhiIds = acc.joinPhiIds := by
  unfold emitZeroCached at heq
  cases hfind : acc.zeroCache.find? (fun e => e.1 == ty) with
  | some p =>
    simp [hfind] at heq; rcases heq with ⟨rfl, rfl⟩
    exact ⟨h, rfl, rfl⟩
  | none =>
    simp only [hfind] at heq
    match ty with
    | ⟨.float32, 1⟩ | ⟨.float32, 4⟩ | ⟨.int32, 1⟩ | ⟨.uint32, 1⟩ | ⟨.bool, 1⟩ =>
      simp only [Option.some.injEq, Prod.mk.injEq] at heq
      rcases heq with ⟨rfl, rfl⟩
      exact ⟨accInv_pushZero h _ _ rfl _, rfl, rfl⟩
    | ⟨.float32, 2⟩ | ⟨.float32, 3⟩ =>
      cases hf0 : acc.zeroCache.find? (fun e => e.1 == ⟨.float32, 1⟩) with
      | some p0 =>
        simp only [hf0, Option.some.injEq, Prod.mk.injEq] at heq
        rcases heq with ⟨rfl, rfl⟩
        exact ⟨accInv_pushZero h _ _ rfl _, rfl, rfl⟩
      | none =>
        simp only [hf0, Option.some.injEq, Prod.mk.injEq] at heq
        rcases heq with ⟨rfl, rfl⟩
        have h1 := accInv_pushZero h ⟨.float32, 1⟩ (.constFloat bitsZeroF32) rfl
          ((⟨.float32, 1⟩, acc.insts.size) :: acc.zeroCache)
        exact ⟨accInv_pushZero h1 _ _ rfl _, rfl, rfl⟩
    | ⟨.float16, _⟩ | ⟨.float32, 0⟩ | ⟨.float32, _ + 5⟩
    | ⟨.int32, 0⟩ | ⟨.int32, _ + 2⟩ | ⟨.uint32, 0⟩ | ⟨.uint32, _ + 2⟩
    | ⟨.bool, 0⟩ | ⟨.bool, _ + 2⟩ | ⟨.void, _⟩ =>
      simp at heq

private theorem buildJoinPhis_invariants {nInst condBb thenBb : Nat} {oldInsts : Array IrInst} :
    ∀ (rest : List Nat) (acc acc' : SplitEmitAcc),
      AccInv nInst condBb thenBb oldInsts acc →
      rest.Nodup →
      (∀ v ∈ rest, v < nInst) →
      (∀ v ∈ rest, v ∉ acc.phiMap.map Prod.fst) →
      buildJoinPhis condBb thenBb rest acc = some acc' →
      AccInv nInst condBb thenBb oldInsts acc' ∧
      acc'.phiMap.map Prod.fst = acc.phiMap.map Prod.fst ++ rest := by
  intro rest
  induction rest with
  | nil =>
    intro acc acc' hinv _ _ _ heq
    simp [buildJoinPhis] at heq; subst heq
    exact ⟨hinv, by simp⟩
  | cons v rest ih =>
    intro acc acc' hinv hnd hbnd hfresh heq
    simp only [List.nodup_cons] at hnd
    have hvLt : v < nInst := hbnd v (List.mem_cons_self ..)
    have hvFresh : v ∉ acc.phiMap.map Prod.fst := hfresh v (List.mem_cons_self ..)
    unfold buildJoinPhis at heq
    cases hvi : acc.insts[v]? with
    | none => simp [hvi] at heq
    | some vi =>
      simp only [hvi] at heq
      cases hz : emitZeroCached acc vi.ty with
      | none => simp [hz] at heq
      | some p =>
        rcases p with ⟨acc1, zId⟩
        simp only [hz] at heq
        obtain ⟨hinv1, hpm1, hjp1⟩ := emitZeroCached_invariants hinv hz
        have hOldV : oldInsts[v]? = some vi := by rw [← hinv.old_eq v hvLt]; exact hvi
        let phiId := acc1.insts.size
        let phiInst : IrInst := {
          result := phiId, ty := vi.ty, dead := false,
          payload := .phi [(thenBb, v), (condBb, zId)]
        }
        let acc2 : SplitEmitAcc := {
          acc1 with
          insts := acc1.insts.push phiInst
          phiMap := acc1.phiMap ++ [(v, phiId)]
          joinPhiIds := acc1.joinPhiIds ++ [phiId]
        }
        have hPhiFresh : phiId ∉ acc1.joinPhiIds := fun hm => by
          have ⟨_, hlt⟩ := hinv1.join_bnd phiId hm; omega
        have hinv2 : AccInv nInst condBb thenBb oldInsts acc2 := by
          refine ⟨by simp [acc2]; have := hinv1.size_ge; omega, ?_, ?_, ?_, ?_, ?_, ?_, ?_, ?_⟩
          · intro i hi; simp [acc2]; rw [getElem?_push_lt _ _ _ (by have := hinv1.size_ge; omega)]
            exact hinv1.old_eq i hi
          · intro z hz'; simp [acc2] at hz' ⊢
            have ⟨h1, h2⟩ := hinv1.zero_bnd z hz'; exact ⟨h1, by omega⟩
          · intro z hz'; simp [acc2] at hz' ⊢
            obtain ⟨inst, hg, hr, hp⟩ := hinv1.zero_pure z hz'
            have ⟨_, h2⟩ := hinv1.zero_bnd z hz'
            exact ⟨inst, by rw [getElem?_push_lt _ _ _ h2]; exact hg, hr, hp⟩
          · intro q hq; simp only [acc2, List.mem_append, List.mem_singleton] at hq ⊢
            rcases hq with hq' | rfl
            · have ⟨h1, h2⟩ := hinv1.join_bnd q hq'; exact ⟨h1, by simp only [Array.size_push]; omega⟩
            · exact ⟨hinv1.size_ge, by simp [phiId]⟩
          · intro pr hpr; simp only [acc2, List.mem_append, List.mem_singleton] at hpr ⊢
            rcases hpr with hpr' | rfl
            · obtain ⟨h1, h2, h3, vi', zId', hvi', hpi'⟩ := hinv1.map_ok pr hpr'
              exact ⟨h1, h2, by simp only [Array.size_push]; omega, vi', zId', hvi',
                by rw [getElem?_push_lt _ _ _ h3]; exact hpi'⟩
            · exact ⟨hvLt, hinv1.size_ge, by simp [phiId], vi, zId, hOldV, Array.getElem?_push_size ..⟩
          · simp [acc2, hinv1.join_eq]
          · exact List.nodup_append.mpr
              ⟨hinv1.join_nd, List.nodup_cons.mpr ⟨by simp, List.nodup_nil⟩,
               fun a ha b hb => by
                 simp only [List.mem_singleton] at hb; subst hb
                 exact fun he => hPhiFresh (he ▸ ha)⟩
          · rw [show acc2.phiMap.map Prod.fst = acc1.phiMap.map Prod.fst ++ [v] by simp [acc2]]
            exact List.nodup_append.mpr
              ⟨hinv1.fst_nd, List.nodup_cons.mpr ⟨by simp, List.nodup_nil⟩,
               fun a ha b hb => by
                 simp only [List.mem_singleton] at hb; subst hb
                 exact fun he => hvFresh (hpm1 ▸ he ▸ ha)⟩
        have ⟨hfin, hfmap⟩ := ih acc2 acc' hinv2 hnd.2
          (fun x hx => hbnd x (List.mem_cons_of_mem v hx))
          (fun x hx => by
            simp only [acc2, List.map_append, List.map_cons, List.map_nil, List.mem_append,
              List.mem_singleton, not_or]
            exact ⟨hpm1 ▸ hfresh x (List.mem_cons_of_mem v hx), fun he => hnd.1 (he ▸ hx)⟩)
          heq
        exact ⟨hfin, by rw [hfmap]; simp [acc2, hpm1, List.append_assoc]⟩

private theorem foldl_arr_inv {α : Type} (f : Array IrInst → α → Array IrInst)
    (P : Array IrInst → Prop) (xs : List α) (arr : Array IrInst)
    (h0 : P arr) (hstep : ∀ a x, x ∈ xs → P a → P (f a x)) :
    P (xs.foldl f arr) := by
  induction xs generalizing arr with
  | nil => exact h0
  | cons x rest ih =>
    exact ih (f arr x) (hstep arr x (List.mem_cons_self ..) h0)
      (fun a y hy => hstep a y (List.mem_cons_of_mem x hy))

private theorem remapExistingPhi_ty (c t e j t1 : Nat) (pm : List (Nat × Nat))
    (b : Nat) (inst : IrInst) :
    (remapExistingPhi c t e j t1 pm b inst).ty = inst.ty := by
  unfold remapExistingPhi; cases inst.payload <;> rfl

private theorem remapExistingPhi_dead (c t e j t1 : Nat) (pm : List (Nat × Nat))
    (b : Nat) (inst : IrInst) :
    (remapExistingPhi c t e j t1 pm b inst).dead = inst.dead := by
  unfold remapExistingPhi; cases inst.payload <;> rfl

private theorem remapExistingPhi_result (c t e j t1 : Nat) (pm : List (Nat × Nat))
    (b : Nat) (inst : IrInst) :
    (remapExistingPhi c t e j t1 pm b inst).result = inst.result := by
  unfold remapExistingPhi; cases inst.payload <;> rfl

private theorem remapExistingPhi_idemp (nBlk c t e j t1 : Nat) (pm : List (Nat × Nat))
    (b : Nat) (inst : IrInst)
    (hc : c < nBlk) (ht : t < nBlk) (hj : nBlk ≤ j) (ht1 : nBlk ≤ t1) :
    remapExistingPhi c t e j t1 pm b (remapExistingPhi c t e j t1 pm b inst) =
      remapExistingPhi c t e j t1 pm b inst := by
  rcases inst with ⟨r, ty, d, p⟩
  cases p with
  | phi inc =>
    simp only [remapExistingPhi, List.map_map]
    congr 1; congr 1
    apply List.map_congr_left
    intro ⟨pr, v⟩ _
    dsimp only [Function.comp]
    split
    · have h1 : (t1 == t) = false := beq_false_of_ne (by omega)
      have h2 : (t1 == c) = false := beq_false_of_ne (by omega)
      simp [h1, h2]
    · split
      · have h1 : (j == t) = false := beq_false_of_ne (by omega)
        have h2 : (j == c) = false := beq_false_of_ne (by omega)
        simp [h1, h2]
      · rfl
  | _ => rfl

private theorem rewriteExistingInsts_size (oldBlocks : Array IrBlock)
    (c t e j t1 : Nat) (tail : List Nat) (pm : List (Nat × Nat)) (insts : Array IrInst) :
    (rewriteExistingInsts oldBlocks c t e j t1 tail pm insts).size = insts.size := by
  unfold rewriteExistingInsts
  have h1 : ∀ (arr : Array IrInst),
      (tail.foldl (fun a tid =>
        match a[tid]? with
        | none => a
        | some inst => if inst.dead then a
          else a.setIfInBounds tid { inst with payload := substPayload pm inst.payload }) arr).size =
      arr.size := fun arr =>
    foldl_arr_inv _ (fun a => a.size = arr.size) tail arr rfl (fun a tid _ ha => by
      cases a[tid]? with
      | none => exact ha
      | some inst =>
        by_cases hd : inst.dead
        · simp [hd, ha]
        · simp [hd, ha])
  apply foldl_arr_inv _ (fun a => a.size = insts.size) (List.range oldBlocks.size) _ (h1 insts)
  intro a b _ ha
  cases oldBlocks[b]? with
  | none => exact ha
  | some bb =>
    apply foldl_arr_inv _ (fun a' => a'.size = insts.size) bb.insts a ha
    intro a' id _ ha'
    cases a'[id]? with
    | none => exact ha'
    | some inst =>
      by_cases hd : inst.dead
      · simp [hd, ha']
      · rcases inst with ⟨r, ty, d, p⟩
        simp only at hd
        cases p <;> simp [hd, ha']

private theorem rewriteExistingInsts_ty (oldBlocks : Array IrBlock)
    (c t e j t1 : Nat) (tail : List Nat) (pm : List (Nat × Nat)) (insts : Array IrInst) (i : Nat) :
    ((rewriteExistingInsts oldBlocks c t e j t1 tail pm insts)[i]?).map (·.ty) =
      (insts[i]?).map (·.ty) := by
  unfold rewriteExistingInsts; dsimp only
  let tailStep := fun (a : Array IrInst) (tid : Nat) =>
    match a[tid]? with
    | none => a
    | some inst =>
      if inst.dead then a
      else a.setIfInBounds tid { inst with payload := substPayload pm inst.payload }
  have h1 : (tail.foldl tailStep insts)[i]?.map (·.ty) = (insts[i]?).map (·.ty) :=
    foldl_arr_inv tailStep (fun a => (a[i]?).map (·.ty) = (insts[i]?).map (·.ty)) tail insts rfl
      (fun a tid _ ha => by
        dsimp only [tailStep]
        cases hget : a[tid]? with
        | none => exact ha
        | some inst =>
          rcases inst with ⟨r, ty, d, p⟩
          cases d
          · simp only [Bool.false_eq_true, ↓reduceIte]
            by_cases he : i = tid
            · subst he; rw [getElem?_setIfInBounds_eq _ _ _ (lt_of_getElem?_eq_some hget)]
              simp [← ha, hget]
            · rw [getElem?_setIfInBounds_ne _ _ _ _ he]; exact ha
          · exact ha)
  apply foldl_arr_inv _ (fun a => (a[i]?).map (·.ty) = (insts[i]?).map (·.ty))
    (List.range oldBlocks.size) _ h1
  intro a b _ ha
  cases oldBlocks[b]? with
  | none => exact ha
  | some bb =>
    apply foldl_arr_inv _ (fun a' => (a'[i]?).map (·.ty) = (insts[i]?).map (·.ty)) bb.insts a ha
    intro a' id _ ha'
    cases hget : a'[id]? with
    | none => exact ha'
    | some inst =>
      rcases inst with ⟨r, ty, d, p⟩
      cases d
      · simp only [Bool.false_eq_true, ↓reduceIte]
        cases p with
        | phi _ =>
          by_cases he : i = id
          · subst he
            rw [getElem?_setIfInBounds_eq _ _ _ (lt_of_getElem?_eq_some hget)]
            simp [← ha', hget, remapExistingPhi_ty]
          · rw [getElem?_setIfInBounds_ne _ _ _ _ he]; exact ha'
        | _ => exact ha'
      · simp [ha']

private theorem foldl_tail_not_mem (tail : List Nat) (pm : List (Nat × Nat))
    (insts : Array IrInst) (i : Nat) (hni : i ∉ tail) :
    (tail.foldl (fun a tid =>
      match a[tid]? with
      | none => a
      | some inst => if inst.dead then a
        else a.setIfInBounds tid { inst with payload := substPayload pm inst.payload }) insts)[i]? =
    insts[i]? := by
  apply foldl_arr_inv _ (fun a => a[i]? = insts[i]?) tail insts rfl
  intro a tid hmem ha
  have hne : i ≠ tid := fun he => hni (he ▸ hmem)
  cases a[tid]? with
  | none => exact ha
  | some inst =>
    by_cases hd : inst.dead
    · simp [hd, ha]
    · simp [hd, getElem?_setIfInBounds_ne _ _ _ _ hne, ha]

private theorem foldl_tail_at_nodup (tail : List Nat) (pm : List (Nat × Nat))
    (insts : Array IrInst) (i : Nat) (hnd : tail.Nodup) (hmem : i ∈ tail) (inst : IrInst)
    (hg : insts[i]? = some inst) :
    (tail.foldl (fun a tid =>
      match a[tid]? with
      | none => a
      | some inst => if inst.dead then a
        else a.setIfInBounds tid { inst with payload := substPayload pm inst.payload }) insts)[i]? =
    some (if inst.dead then inst else { inst with payload := substPayload pm inst.payload }) := by
  induction tail generalizing insts with
  | nil => cases hmem
  | cons x rest ih =>
    simp only [List.nodup_cons] at hnd
    rcases List.mem_cons.mp hmem with rfl | hrest
    · simp only [List.foldl_cons, hg]
      by_cases hd : inst.dead
      · simp only [hd, ↓reduceIte]
        rw [foldl_tail_not_mem rest pm insts i hnd.1, hg]
      · simp only [hd, Bool.false_eq_true, ↓reduceIte]
        rw [foldl_tail_not_mem rest pm _ i hnd.1]
        exact getElem?_setIfInBounds_eq _ _ _ (lt_of_getElem?_eq_some hg)
    · have hne : i ≠ x := fun he => hnd.1 (he ▸ hrest)
      simp only [List.foldl_cons]
      cases insts[x]? with
      | none => exact ih insts hnd.2 hrest hg
      | some xi =>
        by_cases hdx : xi.dead
        · simp only [hdx, ↓reduceIte]; exact ih insts hnd.2 hrest hg
        · simp only [hdx, Bool.false_eq_true, ↓reduceIte]
          exact ih _ hnd.2 hrest (by rw [getElem?_setIfInBounds_ne _ _ _ _ hne]; exact hg)

private theorem foldl_phis_preserves_nonphi (oldBlocks : Array IrBlock)
    (c t e j t1 : Nat) (pm : List (Nat × Nat)) (arr : Array IrInst) (i : Nat)
    (hnonphi : ∀ inst, arr[i]? = some inst → inst.dead = true ∨ isPhiPayload inst.payload = false) :
    ((List.range oldBlocks.size).foldl (fun a b =>
      match oldBlocks[b]? with
      | none => a
      | some bb =>
        bb.insts.foldl (fun a' id =>
          match a'[id]? with
          | none => a'
          | some inst =>
            if inst.dead then a'
            else match inst.payload with
              | .phi _ => a'.setIfInBounds id (remapExistingPhi c t e j t1 pm b inst)
              | _ => a') a) arr)[i]? = arr[i]? := by
  apply foldl_arr_inv _ (fun a => a[i]? = arr[i]?) (List.range oldBlocks.size) arr rfl
  intro a b _ ha
  cases oldBlocks[b]? with
  | none => exact ha
  | some bb =>
    apply foldl_arr_inv _ (fun a' => a'[i]? = arr[i]?) bb.insts a ha
    intro a' id _ ha'
    cases hget : a'[id]? with
    | none => exact ha'
    | some inst =>
      rcases inst with ⟨r, ty, d, p⟩
      cases d
      · simp only [Bool.false_eq_true, ↓reduceIte]
        cases p with
        | phi _ =>
          by_cases he : i = id
          · subst he
            have hnp := hnonphi ⟨r, ty, false, _⟩ (by rw [← ha', hget])
            simp [isPhiPayload] at hnp
          · rw [getElem?_setIfInBounds_ne _ _ _ _ he]; exact ha'
        | _ => exact ha'
      · simp [ha']

private theorem foldl_phis_preserves_not_in_blocks (oldBlocks : Array IrBlock)
    (c t e j t1 : Nat) (pm : List (Nat × Nat)) (arr : Array IrInst) (i : Nat)
    (hni : ∀ b < oldBlocks.size, ∀ bb, oldBlocks[b]? = some bb → i ∉ bb.insts) :
    ((List.range oldBlocks.size).foldl (fun a b =>
      match oldBlocks[b]? with
      | none => a
      | some bb =>
        bb.insts.foldl (fun a' id =>
          match a'[id]? with
          | none => a'
          | some inst =>
            if inst.dead then a'
            else match inst.payload with
              | .phi _ => a'.setIfInBounds id (remapExistingPhi c t e j t1 pm b inst)
              | _ => a') a) arr)[i]? = arr[i]? := by
  apply foldl_arr_inv _ (fun a => a[i]? = arr[i]?) (List.range oldBlocks.size) arr rfl
  intro a b hb ha
  have hbLt : b < oldBlocks.size := List.mem_range.mp hb
  cases hbb : oldBlocks[b]? with
  | none => exact ha
  | some bb =>
    apply foldl_arr_inv _ (fun a' => a'[i]? = arr[i]?) bb.insts a ha
    intro a' id hid ha'
    have hne : i ≠ id := fun he => hni b hbLt bb hbb (he ▸ hid)
    cases a'[id]? with
    | none => exact ha'
    | some inst =>
      rcases inst with ⟨r, ty, d, p⟩
      cases d
      · simp only [Bool.false_eq_true, ↓reduceIte]
        cases p <;> simp [getElem?_setIfInBounds_ne _ _ _ _ hne, ha']
      · simp [ha']

private theorem foldl_phis_at (oldBlocks : Array IrBlock)
    (c t e j t1 : Nat) (pm : List (Nat × Nat)) (arr : Array IrInst)
    (b0 i : Nat) (bb0 : IrBlock) (inst : IrInst) (inc : List (Nat × Nat))
    (hc : c < oldBlocks.size) (ht : t < oldBlocks.size)
    (hj : oldBlocks.size ≤ j) (ht1 : oldBlocks.size ≤ t1)
    (hb0 : b0 < oldBlocks.size) (hgetB : oldBlocks[b0]? = some bb0)
    (hiIn : i ∈ bb0.insts)
    (huniq : ∀ b < oldBlocks.size, ∀ bb, oldBlocks[b]? = some bb → b ≠ b0 → i ∉ bb.insts)
    (hgetI : arr[i]? = some inst) (hnd : inst.dead = false) (hpay : inst.payload = .phi inc) :
    ((List.range oldBlocks.size).foldl (fun a b =>
      match oldBlocks[b]? with
      | none => a
      | some bb =>
        bb.insts.foldl (fun a' id =>
          match a'[id]? with
          | none => a'
          | some inst =>
            if inst.dead then a'
            else match inst.payload with
              | .phi _ => a'.setIfInBounds id (remapExistingPhi c t e j t1 pm b inst)
              | _ => a') a) arr)[i]? =
    some (remapExistingPhi c t e j t1 pm b0 inst) := by
  let target := remapExistingPhi c t e j t1 pm b0 inst
  let innerStep := fun (b : Nat) (a' : Array IrInst) (id : Nat) =>
    match a'[id]? with
    | none => a'
    | some x =>
      if x.dead then a'
      else match x.payload with
        | .phi _ => a'.setIfInBounds id (remapExistingPhi c t e j t1 pm b x)
        | _ => a'
  have hInnerOther : ∀ b < oldBlocks.size, ∀ bb, oldBlocks[b]? = some bb → b ≠ b0 →
      ∀ a, (bb.insts.foldl (innerStep b) a)[i]? = a[i]? := by
    intro b hb bb hgb hne a
    apply foldl_arr_inv _ (fun a' => a'[i]? = a[i]?) bb.insts a rfl
    intro a' id hid ha'
    have hnei : i ≠ id := fun he => huniq b hb bb hgb hne (he ▸ hid)
    dsimp only [innerStep]
    cases a'[id]? with
    | none => exact ha'
    | some x =>
      rcases x with ⟨r, ty, d, p⟩
      cases d
      · simp only [Bool.false_eq_true, ↓reduceIte]
        cases p <;> simp [getElem?_setIfInBounds_ne _ _ _ _ hnei, ha']
      · simp [ha']
  have hInnerDone : ∀ a, a[i]? = some target → (bb0.insts.foldl (innerStep b0) a)[i]? = some target := by
    intro a ha
    apply foldl_arr_inv _ (fun a' => a'[i]? = some target) bb0.insts a ha
    intro a' id _ ha'
    dsimp only [innerStep]
    by_cases he : i = id
    · subst he
      rw [ha']
      have htdead : target.dead = false := by rw [remapExistingPhi_dead, hnd]
      have htpay : ∃ inc', target.payload = .phi inc' := by
        simp [target, remapExistingPhi, hpay]
      obtain ⟨inc', htp⟩ := htpay
      simp only [htdead, Bool.false_eq_true, ↓reduceIte, htp]
      rw [getElem?_setIfInBounds_eq _ _ _ (lt_of_getElem?_eq_some ha')]
      have hidemp := remapExistingPhi_idemp oldBlocks.size c t e j t1 pm b0 inst hc ht hj ht1
      simp only [target] at hidemp ⊢; rw [hidemp]
    · cases a'[id]? with
      | none => exact ha'
      | some x =>
        rcases x with ⟨r, ty, d, p⟩
        cases d
        · simp only [Bool.false_eq_true, ↓reduceIte]
          cases p <;> simp [getElem?_setIfInBounds_ne _ _ _ _ he, ha']
        · simp [ha']
  have hInnerRun : ∀ (xs : List Nat) (a : Array IrInst),
      (i ∈ xs → a[i]? = some inst) →
      (i ∉ xs → a[i]? = some target) →
      (xs.foldl (innerStep b0) a)[i]? = some target := by
    intro xs
    induction xs with
    | nil => intro a _ h2; exact h2 (by simp)
    | cons x rest ih =>
      intro a h1 h2
      simp only [List.foldl_cons]
      by_cases hx : x = i
      · subst hx
        have ha : a[x]? = some inst := h1 (List.mem_cons_self ..)
        have hstep : (innerStep b0 a x)[x]? = some target := by
          dsimp only [innerStep]; rw [ha]
          simp only [hnd, hpay, Bool.false_eq_true, ↓reduceIte]
          exact getElem?_setIfInBounds_eq _ _ _ (lt_of_getElem?_eq_some ha)
        apply foldl_arr_inv _ (fun a' => a'[x]? = some target) rest _ hstep
        intro a' id _ ha'
        dsimp only [innerStep]
        by_cases he : x = id
        · subst he; rw [ha']
          have htdead : target.dead = false := by rw [remapExistingPhi_dead, hnd]
          have htpay : ∃ inc', target.payload = .phi inc' :=
            ⟨inc.map (fun (pred, val) =>
              if pred == t then (t1, substValId pm val)
              else if b0 == e && pred == c then (j, val)
              else (pred, val)), by simp [target, remapExistingPhi, hpay]⟩
          obtain ⟨inc', htp⟩ := htpay
          simp only [htdead, Bool.false_eq_true, ↓reduceIte, htp]
          rw [getElem?_setIfInBounds_eq _ _ _ (lt_of_getElem?_eq_some ha')]
          have hidemp := remapExistingPhi_idemp oldBlocks.size c t e j t1 pm b0 inst hc ht hj ht1
          simp only [target] at hidemp ⊢; rw [hidemp]
        · cases a'[id]? with
          | none => exact ha'
          | some y =>
            rcases y with ⟨r, ty, d, p⟩
            cases d
            · simp only [Bool.false_eq_true, ↓reduceIte]
              cases p with
              | phi _ => rw [getElem?_setIfInBounds_ne _ _ _ _ he]; exact ha'
              | _ => exact ha'
            · simp [ha']
      · have hkeep : (innerStep b0 a x)[i]? = a[i]? := by
          dsimp only [innerStep]
          cases a[x]? with
          | none => rfl
          | some y =>
            rcases y with ⟨r, ty, d, p⟩
            cases d
            · simp only [Bool.false_eq_true, ↓reduceIte]
              cases p <;> simp [getElem?_setIfInBounds_ne _ _ _ _ (Ne.symm hx)]
            · simp
        exact ih (innerStep b0 a x)
          (fun hr => by rw [hkeep]; exact h1 (List.mem_cons_of_mem x hr))
          (fun hr => by rw [hkeep]; exact h2 (fun hm => by rcases List.mem_cons.mp hm with rfl | h <;> contradiction))
  have hOuter : ∀ (bs : List Nat) (a : Array IrInst),
      (∀ b ∈ bs, b < oldBlocks.size) →
      (b0 ∈ bs → a[i]? = some inst) →
      (b0 ∉ bs → a[i]? = some target) →
      (bs.foldl (fun a' b => match oldBlocks[b]? with
        | none => a' | some bb => bb.insts.foldl (innerStep b) a') a)[i]? = some target := by
    intro bs
    induction bs with
    | nil => intro a _ _ h2; exact h2 (by simp)
    | cons b rest ih =>
      intro a hb1 h1 h2
      simp only [List.foldl_cons]
      have hbLt := hb1 b (List.mem_cons_self ..)
      have hrb : ∀ x ∈ rest, x < oldBlocks.size := fun x hx => hb1 x (List.mem_cons_of_mem b hx)
      by_cases hbb : b = b0
      · subst hbb
        have hstep := hInnerRun bb0.insts a (fun _ => h1 (List.mem_cons_self ..)) (fun h => absurd hiIn h)
        have hstep' : ((match oldBlocks[b]? with
            | none => a | some bb => bb.insts.foldl (innerStep b) a))[i]? = some target := by
          rw [hgetB]; exact hstep
        apply foldl_arr_inv _ (fun a' => a'[i]? = some target) rest _ hstep'
        intro a' b' hb' ha'
        cases hg' : oldBlocks[b']? with
        | none => exact ha'
        | some bb' =>
          by_cases hbe : b' = b
          · subst hbe
            have hbb0 : bb' = bb0 := by rw [hgetB] at hg'; exact Option.some.inj hg'.symm
            subst hbb0; exact hInnerDone a' ha'
          · rw [hInnerOther b' (hrb b' hb') bb' hg' hbe a', ha']
      · have hkeep : (match oldBlocks[b]? with
            | none => a | some bb => bb.insts.foldl (innerStep b) a)[i]? = a[i]? := by
          cases hg' : oldBlocks[b]? with
          | none => rfl
          | some bb => exact hInnerOther b hbLt bb hg' hbb a
        exact ih _ hrb
          (fun hr => by rw [hkeep]; exact h1 (List.mem_cons_of_mem b hr))
          (fun hr => by rw [hkeep]; exact h2 (fun hm => by rcases List.mem_cons.mp hm with rfl | h <;> contradiction))
  exact hOuter (List.range oldBlocks.size) arr (fun b hb => List.mem_range.mp hb)
    (fun _ => hgetI) (fun h => absurd (List.mem_range.mpr hb0) h)

-- ============================================================================
-- Operational Simulation Lemmas
-- ============================================================================

private def SimState (nInst : Nat) (head : List Nat) (st1 st2 : IrExecState) : Prop :=
  st2.scratches = st1.scratches ∧
  st2.outputs = st1.outputs ∧
  st2.discarded = st1.discarded ∧
  (∀ id, id < nInst → id ∉ head → st2.vals id = st1.vals id)

private theorem evalIrBlock_zeroPrepend (O : ExtOracle) (mm : MathMode) (m' : IrModule)
    (env : RuntimeEnv) (prevBb nInst : Nat) (zs : List Nat) (st : IrExecState)
    (hz : ∀ z ∈ zs, nInst ≤ z ∧ ∃ inst, m'.insts[z]? = some inst ∧ inst.result = z ∧
      isZeroInitPayload inst.payload = true) :
    let st' := evalIrBlock O mm m' env prevBb st zs
    st'.scratches = st.scratches ∧ st'.outputs = st.outputs ∧ st'.discarded = st.discarded ∧
    (∀ id, id < nInst → st'.vals id = st.vals id) := by
  induction zs generalizing st with
  | nil => exact ⟨rfl, rfl, rfl, fun _ _ => rfl⟩
  | cons z rest ih =>
    have ⟨hzGe, inst, hg, hr, hp⟩ := hz z (List.mem_cons_self ..)
    have hstep : let s1 := evalIrInst O mm m' env prevBb st z
        s1.scratches = st.scratches ∧ s1.outputs = st.outputs ∧ s1.discarded = st.discarded ∧
        (∀ id, id < nInst → s1.vals id = st.vals id) := by
      unfold evalIrInst; simp only [hg]
      rcases inst with ⟨r, ty, d, p⟩
      cases d
      · simp only [Bool.false_eq_true, ↓reduceIte] at hr hp ⊢
        cases p <;> simp [isZeroInitPayload] at hp
        all_goals
          have hStep : ∀ (m_ : Option VecVal),
              let s' := match m_ with
                | some outV => { st with vals := setVal st.vals r outV }
                | none => st
              s'.scratches = st.scratches ∧ s'.outputs = st.outputs ∧ s'.discarded = st.discarded ∧
              (∀ id, id < nInst → s'.vals id = st.vals id) := by
            intro m_; cases m_ with
            | none => exact ⟨rfl, rfl, rfl, fun _ _ => rfl⟩
            | some outV => exact ⟨rfl, rfl, rfl, fun id hi => by simp [setVal, show id ≠ r by omega]⟩
          unfold evalIrInstNonPhi; dsimp only
          first
          | exact ⟨rfl, rfl, rfl, fun id hi => by simp [setVal, show id ≠ r by omega]⟩
          | exact hStep _
      · simp
    have hrest := ih (evalIrInst O mm m' env prevBb st z) (fun x hx => hz x (List.mem_cons_of_mem z hx))
    exact ⟨hrest.1.trans hstep.1, hrest.2.1.trans hstep.2.1, hrest.2.2.1.trans hstep.2.2.1,
           fun id hi => (hrest.2.2.2 id hi).trans (hstep.2.2.2 id hi)⟩

private theorem evalIrBlock_joinPhis_true (O : ExtOracle) (mm : MathMode) (m' : IrModule)
    (env : RuntimeEnv) (nInst condBb thenBb : Nat) (phiMap : List (Nat × Nat))
    (st : IrExecState)
    (hnd : (phiMap.map Prod.snd).Nodup)
    (hmap : ∀ pr ∈ phiMap, pr.1 < nInst ∧ nInst ≤ pr.2 ∧
      ∃ ty zId, m'.insts[pr.2]? = some {
        result := pr.2, ty := ty, dead := false,
        payload := .phi [(thenBb, pr.1), (condBb, zId)]
      }) :
    let st' := evalIrBlock O mm m' env thenBb st (phiMap.map Prod.snd)
    st'.scratches = st.scratches ∧ st'.outputs = st.outputs ∧ st'.discarded = st.discarded ∧
    (∀ id, id < nInst → st'.vals id = st.vals id) ∧
    (∀ pr ∈ phiMap, st'.vals pr.2 = st.vals pr.1) := by
  induction phiMap generalizing st with
  | nil => exact ⟨rfl, rfl, rfl, fun _ _ => rfl, by intro pr h; cases h⟩
  | cons pr rest ih =>
    simp only [List.map_cons, List.nodup_cons] at hnd
    obtain ⟨hvLt, hpGe, ty, zId, hgp⟩ := hmap pr (List.mem_cons_self ..)
    have hstep : evalIrInst O mm m' env thenBb st pr.2 =
        { st with vals := setVal st.vals pr.2 (st.vals pr.1) } := by
      unfold evalIrInst; simp [hgp, List.find?]
    have hrest := ih (evalIrInst O mm m' env thenBb st pr.2) hnd.2
      (fun q hq => hmap q (List.mem_cons_of_mem pr hq))
    simp only [List.map_cons, evalIrBlock, List.foldl_cons] at hrest ⊢
    refine ⟨by rw [hrest.1, hstep], by rw [hrest.2.1, hstep], by rw [hrest.2.2.1, hstep], ?_, ?_⟩
    · intro id hi
      rw [hrest.2.2.2.1 id hi, hstep]
      simp [setVal, show id ≠ pr.2 by omega]
    · intro q hq
      rcases List.mem_cons.mp hq with rfl | hq'
      · have hnot : ∀ (rs : List (Nat × Nat)) (s : IrExecState),
            (∀ r ∈ rs, r.2 ≠ q.2 ∧ ∃ ty z, m'.insts[r.2]? = some {
              result := r.2, ty := ty, dead := false,
              payload := .phi [(thenBb, r.1), (condBb, z)] }) →
            (evalIrBlock O mm m' env thenBb s (rs.map Prod.snd)).vals q.2 = s.vals q.2 := by
          intro rs; induction rs with
          | nil => intro s _; rfl
          | cons r rs' ihr =>
            intro s hrs
            obtain ⟨hne, ty', z', hgr⟩ := hrs r (List.mem_cons_self ..)
            simp only [List.map_cons]
            change (evalIrBlock O mm m' env thenBb (evalIrInst O mm m' env thenBb s r.2) (rs'.map Prod.snd)).vals q.2 = s.vals q.2
            rw [ihr _ (fun x hx => hrs x (List.mem_cons_of_mem r hx))]
            unfold evalIrInst; simp [hgr, List.find?, setVal, Ne.symm hne]
        have hpres := hnot rest (evalIrInst O mm m' env thenBb st q.2)
          (fun r hr =>
            let ⟨_, _, ty', z', hgr⟩ := hmap r (List.mem_cons_of_mem q hr)
            ⟨fun he => hnd.1 (List.mem_map.mpr ⟨r, hr, he⟩), ty', z', hgr⟩)
        have hst : evalIrInst O mm m' env thenBb st q.2 =
            { st with vals := setVal st.vals q.2 (st.vals q.1) } := hstep
        change (evalIrBlock O mm m' env thenBb (evalIrInst O mm m' env thenBb st q.2) (rest.map Prod.snd)).vals q.2 = st.vals q.1
        rw [hpres, hst]; simp [setVal]
      · obtain ⟨hqvLt, _, _⟩ := hmap q (List.mem_cons_of_mem pr hq')
        rw [hrest.2.2.2.2 q hq', hstep]
        simp [setVal, show q.1 ≠ pr.2 by omega]

private theorem evalIrBlock_joinPhis_false (O : ExtOracle) (mm : MathMode) (m' : IrModule)
    (env : RuntimeEnv) (nInst condBb thenBb : Nat) (phiMap : List (Nat × Nat))
    (st : IrExecState)
    (hne : thenBb ≠ condBb)
    (hmap : ∀ pr ∈ phiMap, nInst ≤ pr.2 ∧
      ∃ ty zId, m'.insts[pr.2]? = some {
        result := pr.2, ty := ty, dead := false,
        payload := .phi [(thenBb, pr.1), (condBb, zId)]
      }) :
    let st' := evalIrBlock O mm m' env condBb st (phiMap.map Prod.snd)
    st'.scratches = st.scratches ∧ st'.outputs = st.outputs ∧ st'.discarded = st.discarded ∧
    (∀ id, id < nInst → st'.vals id = st.vals id) := by
  induction phiMap generalizing st with
  | nil => exact ⟨rfl, rfl, rfl, fun _ _ => rfl⟩
  | cons pr rest ih =>
    obtain ⟨hpGe, ty, zId, hgp⟩ := hmap pr (List.mem_cons_self ..)
    have hstep : evalIrInst O mm m' env condBb st pr.2 =
        { st with vals := setVal st.vals pr.2 (st.vals zId) } := by
      unfold evalIrInst; simp [hgp, List.find?, beq_false_of_ne hne]
    have hrest := ih (evalIrInst O mm m' env condBb st pr.2)
      (fun q hq => hmap q (List.mem_cons_of_mem pr hq))
    simp only [List.map_cons, evalIrBlock, List.foldl_cons] at hrest ⊢
    exact ⟨by rw [hrest.1, hstep], by rw [hrest.2.1, hstep], by rw [hrest.2.2.1, hstep],
           fun id hi => by rw [hrest.2.2.2 id hi, hstep]; simp [setVal, show id ≠ pr.2 by omega]⟩

private theorem substPayload_id_of_all (phiMap : List (Nat × Nat)) (p : IrPayload)
    (h : ∀ u ∈ instNonPhiUses p, substValId phiMap u = u) :
    substPayload phiMap p = p := by
  have hopt : ∀ o : Option Nat, (∀ u, o = some u → substValId phiMap u = u) →
      Option.map (substValId phiMap) o = o := fun o ho => by
    cases o with | none => rfl | some u => simp [ho u rfl]
  cases p with
  | loadConstFloat idx r =>
    simp only [substPayload]
    congr 1; exact hopt r (fun u hu => h u (by subst hu; simp [instNonPhiUses]))
  | loadScratch sid idx =>
    simp [substPayload, h idx (by simp [instNonPhiUses])]
  | storeScratch sid idx val msk =>
    simp [substPayload, h idx (by simp [instNonPhiUses]), h val (by simp [instNonPhiUses])]
  | unaryOp op x =>
    simp [substPayload, h x (by simp [instNonPhiUses])]
  | binaryOp op l r =>
    simp [substPayload, h l (by simp [instNonPhiUses]), h r (by simp [instNonPhiUses])]
  | ternaryOp op a b c =>
    simp [substPayload, h a (by simp [instNonPhiUses]), h b (by simp [instNonPhiUses]),
      h c (by simp [instNonPhiUses])]
  | swizzle src l0 l1 l2 l3 ol =>
    simp [substPayload, h src (by simp [instNonPhiUses])]
  | extractLane src l =>
    simp [substPayload, h src (by simp [instNonPhiUses])]
  | constructVec e0 e1 e2 e3 cnt =>
    simp only [substPayload]
    have h0 : (if 0 < cnt then substValId phiMap e0 else e0) = e0 := by
      by_cases hc : 0 < cnt <;> simp [hc]
      exact h e0 (by simp [instNonPhiUses]; exact List.mem_of_getElem? (i := 0) (by cases cnt <;> simp_all))
    have h1 : (if 1 < cnt then substValId phiMap e1 else e1) = e1 := by
      by_cases hc : 1 < cnt <;> simp [hc]
      exact h e1 (by simp [instNonPhiUses]; exact List.mem_of_getElem? (i := 1) (by match cnt with | n + 2 => simp_all))
    have h2 : (if 2 < cnt then substValId phiMap e2 else e2) = e2 := by
      by_cases hc : 2 < cnt <;> simp [hc]
      exact h e2 (by simp [instNonPhiUses]; exact List.mem_of_getElem? (i := 2) (by match cnt with | n + 3 => simp_all))
    have h3 : (if 3 < cnt then substValId phiMap e3 else e3) = e3 := by
      by_cases hc : 3 < cnt <;> simp [hc]
      exact h e3 (by simp [instNonPhiUses]; exact List.mem_of_getElem? (i := 3) (by match cnt with | n + 4 => simp_all))
    simp [h0, h1, h2, h3]
  | writeMaskMerge b val msk =>
    simp [substPayload, h b (by simp [instNonPhiUses]), h val (by simp [instNonPhiUses])]
  | sampleTex sid k c bias dx dy proj fl allow bd =>
    simp only [substPayload]
    congr 1
    · exact h c (by simp [instNonPhiUses])
    · exact hopt bias (fun u hu => h u (by subst hu; simp [instNonPhiUses]))
    · exact hopt dx (fun u hu => h u (by subst hu; simp [instNonPhiUses]))
    · exact hopt dy (fun u hu => h u (by subst hu; simp [instNonPhiUses]))
    · exact hopt bd (fun u hu => h u (by subst hu; simp [instNonPhiUses]))
  | discard c =>
    simp only [substPayload]
    congr 1; exact hopt c (fun u hu => h u (by subst hu; simp [instNonPhiUses]))
  | storeOutput oid val =>
    simp [substPayload, h val (by simp [instNonPhiUses])]
  | _ => rfl

private theorem substPayload_nil (p : IrPayload) : substPayload [] p = p :=
  substPayload_id_of_all [] p (fun _ _ => rfl)

private theorem evalIrBlock_head_agree (O : ExtOracle) (mm : MathMode) (m m' : IrModule)
    (env : RuntimeEnv) (prevBb1 prevBb2 nInst : Nat) (head : List Nat)
    (hsize : m.insts.size = nInst)
    (hcfg : m'.toCfg = m.toCfg)
    (hty : ∀ i, i < nInst → m'.insts[i]?.map (·.ty) = m.insts[i]?.map (·.ty))
    (hhead : ∀ i ∈ head, m'.insts[i]? = m.insts[i]?)
    (hpure : ∀ i ∈ head, ∀ inst, m.insts[i]? = some inst →
      inst.dead = true ∨ (inst.result = i ∧ isPureSplittablePayload inst.payload = true)) :
    ∀ (xs defs : List Nat) (st1 st2 : IrExecState),
      (∀ x ∈ xs, x ∈ head) →
      checkNoFwdHeadRead m head defs xs = true →
      st2.scratches = st1.scratches →
      st2.outputs = st1.outputs →
      st2.discarded = st1.discarded →
      (∀ id, id < nInst → (id ∉ head ∨ id ∈ defs) → st2.vals id = st1.vals id) →
      let r1 := evalIrBlock O mm m env prevBb1 st1 xs
      let r2 := evalIrBlock O mm m' env prevBb2 st2 xs
      r2.scratches = r1.scratches ∧ r2.outputs = r1.outputs ∧ r2.discarded = r1.discarded ∧
      (∀ id, id < nInst → (id ∉ head ∨ id ∈ defs ∨ (id ∈ xs ∧ isLiveNonVoid m id = true)) →
        r2.vals id = r1.vals id) := by
  intro xs
  induction xs with
  | nil =>
    intro defs st1 st2 _ _ hsc hout hdisc hval
    refine ⟨hsc, hout, hdisc, fun id hi hq => hval id hi ?_⟩
    rcases hq with h | h | ⟨h, _⟩
    · exact Or.inl h
    · exact Or.inr h
    · cases h
  | cons x rest ih =>
    intro defs st1 st2 hsub hnf hsc hout hdisc hval
    have hxH : x ∈ head := hsub x (List.mem_cons_self ..)
    have hrestSub : ∀ y ∈ rest, y ∈ head := fun y hy => hsub y (List.mem_cons_of_mem x hy)
    simp only [checkNoFwdHeadRead] at hnf
    cases hg : m.insts[x]? with
    | none =>
      simp only [hg, Bool.true_and] at hnf
      have h1 : evalIrInst O mm m env prevBb1 st1 x = st1 := by unfold evalIrInst; simp [hg]
      have h2 : evalIrInst O mm m' env prevBb2 st2 x = st2 := by
        unfold evalIrInst; rw [hhead x hxH]; simp [hg]
      simp only [evalIrBlock, List.foldl_cons, h1, h2]
      have hr := ih defs st1 st2 hrestSub hnf hsc hout hdisc hval
      refine ⟨hr.1, hr.2.1, hr.2.2.1, fun id hi hq => hr.2.2.2 id hi ?_⟩
      rcases hq with h | h | ⟨hm, hlive⟩
      · exact Or.inl h
      · exact Or.inr (Or.inl h)
      · rcases List.mem_cons.mp hm with rfl | hmr
        · simp [isLiveNonVoid, hg] at hlive
        · exact Or.inr (Or.inr ⟨hmr, hlive⟩)
    | some inst =>
      simp only [hg] at hnf
      by_cases hd : inst.dead
      · simp only [hd, ↓reduceIte, Bool.true_and] at hnf
        have h1 : evalIrInst O mm m env prevBb1 st1 x = st1 := by unfold evalIrInst; simp [hg, hd]
        have h2 : evalIrInst O mm m' env prevBb2 st2 x = st2 := by
          unfold evalIrInst; rw [hhead x hxH]; simp [hg, hd]
        simp only [evalIrBlock, List.foldl_cons, h1, h2]
        have hr := ih defs st1 st2 hrestSub hnf hsc hout hdisc hval
        refine ⟨hr.1, hr.2.1, hr.2.2.1, fun id hi hq => hr.2.2.2 id hi ?_⟩
        rcases hq with h | h | ⟨hm, hlive⟩
        · exact Or.inl h
        · exact Or.inr (Or.inl h)
        · rcases List.mem_cons.mp hm with rfl | hmr
          · simp [isLiveNonVoid, hg, hd] at hlive
          · exact Or.inr (Or.inr ⟨hmr, hlive⟩)
      · simp only [hd, Bool.false_eq_true, ↓reduceIte, Bool.and_eq_true] at hnf
        have ⟨huses, hrestNf⟩ := hnf
        have ⟨hresEq, hpayPure⟩ : inst.result = x ∧ isPureSplittablePayload inst.payload = true := by
          rcases hpure x hxH inst hg with h | h
          · simp [hd] at h
          · exact h
        have hnotPhi : isPhiPayload inst.payload = false := by
          cases hpay : inst.payload <;> simp [isPureSplittablePayload, isPhiPayload, hpay] at hpayPure ⊢
        have huses' : ∀ u ∈ instNonPhiUses inst.payload, u < nInst ∧ (u ∉ head ∨ u ∈ defs) := by
          intro u hu
          have hmem := List.all_eq_true.mp huses u hu
          simp only [Bool.and_eq_true, decide_eq_true_eq, Bool.or_eq_true,
            Bool.not_eq_true', List.contains_eq_mem, decide_eq_false_iff_not] at hmem
          exact ⟨hsize ▸ hmem.1, hmem.2⟩
        have hstepEq :
            let s1 := evalIrInst O mm m env prevBb1 st1 x
            let s2 := evalIrInst O mm m' env prevBb2 st2 x
            s2.scratches = s1.scratches ∧ s2.outputs = s1.outputs ∧ s2.discarded = s1.discarded ∧
            (∀ id, id < nInst → (id ∉ head ∨ id ∈ x :: defs) → s2.vals id = s1.vals id) := by
          have hEv1 : evalIrInst O mm m env prevBb1 st1 x =
              evalIrInstNonPhi O mm m.toCfg (fun j => m.insts[j]?.map (·.ty)) env st1 inst := by
            unfold evalIrInst; rw [hg]
            rcases inst with ⟨r, ty, d, p⟩
            simp only at hd hnotPhi ⊢
            simp only [hd, Bool.false_eq_true, ↓reduceIte]
            cases p <;> simp [isPhiPayload] at hnotPhi ⊢
          have hEv2 : evalIrInst O mm m' env prevBb2 st2 x =
              evalIrInstNonPhi O mm m.toCfg (fun j => m'.insts[j]?.map (·.ty)) env st2
                { inst with payload := substPayload [] inst.payload } := by
            unfold evalIrInst; rw [hhead x hxH, hg, hcfg, substPayload_nil]
            rcases inst with ⟨r, ty, d, p⟩
            simp only at hd hnotPhi ⊢
            simp only [hd, Bool.false_eq_true, ↓reduceIte]
            cases p <;> simp [isPhiPayload] at hnotPhi ⊢
          rw [hEv1, hEv2]
          have hcore := evalIrInstNonPhi_subst_ok O mm m.toCfg
            (fun j => m.insts[j]?.map (·.ty)) (fun j => m'.insts[j]?.map (·.ty))
            [] env st1 st2 inst (fun id => id < nInst ∧ (id ∉ head ∨ id ∈ defs))
            hsc hout hdisc
            (fun u hu => hval u (huses' u hu).1 (huses' u hu).2)
            (fun u hu => hty u (huses' u hu).1)
            (fun id ⟨hi, hq⟩ => hval id hi hq)
            (by intro pr h; cases h) (by intro pr h; cases h)
          refine ⟨hcore.1, hcore.2.1, hcore.2.2.1, fun id hi hq => ?_⟩
          rcases hq with h | h
          · exact hcore.2.2.2.1 id ⟨hi, Or.inl h⟩
          · rcases List.mem_cons.mp h with rfl | hd'
            · have := hcore.2.2.2.2.2 hpayPure
              simpa only [substPayload_nil, hresEq] using this
            · exact hcore.2.2.2.1 id ⟨hi, Or.inr hd'⟩
        simp only [evalIrBlock, List.foldl_cons]
        have hr := ih (x :: defs) (evalIrInst O mm m env prevBb1 st1 x)
          (evalIrInst O mm m' env prevBb2 st2 x) hrestSub hrestNf
          hstepEq.1 hstepEq.2.1 hstepEq.2.2.1 hstepEq.2.2.2
        refine ⟨hr.1, hr.2.1, hr.2.2.1, fun id hi hq => hr.2.2.2 id hi ?_⟩
        rcases hq with h | h | ⟨hm, hlive⟩
        · exact Or.inl h
        · exact Or.inr (Or.inl (List.mem_cons_of_mem x h))
        · rcases List.mem_cons.mp hm with rfl | hmr
          · exact Or.inr (Or.inl (List.mem_cons_self ..))
          · exact Or.inr (Or.inr ⟨hmr, hlive⟩)

private theorem evalIrBlock_tail_sim (O : ExtOracle) (mm : MathMode) (m m' : IrModule)
    (env : RuntimeEnv) (prevBb1 prevBb2 nInst : Nat) (head : List Nat)
    (phiMap : List (Nat × Nat))
    (hcfg : m'.toCfg = m.toCfg)
    (hty : ∀ i, i < nInst → m'.insts[i]?.map (·.ty) = m.insts[i]?.map (·.ty))
    (hphiTy : ∀ pr ∈ phiMap, m'.insts[pr.2]?.map (·.ty) = m.insts[pr.1]?.map (·.ty))
    (hphiFstNd : (phiMap.map Prod.fst).Nodup)
    (hphiSub : ∀ pr ∈ phiMap, pr.1 ∈ head ∧ nInst ≤ pr.2) :
    ∀ (xs : List Nat) (st1 st2 : IrExecState),
      (∀ tid ∈ xs, tid ∉ head) →
      (∀ tid ∈ xs, ∀ inst, m.insts[tid]? = some inst →
        (inst.dead = true ∧ (m'.insts[tid]? = some inst)) ∨
        (inst.dead = false ∧ inst.result = tid ∧ tid < nInst ∧
         isPureSplittablePayload inst.payload = true ∧
         m'.insts[tid]? = some { inst with payload := substPayload phiMap inst.payload } ∧
         (∀ u ∈ instNonPhiUses inst.payload, u < nInst ∧ (u ∈ head → u ∈ phiMap.map Prod.fst)))) →
      (∀ tid ∈ xs, m.insts[tid]? = none → m'.insts[tid]? = none) →
      SimState nInst head st1 st2 →
      (∀ pr ∈ phiMap, st2.vals pr.2 = st1.vals pr.1) →
      let r1 := evalIrBlock O mm m env prevBb1 st1 xs
      let r2 := evalIrBlock O mm m' env prevBb2 st2 xs
      SimState nInst head r1 r2 ∧ (∀ pr ∈ phiMap, r2.vals pr.2 = r1.vals pr.1) := by
  intro xs
  induction xs with
  | nil => intro st1 st2 _ _ _ hs hp; exact ⟨hs, hp⟩
  | cons tid rest ih =>
    intro st1 st2 hdisj hinst hnone hs hp
    have htidNH : tid ∉ head := hdisj tid (List.mem_cons_self ..)
    have hrestD : ∀ t ∈ rest, t ∉ head := fun t ht => hdisj t (List.mem_cons_of_mem tid ht)
    have hrestI : ∀ t ∈ rest, ∀ inst, m.insts[t]? = some inst → _ :=
      fun t ht => hinst t (List.mem_cons_of_mem tid ht)
    have hrestN : ∀ t ∈ rest, m.insts[t]? = none → m'.insts[t]? = none :=
      fun t ht => hnone t (List.mem_cons_of_mem tid ht)
    simp only [evalIrBlock, List.foldl_cons]
    cases hg : m.insts[tid]? with
    | none =>
      have hg' := hnone tid (List.mem_cons_self ..) hg
      have h1 : evalIrInst O mm m env prevBb1 st1 tid = st1 := by unfold evalIrInst; simp [hg]
      have h2 : evalIrInst O mm m' env prevBb2 st2 tid = st2 := by unfold evalIrInst; simp [hg']
      rw [h1, h2]; exact ih st1 st2 hrestD hrestI hrestN hs hp
    | some inst =>
      rcases hinst tid (List.mem_cons_self ..) inst hg with ⟨hd, hg'⟩ | ⟨hd, hres, hlt, hpure, hg', huses⟩
      · have h1 : evalIrInst O mm m env prevBb1 st1 tid = st1 := by unfold evalIrInst; simp [hg, hd]
        have h2 : evalIrInst O mm m' env prevBb2 st2 tid = st2 := by unfold evalIrInst; simp [hg', hd]
        rw [h1, h2]; exact ih st1 st2 hrestD hrestI hrestN hs hp
      · have hnotPhi : isPhiPayload inst.payload = false := by
          cases hpay : inst.payload <;> simp [isPureSplittablePayload, isPhiPayload, hpay] at hpure ⊢
        have hEv1 : evalIrInst O mm m env prevBb1 st1 tid =
            evalIrInstNonPhi O mm m.toCfg (fun j => m.insts[j]?.map (·.ty)) env st1 inst := by
          unfold evalIrInst; simp only [hg, hd, Bool.false_eq_true, ↓reduceIte]
          cases hpay : inst.payload <;> simp [isPhiPayload, hpay] at hnotPhi ⊢
        have hEv2 : evalIrInst O mm m' env prevBb2 st2 tid =
            evalIrInstNonPhi O mm m.toCfg (fun j => m'.insts[j]?.map (·.ty)) env st2
              { inst with payload := substPayload phiMap inst.payload } := by
          unfold evalIrInst; rw [hg', hcfg]; simp only [hd, Bool.false_eq_true, ↓reduceIte]
          have hns : isPhiPayload (substPayload phiMap inst.payload) = false := by
            cases hpay : inst.payload <;> simp [substPayload, isPhiPayload, hpay] at hnotPhi ⊢
          cases hsp : substPayload phiMap inst.payload <;> simp [isPhiPayload, hsp] at hns ⊢
        have hValU : ∀ u ∈ instNonPhiUses inst.payload, st2.vals (substValId phiMap u) = st1.vals u := by
          intro u hu
          obtain ⟨huLt, huH⟩ := huses u hu
          by_cases hmem : u ∈ head
          · obtain ⟨pr, hpr, hpr1⟩ := List.mem_map.mp (huH hmem)
            rcases pr with ⟨pv, pp⟩; dsimp only at hpr1; subst hpr1
            rw [substValId_of_mem hphiFstNd hpr]; exact hp (pv, pp) hpr
          · have hni : u ∉ phiMap.map Prod.fst := fun hm => by
              obtain ⟨pr, hpr, hpr1⟩ := List.mem_map.mp hm
              exact hmem (hpr1 ▸ (hphiSub pr hpr).1)
            rw [substValId_of_not_in hni]; exact hs.2.2.2 u huLt hmem
        have hTyU : ∀ u ∈ instNonPhiUses inst.payload,
            m'.insts[substValId phiMap u]?.map (·.ty) = m.insts[u]?.map (·.ty) := by
          intro u hu
          obtain ⟨huLt, huH⟩ := huses u hu
          by_cases hmem : u ∈ head
          · obtain ⟨pr, hpr, hpr1⟩ := List.mem_map.mp (huH hmem)
            rcases pr with ⟨pv, pp⟩; dsimp only at hpr1; subst hpr1
            rw [substValId_of_mem hphiFstNd hpr]; exact hphiTy (pv, pp) hpr
          · have hni : u ∉ phiMap.map Prod.fst := fun hm => by
              obtain ⟨pr, hpr, hpr1⟩ := List.mem_map.mp hm
              exact hmem (hpr1 ▸ (hphiSub pr hpr).1)
            rw [substValId_of_not_in hni]; exact hty u huLt
        have hPhiOk : ∀ pr ∈ phiMap, pr.1 ≠ inst.result ∧ pr.2 ≠ inst.result := by
          intro pr hpr
          obtain ⟨hpH, hpGe⟩ := hphiSub pr hpr
          exact ⟨fun he => htidNH (by rw [← hres, ← he]; exact hpH),
                 fun he => by rw [hres] at he; omega⟩
        rw [hEv1, hEv2]
        have hcore := evalIrInstNonPhi_subst_ok O mm m.toCfg
          (fun j => m.insts[j]?.map (·.ty)) (fun j => m'.insts[j]?.map (·.ty))
          phiMap env st1 st2 inst (fun id => id < nInst ∧ id ∉ head)
          hs.1 hs.2.1 hs.2.2.1 hValU hTyU
          (fun id ⟨hi, hnh⟩ => hs.2.2.2 id hi hnh) hPhiOk hp
        exact ih _ _ hrestD hrestI hrestN
          ⟨hcore.1, hcore.2.1, hcore.2.2.1, fun id hi hnh => hcore.2.2.2.1 id ⟨hi, hnh⟩⟩
          hcore.2.2.2.2.1

private theorem find?_remap_phi_eq (nBlk condBb thenBb eBb joinBb then1Bb blockId : Nat)
    (phiMap : List (Nat × Nat)) (inc : List (Nat × Nat))
    (_hc : condBb < nBlk) (_ht : thenBb < nBlk) (hct : condBb ≠ thenBb)
    (hj : nBlk ≤ joinBb) (ht1 : nBlk ≤ then1Bb)
    (hjt : joinBb ≠ then1Bb)
    (hinc : ∀ pr ∈ inc, pr.1 < nBlk)
    (prevBb prevBb' : Nat)
    (hprev : (prevBb = thenBb ∧ prevBb' = then1Bb) ∨
             (blockId = eBb ∧ prevBb = condBb ∧ prevBb' = joinBb) ∨
             (prevBb < nBlk ∧ prevBb ≠ thenBb ∧ ¬(blockId = eBb ∧ prevBb = condBb) ∧ prevBb' = prevBb)) :
    (inc.map (fun (pred, val) =>
      if pred == thenBb then (then1Bb, substValId phiMap val)
      else if blockId == eBb && pred == condBb then (joinBb, val)
      else (pred, val))).find? (fun e => e.1 == prevBb') =
    (inc.find? (fun e => e.1 == prevBb)).map (fun (_, val) =>
      if prevBb == thenBb then (then1Bb, substValId phiMap val)
      else if blockId == eBb && prevBb == condBb then (joinBb, val)
      else (prevBb, val)) := by
  induction inc with
  | nil => simp
  | cons p rest ih =>
    rcases p with ⟨pr, v⟩
    have hprLt : pr < nBlk := hinc (pr, v) (List.mem_cons_self ..)
    have hih := ih (fun q hq => hinc q (List.mem_cons_of_mem (pr, v) hq))
    simp only [List.map_cons, List.find?_cons]
    rcases hprev with ⟨hpt, hpt1⟩ | ⟨hbe, hpc, hpj⟩ | ⟨hpLt, hpNT, hpNC, hpp⟩
    · rw [hpt, hpt1] at hih ⊢
      by_cases h1 : pr = thenBb
      · rw [h1]; simp only [beq_self_eq_true, ↓reduceIte, Option.map_some]
      · have hne1 : (pr == thenBb) = false := beq_false_of_ne h1
        by_cases h2 : (blockId == eBb && pr == condBb) = true
        · have hne2 : (joinBb == then1Bb) = false := beq_false_of_ne hjt
          simp only [hne1, h2, hne2, Bool.false_eq_true, ↓reduceIte]; exact hih
        · have hne2 : (pr == then1Bb) = false := beq_false_of_ne (by omega)
          simp only [hne1, h2, hne2, Bool.false_eq_true, ↓reduceIte]; exact hih
    · rw [hbe, hpc, hpj] at hih ⊢
      by_cases h1 : pr = thenBb
      · rw [h1]
        have hne1 : (then1Bb == joinBb) = false := beq_false_of_ne (Ne.symm hjt)
        have hne2 : (thenBb == condBb) = false := beq_false_of_ne hct.symm
        simp only [beq_self_eq_true, hne1, hne2, ↓reduceIte]
        simpa only [beq_self_eq_true, hne2, ↓reduceIte] using hih
      · have hne1 : (pr == thenBb) = false := beq_false_of_ne h1
        by_cases h2 : pr = condBb
        · rw [h2]
          have hct' : (condBb == thenBb) = false := beq_false_of_ne hct
          simp only [hct', beq_self_eq_true, Bool.and_self, Bool.false_eq_true, ↓reduceIte, Option.map_some]
        · have hne2 : (pr == condBb) = false := beq_false_of_ne h2
          have hne3 : (pr == joinBb) = false := beq_false_of_ne (by omega)
          simp only [hne1, hne2, hne3, Bool.and_false, Bool.false_eq_true, ↓reduceIte]; exact hih
    · rw [hpp] at hih ⊢
      by_cases h1 : pr = thenBb
      · rw [h1]
        have hne1 : (then1Bb == prevBb) = false := beq_false_of_ne (by omega)
        have hne2 : (thenBb == prevBb) = false := beq_false_of_ne (Ne.symm hpNT)
        simp only [beq_self_eq_true, hne1, hne2, ↓reduceIte]; exact hih
      · have hne1 : (pr == thenBb) = false := beq_false_of_ne h1
        by_cases h2 : (blockId == eBb && pr == condBb) = true
        · have hne2 : (joinBb == prevBb) = false := beq_false_of_ne (by omega)
          have hne3 : (pr == prevBb) = false := beq_false_of_ne (fun he => by
            subst he; simp only [Bool.and_eq_true, beq_iff_eq] at h2; exact hpNC h2)
          simp only [hne1, h2, hne2, hne3, Bool.false_eq_true, ↓reduceIte]; exact hih
        · have h2f : (blockId == eBb && pr == condBb) = false := Bool.eq_false_iff.mpr h2
          simp only [hne1, h2f, Bool.false_eq_true, ↓reduceIte]
          by_cases h3 : (pr == prevBb) = true
          · rw [eq_of_beq h3] at hne1 h2f ⊢
            simp only [beq_self_eq_true, ↓reduceIte, Option.map_some, hne1, h2f, Bool.false_eq_true]
          · simp only [h3]; exact hih

private theorem evalIrBlock_remapped_sim (O : ExtOracle) (mm : MathMode) (m m' : IrModule)
    (env : RuntimeEnv) (nBlk nInst condBb thenBb eBb joinBb then1Bb blockId : Nat)
    (head : List Nat) (phiMap : List (Nat × Nat))
    (prevBb prevBb' : Nat)
    (hcfg : m'.toCfg = m.toCfg)
    (hty : ∀ i, i < nInst → m'.insts[i]?.map (·.ty) = m.insts[i]?.map (·.ty))
    (hc : condBb < nBlk) (ht : thenBb < nBlk) (hct : condBb ≠ thenBb)
    (hj : nBlk ≤ joinBb) (ht1 : nBlk ≤ then1Bb)
    (hjt : joinBb ≠ then1Bb)
    (hphiFstNd : (phiMap.map Prod.fst).Nodup)
    (hphiSub : ∀ pr ∈ phiMap, pr.1 ∈ head ∧ nInst ≤ pr.2)
    (hprev : (prevBb = thenBb ∧ prevBb' = then1Bb) ∨
             (blockId = eBb ∧ prevBb = condBb ∧ prevBb' = joinBb) ∨
             (prevBb < nBlk ∧ prevBb ≠ thenBb ∧ ¬(blockId = eBb ∧ prevBb = condBb) ∧ prevBb' = prevBb)) :
    ∀ (xs : List Nat) (st1 st2 : IrExecState),
      (∀ id ∈ xs, id < nInst ∧ id ∉ head) →
      (∀ id ∈ xs, ∀ inst, m.insts[id]? = some inst →
        (inst.dead = true ∧ m'.insts[id]? = some inst) ∨
        (inst.dead = false ∧ inst.result = id ∧
         match inst.payload with
         | .phi inc =>
           m'.insts[id]? = some (remapExistingPhi condBb thenBb eBb joinBb then1Bb phiMap blockId inst) ∧
           (∀ pr ∈ inc, pr.1 < nBlk ∧ pr.2 < nInst) ∧
           (∀ u, (prevBb, u) ∈ inc →
             if prevBb = thenBb then (u ∈ head → u ∈ phiMap.map Prod.fst) else u ∉ head)
         | pay =>
           m'.insts[id]? = some inst ∧
           (∀ u ∈ instNonPhiUses pay, u < nInst ∧ u ∉ head))) →
      (∀ id ∈ xs, m.insts[id]? = none → m'.insts[id]? = none) →
      SimState nInst head st1 st2 →
      (prevBb = thenBb → ∀ pr ∈ phiMap, st2.vals pr.2 = st1.vals pr.1) →
      let r1 := evalIrBlock O mm m env prevBb st1 xs
      let r2 := evalIrBlock O mm m' env prevBb' st2 xs
      SimState nInst head r1 r2 ∧
      (prevBb = thenBb → ∀ pr ∈ phiMap, r2.vals pr.2 = r1.vals pr.1) := by
  intro xs
  induction xs with
  | nil => intro st1 st2 _ _ _ hs hp; exact ⟨hs, hp⟩
  | cons id rest ih =>
    intro st1 st2 hbnd hinst hnone hs hp
    have ⟨idLt, idNH⟩ := hbnd id (List.mem_cons_self ..)
    have hrestB : ∀ x ∈ rest, x < nInst ∧ x ∉ head := fun x hx => hbnd x (List.mem_cons_of_mem id hx)
    have hrestI : ∀ x ∈ rest, ∀ inst, m.insts[x]? = some inst → _ :=
      fun x hx => hinst x (List.mem_cons_of_mem id hx)
    have hrestN : ∀ x ∈ rest, m.insts[x]? = none → m'.insts[x]? = none :=
      fun x hx => hnone x (List.mem_cons_of_mem id hx)
    simp only [evalIrBlock, List.foldl_cons]
    cases hg : m.insts[id]? with
    | none =>
      have hg' := hnone id (List.mem_cons_self ..) hg
      have h1 : evalIrInst O mm m env prevBb st1 id = st1 := by unfold evalIrInst; simp [hg]
      have h2 : evalIrInst O mm m' env prevBb' st2 id = st2 := by unfold evalIrInst; simp [hg']
      rw [h1, h2]; exact ih st1 st2 hrestB hrestI hrestN hs hp
    | some inst =>
      rcases hinst id (List.mem_cons_self ..) inst hg with ⟨hd, hg'⟩ | ⟨hd, hres, hpayOk⟩
      · have h1 : evalIrInst O mm m env prevBb st1 id = st1 := by unfold evalIrInst; simp [hg, hd]
        have h2 : evalIrInst O mm m' env prevBb' st2 id = st2 := by unfold evalIrInst; simp [hg', hd]
        rw [h1, h2]; exact ih st1 st2 hrestB hrestI hrestN hs hp
      · cases hpay : inst.payload with
        | phi inc =>
          simp only [hpay] at hpayOk
          obtain ⟨hg', hincBnd, hincOk⟩ := hpayOk
          have hrem : remapExistingPhi condBb thenBb eBb joinBb then1Bb phiMap blockId inst =
              { inst with payload := .phi (inc.map fun (pred, val) =>
                if pred == thenBb then (then1Bb, substValId phiMap val)
                else if blockId == eBb && pred == condBb then (joinBb, val)
                else (pred, val)) } := by
            simp [remapExistingPhi, hpay]
          rw [hrem] at hg'
          have hfind := find?_remap_phi_eq nBlk condBb thenBb eBb joinBb then1Bb blockId phiMap inc
            hc ht hct hj ht1 hjt (fun pr hpr => (hincBnd pr hpr).1) prevBb prevBb' hprev
          have h1 : evalIrInst O mm m env prevBb st1 id =
              match inc.find? (fun e => e.1 == prevBb) with
              | some (_, v) => { st1 with vals := setVal st1.vals id (st1.vals v) }
              | none => st1 := by
            unfold evalIrInst; rw [hg]; simp only [hd, hpay, hres, Bool.false_eq_true, ↓reduceIte]
            cases inc.find? (fun e => e.1 == prevBb) <;> rfl
          have h2 : evalIrInst O mm m' env prevBb' st2 id =
              match (inc.find? (fun e => e.1 == prevBb)).map (fun (_, v) =>
                if prevBb == thenBb then (then1Bb, substValId phiMap v)
                else if blockId == eBb && prevBb == condBb then (joinBb, v)
                else (prevBb, v)) with
              | some (_, v') => { st2 with vals := setVal st2.vals id (st2.vals v') }
              | none => st2 := by
            unfold evalIrInst; rw [hg']; simp only [hd, hres, hfind, Bool.false_eq_true, ↓reduceIte]
            cases (inc.find? (fun e => e.1 == prevBb)).map (fun (_, v) =>
                if prevBb == thenBb then (then1Bb, substValId phiMap v)
                else if blockId == eBb && prevBb == condBb then (joinBb, v)
                else (prevBb, v)) <;> rfl
          rw [h1, h2]
          cases hf : inc.find? (fun e => e.1 == prevBb) with
          | none => exact ih st1 st2 hrestB hrestI hrestN hs hp
          | some pr =>
            rcases pr with ⟨fp, fv⟩
            have hfp : fp = prevBb := eq_of_beq (List.find?_eq_some_iff_append.mp hf).1
            subst fp
            have hmem : (prevBb, fv) ∈ inc := List.mem_of_find?_eq_some hf
            have hfvLt : fv < nInst := (hincBnd (prevBb, fv) hmem).2
            simp only [Option.map_some]
            have hveq : st2.vals (if prevBb == thenBb then substValId phiMap fv else fv) = st1.vals fv := by
              by_cases hpt : prevBb = thenBb
              · simp only [hpt, beq_self_eq_true, ↓reduceIte]
                have hok := hincOk fv hmem; simp only [hpt, ↓reduceIte] at hok
                by_cases hfvH : fv ∈ head
                · obtain ⟨q, hq, hq1⟩ := List.mem_map.mp (hok hfvH)
                  rcases q with ⟨qv, qp⟩; dsimp only at hq1; subst qv
                  rw [substValId_of_mem hphiFstNd hq]; exact hp hpt (fv, qp) hq
                · have hni : fv ∉ phiMap.map Prod.fst := fun hm => by
                    obtain ⟨q, hq, hq1⟩ := List.mem_map.mp hm
                    exact hfvH (hq1 ▸ (hphiSub q hq).1)
                  rw [substValId_of_not_in hni]; exact hs.2.2.2 fv hfvLt hfvH
              · simp only [beq_false_of_ne hpt, Bool.false_eq_true, ↓reduceIte]
                have hok := hincOk fv hmem; simp only [hpt, ↓reduceIte] at hok
                exact hs.2.2.2 fv hfvLt hok
            have hveq' : (if prevBb == thenBb then st2.vals (substValId phiMap fv)
                else if blockId == eBb && prevBb == condBb then st2.vals fv
                else st2.vals fv) = st1.vals fv := by
              by_cases hpt : prevBb = thenBb
              · simpa [hpt] using hveq
              · by_cases hbc : blockId == eBb && prevBb == condBb <;> simpa [hpt, hbc] using hveq
            have hrhs : st2.vals (if prevBb == thenBb then (then1Bb, substValId phiMap fv)
                else if blockId == eBb && prevBb == condBb then (joinBb, fv)
                else (prevBb, fv)).2 = st1.vals fv := by
              by_cases hpt : prevBb = thenBb
              · simpa [hpt] using hveq'
              · by_cases hbc : blockId == eBb && prevBb == condBb <;> simpa [hpt, hbc] using hveq'
            apply ih _ _ hrestB hrestI hrestN
            · refine ⟨hs.1, hs.2.1, hs.2.2.1, fun x hx hxh => ?_⟩
              by_cases he : x = id
              · subst he; simp only [setVal, beq_self_eq_true, ↓reduceIte]; exact hrhs
              · simp [setVal, he, hs.2.2.2 x hx hxh]
            · intro hpt q hq
              obtain ⟨hqH, hqGe⟩ := hphiSub q hq
              have hne1 : q.1 ≠ id := fun he => idNH (he ▸ hqH)
              have hne2 : q.2 ≠ id := by omega
              simp [setVal, hne1, hne2, hp hpt q hq]
        | _ =>
          have hnotPhi : isPhiPayload inst.payload = false := by
            simp [isPhiPayload, hpay]
          simp only [hpay] at hpayOk
          obtain ⟨hg', huses⟩ := hpayOk
          have hEv1 : evalIrInst O mm m env prevBb st1 id =
              evalIrInstNonPhi O mm m.toCfg (fun j => m.insts[j]?.map (·.ty)) env st1 inst := by
            unfold evalIrInst; rw [hg]
            rcases inst with ⟨r, ty, d, p⟩
            simp only at hd hpay ⊢
            simp only [hd, Bool.false_eq_true, ↓reduceIte]
            cases p <;> simp [isPhiPayload] at hnotPhi ⊢
          have hEv2 : evalIrInst O mm m' env prevBb' st2 id =
              evalIrInstNonPhi O mm m.toCfg (fun j => m'.insts[j]?.map (·.ty)) env st2
                { inst with payload := substPayload [] inst.payload } := by
            unfold evalIrInst; rw [hg', hcfg, substPayload_nil]
            rcases inst with ⟨r, ty, d, p⟩
            simp only at hd hpay ⊢
            simp only [hd, Bool.false_eq_true, ↓reduceIte]
            cases p <;> simp [isPhiPayload] at hnotPhi ⊢
          rw [hEv1, hEv2]
          have hcore := evalIrInstNonPhi_subst_ok O mm m.toCfg
            (fun j => m.insts[j]?.map (·.ty)) (fun j => m'.insts[j]?.map (·.ty))
            [] env st1 st2 inst (fun x => x < nInst ∧ x ∉ head)
            hs.1 hs.2.1 hs.2.2.1
            (fun u hu => by
              have ⟨huLt, huNH⟩ := huses u (by simpa [hpay] using hu)
              exact hs.2.2.2 u huLt huNH)
            (fun u hu => hty u (huses u (by simpa [hpay] using hu)).1)
            (fun x ⟨hx, hnh⟩ => hs.2.2.2 x hx hnh)
            (by intro pr h; cases h) (by intro pr h; cases h)
          apply ih _ _ hrestB hrestI hrestN
          · exact ⟨hcore.1, hcore.2.1, hcore.2.2.1, fun x hx hxh => hcore.2.2.2.1 x ⟨hx, hxh⟩⟩
          · intro hpt
            have hsubId : ∀ u ∈ instNonPhiUses inst.payload, substValId phiMap u = u := fun u hu => by
              have ⟨_, huNH⟩ := huses u (by simpa [hpay] using hu)
              exact substValId_of_not_in (fun hm => by
                obtain ⟨pr, hpr, hpr1⟩ := List.mem_map.mp hm
                exact huNH (hpr1 ▸ (hphiSub pr hpr).1))
            have hpayEq : substPayload phiMap inst.payload = inst.payload :=
              substPayload_id_of_all phiMap inst.payload hsubId
            have hcoreP := evalIrInstNonPhi_subst_ok O mm m.toCfg
              (fun j => m.insts[j]?.map (·.ty)) (fun j => m'.insts[j]?.map (·.ty))
              phiMap env st1 st2 inst (fun _ => False)
              hs.1 hs.2.1 hs.2.2.1
              (fun u hu => by
                rw [hsubId u hu]
                have ⟨huLt, huNH⟩ := huses u (by simpa [hpay] using hu)
                exact hs.2.2.2 u huLt huNH)
              (fun u hu => by
                rw [hsubId u hu]
                exact hty u (huses u (by simpa [hpay] using hu)).1)
              (fun _ h => h.elim)
              (fun pr hpr => by
                obtain ⟨hqH, hqGe⟩ := hphiSub pr hpr
                exact ⟨by rw [hres]; exact fun he => idNH (he ▸ hqH), by rw [hres]; omega⟩)
              (hp hpt)
            simpa only [substPayload_nil, hpayEq] using hcoreP.2.2.2.2.1

private theorem evalIrFrom_split_sim (O : ExtOracle) (mm : MathMode) (m m' : IrModule)
    (env : RuntimeEnv) (nBlk nInst condBb thenBb _cutPos cond eBb mergeBb joinBb then1Bb : Nat)
    (head tail zeroPrependIds : List Nat) (phiMap : List (Nat × Nat))
    (hcfg : m'.toCfg = m.toCfg)
    (hexVs : m'.extraVsPosField = m.extraVsPosField)
    (hexFs : m'.extraFsColorField = m.extraFsColorField)
    (houtCnt : m'.outFieldCount = m.outFieldCount)
    (_hnBlk : m.blocks.size = nBlk) (hnInst : m.insts.size = nInst)
    (hjoinEq : joinBb = nBlk) (hthen1Eq : then1Bb = nBlk + 1)
    (hcLt : condBb < nBlk) (htLt : thenBb < nBlk) (heLt : eBb < nBlk) (hmLt : mergeBb < nBlk)
    (_htNe0 : thenBb ≠ 0) (hcNeT : condBb ≠ thenBb) (heNeT : eBb ≠ thenBb)
    (heNe0 : eBb ≠ 0) (heNeC : eBb ≠ condBb)
    (hmNe0 : mergeBb ≠ 0) (hmNeT : mergeBb ≠ thenBb) (hmNeC : mergeBb ≠ condBb)
    (hcondLt : cond < nInst) (hcondNH : cond ∉ head)
    (htailNH : ∀ tid ∈ tail, tid ∉ head)
    (_htailNd : tail.Nodup)
    (hheadPure : ∀ i ∈ head, ∀ inst, m.insts[i]? = some inst →
      inst.dead = true ∨ (inst.result = i ∧ isPureSplittablePayload inst.payload = true))
    (hheadNoFwd : checkNoFwdHeadRead m head [] head = true)
    (hheadEq : ∀ i ∈ head, m'.insts[i]? = m.insts[i]?)
    (hty : ∀ i, i < nInst → m'.insts[i]?.map (·.ty) = m.insts[i]?.map (·.ty))
    (hphiTy : ∀ pr ∈ phiMap, m'.insts[pr.2]?.map (·.ty) = m.insts[pr.1]?.map (·.ty))
    (hphiFstNd : (phiMap.map Prod.fst).Nodup)
    (hphiSndNd : (phiMap.map Prod.snd).Nodup)
    (hphiSub : ∀ pr ∈ phiMap, pr.1 ∈ head ∧ nInst ≤ pr.2)
    (hphiLive : ∀ pr ∈ phiMap, isLiveNonVoid m pr.1 = true)
    (hphiMapOk : ∀ pr ∈ phiMap, pr.1 < nInst ∧ nInst ≤ pr.2 ∧
      ∃ ty zId, m'.insts[pr.2]? = some {
        result := pr.2, ty := ty, dead := false,
        payload := .phi [(thenBb, pr.1), (condBb, zId)]
      })
    (hzeroOk : ∀ z ∈ zeroPrependIds, nInst ≤ z ∧ ∃ inst, m'.insts[z]? = some inst ∧
      inst.result = z ∧ isZeroInitPayload inst.payload = true)
    (htailInst : ∀ tid ∈ tail, ∀ inst, m.insts[tid]? = some inst →
      (inst.dead = true ∧ m'.insts[tid]? = some inst) ∨
      (inst.dead = false ∧ inst.result = tid ∧ tid < nInst ∧
       isPureSplittablePayload inst.payload = true ∧
       m'.insts[tid]? = some { inst with payload := substPayload phiMap inst.payload } ∧
       (∀ u ∈ instNonPhiUses inst.payload, u < nInst ∧ (u ∈ head → u ∈ phiMap.map Prod.fst))))
    (htailNone : ∀ tid ∈ tail, m.insts[tid]? = none → m'.insts[tid]? = none)
    (hblkInstOk : ∀ b < nBlk, ∀ bb, m.blocks[b]? = some bb → b ≠ thenBb →
      (∀ id ∈ bb.insts, id < nInst ∧ id ∉ head) ∧
      (∀ id ∈ bb.insts, ∀ inst, m.insts[id]? = some inst →
        (inst.dead = true ∧ m'.insts[id]? = some inst) ∨
        (inst.dead = false ∧ inst.result = id ∧
         match inst.payload with
         | .phi inc =>
           m'.insts[id]? = some (remapExistingPhi condBb thenBb eBb joinBb then1Bb phiMap b inst) ∧
           (∀ pr ∈ inc, pr.1 < nBlk ∧ pr.2 < nInst) ∧
           (∀ u, ∀ p, (p, u) ∈ inc →
             if b = mergeBb ∧ p = thenBb then (u ∈ head → u ∈ phiMap.map Prod.fst) else u ∉ head)
         | pay =>
           m'.insts[id]? = some inst ∧
           (∀ u ∈ instNonPhiUses pay, u < nInst ∧ u ∉ head))) ∧
      (∀ id ∈ bb.insts, m.insts[id]? = none → m'.insts[id]? = none))
    (hblkTermOk : ∀ b < nBlk, ∀ bb, m.blocks[b]? = some bb →
      (∀ s ∈ irTermSuccs bb.term, s < nBlk ∧ s ≠ 0 ∧ (s = thenBb → b = condBb)) ∧
      (∀ r ∈ irTermReads bb.term, r < nInst ∧ r ∉ head))
    (hbCond : ∃ cbb, m.blocks[condBb]? = some cbb ∧ cbb.term = .condBr cond thenBb eBb ∧
      m'.blocks[condBb]? = some { cbb with
        insts := if condBb = 0 then zeroPrependIds ++ cbb.insts else cbb.insts
        term := .condBr cond thenBb joinBb })
    (hbThen : ∃ tbb, m.blocks[thenBb]? = some tbb ∧ tbb.insts = head ++ tail ∧ tbb.term = .br mergeBb ∧
      m'.blocks[thenBb]? = some { id := thenBb, insts := head, term := .br joinBb })
    (hbJoin : m'.blocks[joinBb]? = some { id := joinBb, insts := phiMap.map Prod.snd, term := .condBr cond then1Bb eBb })
    (hbThen1 : m'.blocks[then1Bb]? = some { id := then1Bb, insts := tail, term := .br mergeBb })
    (hbOther : ∀ b < nBlk, b ≠ condBb → b ≠ thenBb →
      ∀ bb, m.blocks[b]? = some bb →
        m'.blocks[b]? = some { bb with insts := if b = 0 then zeroPrependIds ++ bb.insts else bb.insts }) :
    ∀ (fuel curBb prevBb : Nat) (st1 st2 : IrExecState) (obs : FinalObs),
      curBb < nBlk → curBb ≠ thenBb → prevBb < nBlk → prevBb ≠ thenBb →
      (curBb = eBb → prevBb ≠ condBb) →
      SimState nInst head st1 st2 →
      evalIrFrom O mm m env fuel curBb prevBb st1 = .done obs →
      evalIrFrom O mm m' env (2 * fuel + 1) curBb prevBb st2 = .done obs := by
  intro fuel
  induction fuel using Nat.strongRecOn with
  | ind fuel ih =>
  cases fuel with
  | zero => intro _ _ _ _ _ _ _ _ _ _ _ h; cases h
  | succ k =>
    intro curBb prevBb st1 st2 obs hcur hcurNT hprev hprevNT hprevNC hsim hrun
    have hrunStep : ∀ (bb : IrBlock), m.blocks[curBb]? = some bb →
        let st1' := evalIrBlock O mm m env prevBb st1 bb.insts
        (match bb.term with
         | .ret => EvalResult.done { outputs := finalizeIrOutputs m st1'.outputs, discarded := st1'.discarded }
         | .br tgt => evalIrFrom O mm m env k tgt curBb st1'
         | .condBr c t e =>
           evalIrFrom O mm m env k (if scalarBool (st1'.vals c) 0 then t else e) curBb st1')
        = .done obs := by
      intro bb hbb; unfold evalIrFrom at hrun; simp only [hbb] at hrun; exact hrun
    have hfinalize : ∀ (s1 s2 : IrExecState), s2.outputs = s1.outputs → s2.discarded = s1.discarded →
        FinalObs.mk (finalizeIrOutputs m' s2.outputs) s2.discarded =
        FinalObs.mk (finalizeIrOutputs m s1.outputs) s1.discarded := by
      intro s1 s2 ho hd
      simp [finalizeIrOutputs, hexVs, hexFs, houtCnt, ho, hd]
    by_cases hcurC : curBb = condBb
    · subst curBb
      obtain ⟨cbb, hgetC, htermC, hgetC'⟩ := hbCond
      obtain ⟨tbb, hgetT, htInst, htermT, hgetT'⟩ := hbThen
      have hcbOk := hblkInstOk condBb hcLt cbb hgetC hcNeT
      have hst2Zero : SimState nInst head st1
          (if condBb = 0 then evalIrBlock O mm m' env prevBb st2 zeroPrependIds else st2) := by
        split
        · have hz := evalIrBlock_zeroPrepend O mm m' env prevBb nInst zeroPrependIds st2 hzeroOk
          exact ⟨hz.1.trans hsim.1, hz.2.1.trans hsim.2.1, hz.2.2.1.trans hsim.2.2.1,
                 fun id hi hnh => (hz.2.2.2 id hi).trans (hsim.2.2.2 id hi hnh)⟩
        · exact hsim
      have hcondBlockEq :
          evalIrBlock O mm m' env prevBb st2
            (if condBb = 0 then zeroPrependIds ++ cbb.insts else cbb.insts) =
          evalIrBlock O mm m' env prevBb
            (if condBb = 0 then evalIrBlock O mm m' env prevBb st2 zeroPrependIds else st2)
            cbb.insts := by
        split <;> simp [evalIrBlock_append]
      have hcsim := (evalIrBlock_remapped_sim O mm m m' env nBlk nInst condBb thenBb eBb joinBb then1Bb
        condBb head phiMap prevBb prevBb hcfg hty hcLt htLt hcNeT (by omega) (by omega) (by omega)
        hphiFstNd hphiSub (Or.inr (Or.inr ⟨hprev, hprevNT, fun h => hprevNC h.1 h.2, rfl⟩))
        cbb.insts st1 _ hcbOk.1
        (fun id hid inst hg => by
          rcases hcbOk.2.1 id hid inst hg with h | ⟨hd, hr, hp⟩
          · exact Or.inl h
          · refine Or.inr ⟨hd, hr, ?_⟩
            cases hpay : inst.payload with
            | phi inc =>
              simp only [hpay] at hp
              exact ⟨hp.1, hp.2.1, fun u hu => by
                have := hp.2.2 u prevBb hu
                simpa only [hprevNT, and_false, ↓reduceIte] using this⟩
            | _ => simp only [hpay] at hp; exact hp)
        hcbOk.2.2 hst2Zero (fun h => absurd h hprevNT)).1
      rw [← hcondBlockEq] at hcsim
      let st1c := evalIrBlock O mm m env prevBb st1 cbb.insts
      let st2c := evalIrBlock O mm m' env prevBb st2
        (if condBb = 0 then zeroPrependIds ++ cbb.insts else cbb.insts)
      have hcondEq : st2c.vals cond = st1c.vals cond := hcsim.2.2.2 cond hcondLt hcondNH
      have hrunC := hrunStep cbb hgetC
      dsimp only at hrunC; rw [htermC] at hrunC
      cases hbr : scalarBool (st1c.vals cond) 0
      · -- FALSE branch: condBb -> joinBb -> eBb
        cases k with
        | zero => cases hrunC
        | succ k1 =>
          have hrunE : evalIrFrom O mm m env (k1 + 1) eBb condBb st1c = .done obs := by
            simpa only [st1c, hbr, Bool.false_eq_true, ↓reduceIte] using hrunC
          unfold evalIrFrom at hrunE
          obtain ⟨ebb, hgetE⟩ : ∃ ebb, m.blocks[eBb]? = some ebb := by
            cases h : m.blocks[eBb]? with | none => simp [h] at hrunE | some eb => exact ⟨eb, rfl⟩
          have hgetE' := hbOther eBb heLt heNeC heNeT ebb hgetE
          have hgetE'' : m'.blocks[eBb]? = some ebb := by simpa [heNe0] using hgetE'
          have hjs := evalIrBlock_joinPhis_false O mm m' env nInst condBb thenBb phiMap st2c hcNeT.symm
            (fun pr hpr => let ⟨_, h2, h3⟩ := hphiMapOk pr hpr; ⟨h2, h3⟩)
          let st2j := evalIrBlock O mm m' env condBb st2c (phiMap.map Prod.snd)
          have hjsim : SimState nInst head st1c st2j :=
            ⟨hjs.1.trans hcsim.1, hjs.2.1.trans hcsim.2.1, hjs.2.2.1.trans hcsim.2.2.1,
             fun id hi hnh => (hjs.2.2.2 id hi).trans (hcsim.2.2.2 id hi hnh)⟩
          have heOk := hblkInstOk eBb heLt ebb hgetE heNeT
          have hesim := (evalIrBlock_remapped_sim O mm m m' env nBlk nInst condBb thenBb eBb joinBb then1Bb
            eBb head phiMap condBb joinBb hcfg hty hcLt htLt hcNeT (by omega) (by omega) (by omega)
            hphiFstNd hphiSub (Or.inr (Or.inl ⟨rfl, rfl, rfl⟩))
            ebb.insts st1c st2j heOk.1
            (fun id hid inst hg => by
              rcases heOk.2.1 id hid inst hg with h | ⟨hd, hr, hp⟩
              · exact Or.inl h
              · refine Or.inr ⟨hd, hr, ?_⟩
                cases hpay : inst.payload with
                | phi inc =>
                  simp only [hpay] at hp
                  exact ⟨hp.1, hp.2.1, fun u hu => by
                    have := hp.2.2 u condBb hu
                    simpa only [hcNeT, and_false, ↓reduceIte] using this⟩
                | _ => simp only [hpay] at hp; exact hp)
            heOk.2.2 hjsim (fun h => absurd h hcNeT)).1
          let st1e := evalIrBlock O mm m env condBb st1c ebb.insts
          let st2e := evalIrBlock O mm m' env joinBb st2j ebb.insts
          have heTerm := hblkTermOk eBb heLt ebb hgetE
          have hcondJ : st2j.vals cond = st1c.vals cond := hjsim.2.2.2 cond hcondLt hcondNH
          rw [show 2 * (k1 + 1 + 1) + 1 = ((2 * k1 + 1) + 1) + 3 by omega]
          unfold evalIrFrom; simp only [hgetC']
          rw [show scalarBool (st2c.vals cond) 0 = false by rw [hcondEq, hbr]]
          simp only [Bool.false_eq_true, ↓reduceIte]
          unfold evalIrFrom; simp only [hbJoin]
          rw [show scalarBool (st2j.vals cond) 0 = false by rw [hcondJ, hbr]]
          simp only [Bool.false_eq_true, ↓reduceIte]
          unfold evalIrFrom; simp only [hgetE'']
          simp only [hgetE] at hrunE
          cases hte : ebb.term with
          | ret =>
            simp only [hte] at hrunE ⊢
            have : EvalResult.done { outputs := finalizeIrOutputs m' st2e.outputs, discarded := st2e.discarded } =
                EvalResult.done { outputs := finalizeIrOutputs m st1e.outputs, discarded := st1e.discarded } := by
              congr 1; exact hfinalize st1e st2e hesim.2.1 hesim.2.2.1
            exact this.trans hrunE
          | br tgt =>
            simp only [hte] at hrunE ⊢
            obtain ⟨htLt', htNe0', htCond⟩ := heTerm.1 tgt (by simp [hte, irTermSuccs])
            have htNeT : tgt ≠ thenBb := fun h => heNeC (htCond h)
            exact evalIrFrom_fuel_mono O mm m' env (2 * k1 + 1) ((2 * k1 + 1) + 1) tgt eBb st2e obs
              (by omega) (ih k1 (by omega) tgt eBb st1e st2e obs htLt' htNeT heLt heNeT (fun _ => heNeC) hesim hrunE)
          | condBr c2 t2 e2 =>
            simp only [hte] at hrunE ⊢
            have ⟨hc2Lt, hc2NH⟩ := heTerm.2 c2 (by simp [hte, irTermReads])
            rw [hesim.2.2.2 c2 hc2Lt hc2NH]
            cases hbr2 : scalarBool (st1e.vals c2) 0
            · dsimp only [st1e] at hbr2
              simp only [hbr2, Bool.false_eq_true, ↓reduceIte] at hrunE ⊢
              obtain ⟨hsLt, hsNe0, hsCond⟩ := heTerm.1 e2 (by simp [hte, irTermSuccs])
              have hsNeT : e2 ≠ thenBb := fun h => heNeC (hsCond h)
              exact evalIrFrom_fuel_mono O mm m' env (2 * k1 + 1) ((2 * k1 + 1) + 1) e2 eBb st2e obs
                (by omega) (ih k1 (by omega) e2 eBb st1e st2e obs hsLt hsNeT heLt heNeT (fun _ => heNeC) hesim hrunE)
            · dsimp only [st1e] at hbr2
              simp only [hbr2, ↓reduceIte] at hrunE ⊢
              obtain ⟨hsLt, hsNe0, hsCond⟩ := heTerm.1 t2 (by simp [hte, irTermSuccs])
              have hsNeT : t2 ≠ thenBb := fun h => heNeC (hsCond h)
              exact evalIrFrom_fuel_mono O mm m' env (2 * k1 + 1) ((2 * k1 + 1) + 1) t2 eBb st2e obs
                (by omega) (ih k1 (by omega) t2 eBb st1e st2e obs hsLt hsNeT heLt heNeT (fun _ => heNeC) hesim hrunE)
      · -- TRUE branch: condBb -> thenBb (head) -> joinBb -> then1Bb (subst tail) -> mergeBb
        dsimp only [st1c] at hbr
        simp only [hbr, ↓reduceIte] at hrunC
        cases k with
        | zero => cases hrunC
        | succ k1 =>
          unfold evalIrFrom at hrunC
          simp only [hgetT, htInst, evalIrBlock_append, htermT] at hrunC
          cases k1 with
          | zero => cases hrunC
          | succ k2 =>
            unfold evalIrFrom at hrunC
            obtain ⟨mbb, hgetM⟩ : ∃ mbb, m.blocks[mergeBb]? = some mbb := by
              cases h : m.blocks[mergeBb]? with | none => simp [h] at hrunC | some mb => exact ⟨mb, rfl⟩
            have hgetM' := hbOther mergeBb hmLt hmNeC hmNeT mbb hgetM
            have hgetM'' : m'.blocks[mergeBb]? = some mbb := by simpa [hmNe0] using hgetM'
            have hheadRes := evalIrBlock_head_agree O mm m m' env condBb condBb nInst head hnInst hcfg hty
              hheadEq hheadPure head [] st1c st2c (fun _ h => h) hheadNoFwd
              hcsim.1 hcsim.2.1 hcsim.2.2.1 (fun id hi hq => by
                rcases hq with h | h
                · exact hcsim.2.2.2 id hi h
                · cases h)
            let st1h := evalIrBlock O mm m env condBb st1c head
            let st2h := evalIrBlock O mm m' env condBb st2c head
            have hjoinRes := evalIrBlock_joinPhis_true O mm m' env nInst condBb thenBb phiMap st2h
              hphiSndNd hphiMapOk
            let st2j := evalIrBlock O mm m' env thenBb st2h (phiMap.map Prod.snd)
            have hjSim : SimState nInst head st1h st2j :=
              ⟨hjoinRes.1.trans hheadRes.1, hjoinRes.2.1.trans hheadRes.2.1,
               hjoinRes.2.2.1.trans hheadRes.2.2.1,
               fun id hi hnh => (hjoinRes.2.2.2.1 id hi).trans (hheadRes.2.2.2 id hi (Or.inl hnh))⟩
            have hjPhi : ∀ pr ∈ phiMap, st2j.vals pr.2 = st1h.vals pr.1 := by
              intro pr hpr
              have hpr1Lt : pr.1 < nInst := (hphiMapOk pr hpr).1
              have hpr1H : pr.1 ∈ head := (hphiSub pr hpr).1
              rw [hjoinRes.2.2.2.2 pr hpr]
              exact hheadRes.2.2.2 pr.1 hpr1Lt (Or.inr (Or.inr ⟨hpr1H, hphiLive pr hpr⟩))
            have htRes := evalIrBlock_tail_sim O mm m m' env condBb joinBb nInst head phiMap
              hcfg hty hphiTy hphiFstNd hphiSub tail st1h st2j htailNH htailInst htailNone hjSim hjPhi
            let st1t := evalIrBlock O mm m env condBb st1h tail
            let st2t := evalIrBlock O mm m' env joinBb st2j tail
            have hheadPres : ∀ (xs : List Nat) (s : IrExecState),
                (∀ x ∈ xs, x ∈ head) →
                (evalIrBlock O mm m env condBb s xs).vals cond = s.vals cond := by
              intro xs; induction xs with
              | nil => intro s _; rfl
              | cons x rest ihr =>
                intro s hsub
                change (evalIrBlock O mm m env condBb (evalIrInst O mm m env condBb s x) rest).vals cond = s.vals cond
                rw [ihr _ (fun y hy => hsub y (List.mem_cons_of_mem x hy))]
                have hxH : x ∈ head := hsub x (List.mem_cons_self ..)
                have hxNe : x ≠ cond := fun he => hcondNH (he ▸ hxH)
                unfold evalIrInst
                cases hg : m.insts[x]? with
                | none => rfl
                | some inst =>
                  by_cases hd : inst.dead
                  · simp [hd]
                  · have ⟨hr, hp⟩ : inst.result = x ∧ isPureSplittablePayload inst.payload = true :=
                      (hheadPure x hxH inst hg).resolve_left (by simp [hd])
                    simp only [hd, Bool.false_eq_true, ↓reduceIte]
                    have hneB : (cond == x) = false := beq_false_of_ne (Ne.symm hxNe)
                    have hset : ∀ ov : Option (List SVal),
                        (match ov with | some v => { s with vals := setVal s.vals x v } | none => s).vals cond =
                          s.vals cond := fun ov => by
                      cases ov <;> simp only [setVal, hneB, Bool.false_eq_true, ↓reduceIte]
                    rcases inst with ⟨ir, ity, idd, ipay⟩
                    simp only at hr hp
                    subst ir
                    cases ipay <;> try (simp [isPureSplittablePayload] at hp)
                    all_goals
                      first
                      | (simp only [evalIrInstNonPhi, setVal, hneB, Bool.false_eq_true, ↓reduceIte]; done)
                      | (unfold evalIrInstNonPhi; dsimp only; exact hset _)
            have hcondH : st2h.vals cond = st1c.vals cond := by
              rw [hheadRes.2.2.2 cond hcondLt (Or.inl hcondNH), hheadPres head st1c (fun _ h => h)]
            have hcondJ : st2j.vals cond = st1c.vals cond := by
              rw [hjoinRes.2.2.2.1 cond hcondLt, hcondH]
            have hmOk := hblkInstOk mergeBb hmLt mbb hgetM hmNeT
            have hmRes := (evalIrBlock_remapped_sim O mm m m' env nBlk nInst condBb thenBb eBb joinBb then1Bb
              mergeBb head phiMap thenBb then1Bb hcfg hty hcLt htLt hcNeT (by omega) (by omega) (by omega)
              hphiFstNd hphiSub (Or.inl ⟨rfl, rfl⟩)
              mbb.insts st1t st2t hmOk.1
              (fun id hid inst hg => by
                rcases hmOk.2.1 id hid inst hg with h | ⟨hd, hr, hp⟩
                · exact Or.inl h
                · refine Or.inr ⟨hd, hr, ?_⟩
                  cases hpay : inst.payload with
                  | phi inc =>
                    simp only [hpay] at hp
                    exact ⟨hp.1, hp.2.1, fun u hu => by simpa using hp.2.2 u thenBb hu⟩
                  | _ => simp only [hpay] at hp; exact hp)
              hmOk.2.2 htRes.1 (fun _ => htRes.2)).1
            let st1m := evalIrBlock O mm m env thenBb st1t mbb.insts
            let st2m := evalIrBlock O mm m' env then1Bb st2t mbb.insts
            have hmTerm := hblkTermOk mergeBb hmLt mbb hgetM
            rw [show 2 * (k2 + 1 + 1 + 1) + 1 = (2 * k2 + 1) + 6 by omega]
            unfold evalIrFrom; simp only [hgetC']
            rw [show scalarBool (st2c.vals cond) 0 = true by rw [hcondEq, hbr]]
            simp only [↓reduceIte]
            unfold evalIrFrom; simp only [hgetT']
            unfold evalIrFrom; simp only [hbJoin]
            rw [show scalarBool (st2j.vals cond) 0 = true by rw [hcondJ, hbr]]
            simp only [↓reduceIte]
            unfold evalIrFrom; simp only [hbThen1]
            unfold evalIrFrom; simp only [hgetM'']
            simp only [hgetM] at hrunC
            cases htm : mbb.term with
            | ret =>
              simp only [htm] at hrunC ⊢
              have : EvalResult.done { outputs := finalizeIrOutputs m' st2m.outputs, discarded := st2m.discarded } =
                  EvalResult.done { outputs := finalizeIrOutputs m st1m.outputs, discarded := st1m.discarded } := by
                congr 1; exact hfinalize st1m st2m hmRes.2.1 hmRes.2.2.1
              exact this.trans hrunC
            | br tgt =>
              simp only [htm] at hrunC ⊢
              obtain ⟨htLt', htNe0', htCond⟩ := hmTerm.1 tgt (by simp [htm, irTermSuccs])
              have htNeT : tgt ≠ thenBb := fun h => hmNeC (htCond h)
              exact evalIrFrom_fuel_mono O mm m' env (2 * k2 + 1) ((2 * k2 + 1) + 1) tgt mergeBb st2m obs
                (by omega) (ih k2 (by omega) tgt mergeBb st1m st2m obs htLt' htNeT hmLt hmNeT (fun _ => hmNeC) hmRes hrunC)
            | condBr c2 t2 e2 =>
              simp only [htm] at hrunC ⊢
              have ⟨hc2Lt, hc2NH⟩ := hmTerm.2 c2 (by simp [htm, irTermReads])
              rw [hmRes.2.2.2 c2 hc2Lt hc2NH]
              cases hbr2 : scalarBool (st1m.vals c2) 0
              · dsimp only [st1m, st1t, st1h, st1c] at hbr2
                simp only [hbr2, Bool.false_eq_true, ↓reduceIte] at hrunC ⊢
                obtain ⟨hsLt, hsNe0', hsCond⟩ := hmTerm.1 e2 (by simp [htm, irTermSuccs])
                have hsNeT : e2 ≠ thenBb := fun h => hmNeC (hsCond h)
                exact evalIrFrom_fuel_mono O mm m' env (2 * k2 + 1) ((2 * k2 + 1) + 1) e2 mergeBb st2m obs
                  (by omega) (ih k2 (by omega) e2 mergeBb st1m st2m obs hsLt hsNeT hmLt hmNeT (fun _ => hmNeC) hmRes hrunC)
              · dsimp only [st1m, st1t, st1h, st1c] at hbr2
                simp only [hbr2, ↓reduceIte] at hrunC ⊢
                obtain ⟨hsLt, hsNe0', hsCond⟩ := hmTerm.1 t2 (by simp [htm, irTermSuccs])
                have hsNeT : t2 ≠ thenBb := fun h => hmNeC (hsCond h)
                exact evalIrFrom_fuel_mono O mm m' env (2 * k2 + 1) ((2 * k2 + 1) + 1) t2 mergeBb st2m obs
                  (by omega) (ih k2 (by omega) t2 mergeBb st1m st2m obs hsLt hsNeT hmLt hmNeT (fun _ => hmNeC) hmRes hrunC)
    · -- General block curBb ≠ condBb and curBb ≠ thenBb
      obtain ⟨bb, hgetB⟩ : ∃ bb, m.blocks[curBb]? = some bb := by
        cases h : m.blocks[curBb]? with
        | none => unfold evalIrFrom at hrun; simp [h] at hrun
        | some b => exact ⟨b, rfl⟩
      have hgetB' := hbOther curBb hcur hcurC hcurNT bb hgetB
      have hbOk := hblkInstOk curBb hcur bb hgetB hcurNT
      have hst2Zero : SimState nInst head st1
          (if curBb = 0 then evalIrBlock O mm m' env prevBb st2 zeroPrependIds else st2) := by
        split
        · have hz := evalIrBlock_zeroPrepend O mm m' env prevBb nInst zeroPrependIds st2 hzeroOk
          exact ⟨hz.1.trans hsim.1, hz.2.1.trans hsim.2.1, hz.2.2.1.trans hsim.2.2.1,
                 fun id hi hnh => (hz.2.2.2 id hi).trans (hsim.2.2.2 id hi hnh)⟩
        · exact hsim
      have hblockEq :
          evalIrBlock O mm m' env prevBb st2
            (if curBb = 0 then zeroPrependIds ++ bb.insts else bb.insts) =
          evalIrBlock O mm m' env prevBb
            (if curBb = 0 then evalIrBlock O mm m' env prevBb st2 zeroPrependIds else st2)
            bb.insts := by
        split <;> simp [evalIrBlock_append]
      have hbsim := (evalIrBlock_remapped_sim O mm m m' env nBlk nInst condBb thenBb eBb joinBb then1Bb
        curBb head phiMap prevBb prevBb hcfg hty hcLt htLt hcNeT (by omega) (by omega) (by omega)
        hphiFstNd hphiSub (Or.inr (Or.inr ⟨hprev, hprevNT, fun h => hprevNC h.1 h.2, rfl⟩))
        bb.insts st1 _ hbOk.1
        (fun id hid inst hg => by
          rcases hbOk.2.1 id hid inst hg with h | ⟨hd, hr, hp⟩
          · exact Or.inl h
          · refine Or.inr ⟨hd, hr, ?_⟩
            cases hpay : inst.payload with
            | phi inc =>
              simp only [hpay] at hp
              exact ⟨hp.1, hp.2.1, fun u hu => by
                have := hp.2.2 u prevBb hu
                simpa only [hprevNT, and_false, ↓reduceIte] using this⟩
            | _ => simp only [hpay] at hp; exact hp)
        hbOk.2.2 hst2Zero (fun h => absurd h hprevNT)).1
      rw [← hblockEq] at hbsim
      let st1b := evalIrBlock O mm m env prevBb st1 bb.insts
      let st2b := evalIrBlock O mm m' env prevBb st2
        (if curBb = 0 then zeroPrependIds ++ bb.insts else bb.insts)
      have hbTerm := hblkTermOk curBb hcur bb hgetB
      have hrunB := hrunStep bb hgetB
      unfold evalIrFrom; simp only [hgetB']
      cases htb : bb.term with
      | ret =>
        simp only [htb] at hrunB ⊢
        have : EvalResult.done { outputs := finalizeIrOutputs m' st2b.outputs, discarded := st2b.discarded } =
            EvalResult.done { outputs := finalizeIrOutputs m st1b.outputs, discarded := st1b.discarded } := by
          congr 1; exact hfinalize st1b st2b hbsim.2.1 hbsim.2.2.1
        exact this.trans hrunB
      | br tgt =>
        simp only [htb] at hrunB ⊢
        obtain ⟨htLt', htNe0', htCond⟩ := hbTerm.1 tgt (by simp [htb, irTermSuccs])
        have htNeT : tgt ≠ thenBb := fun h => hcurC (htCond h)
        exact evalIrFrom_fuel_mono O mm m' env (2 * k + 1) (2 * (k + 1)) tgt curBb st2b obs
          (by omega) (ih k (by omega) tgt curBb st1b st2b obs htLt' htNeT hcur hcurNT (fun _ => hcurC) hbsim hrunB)
      | condBr c2 t2 e2 =>
        simp only [htb] at hrunB ⊢
        have ⟨hc2Lt, hc2NH⟩ := hbTerm.2 c2 (by simp [htb, irTermReads])
        rw [hbsim.2.2.2 c2 hc2Lt hc2NH]
        cases hbr2 : scalarBool (st1b.vals c2) 0
        · dsimp only [st1b] at hbr2
          simp only [hbr2, Bool.false_eq_true, ↓reduceIte] at hrunB ⊢
          obtain ⟨hsLt, hsNe0', hsCond⟩ := hbTerm.1 e2 (by simp [htb, irTermSuccs])
          have hsNeT : e2 ≠ thenBb := fun h => hcurC (hsCond h)
          exact evalIrFrom_fuel_mono O mm m' env (2 * k + 1) (2 * (k + 1)) e2 curBb st2b obs
            (by omega) (ih k (by omega) e2 curBb st1b st2b obs hsLt hsNeT hcur hcurNT (fun _ => hcurC) hbsim hrunB)
        · dsimp only [st1b] at hbr2
          simp only [hbr2, ↓reduceIte] at hrunB ⊢
          obtain ⟨hsLt, hsNe0', hsCond⟩ := hbTerm.1 t2 (by simp [htb, irTermSuccs])
          have hsNeT : t2 ≠ thenBb := fun h => hcurC (hsCond h)
          exact evalIrFrom_fuel_mono O mm m' env (2 * k + 1) (2 * (k + 1)) t2 curBb st2b obs
            (by omega) (ih k (by omega) t2 curBb st1b st2b obs hsLt hsNeT hcur hcurNT (fun _ => hcurC) hbsim hrunB)

-- ============================================================================
-- Top-Level Soundness Theorems
-- ============================================================================

/-- Any terminating execution of `m` is identically preserved (exact `FinalObs`
    outputs and discard flag) after a certified `splitOneCondBlock` step. -/
theorem splitOneCondBlock_refines_evalIr (O : ExtOracle) (mm : MathMode)
    (m m' : IrModule) (condBb thenBb cutPos : Nat)
    (env : RuntimeEnv) (fuel : Nat) (obs : FinalObs)
    (hsplit : splitOneCondBlock m condBb thenBb cutPos = some m')
    (hrun : evalIr O mm m env fuel = .done obs) :
    evalIr O mm m' env (2 * fuel + 1) = .done obs := by
  unfold splitOneCondBlock at hsplit
  split at hsplit
  · cases hsplit
  rename_i hwfN
  have hwf : wfSplitCondStep m condBb thenBb cutPos = true := by
    cases h : wfSplitCondStep m condBb thenBb cutPos <;> simp_all
  unfold wfSplitCondStep at hwf
  by_cases hbounds : (m.blocks.size == 0 || condBb ≥ m.blocks.size || thenBb ≥ m.blocks.size ||
      thenBb == 0 || condBb == thenBb) = true
  · rw [ite_eq_left hbounds] at hwf; cases hwf
  rw [ite_eq_right hbounds] at hwf
  simp only [Bool.or_eq_true, beq_iff_eq, decide_eq_true_eq, not_or] at hbounds
  obtain ⟨⟨⟨⟨hnBlkPos, hcLt⟩, htLt⟩, htNe0⟩, hcNeT⟩ := hbounds
  have hcLt : condBb < m.blocks.size := Nat.lt_of_not_ge hcLt
  have htLt : thenBb < m.blocks.size := Nat.lt_of_not_ge htLt
  cases hgetC : m.blocks[condBb]? with
  | none => simp [hgetC] at hsplit
  | some cbb =>
    cases hgetT : m.blocks[thenBb]? with
    | none => simp [hgetC, hgetT] at hsplit
    | some tbb =>
      simp only [hgetC, hgetT] at hwf hsplit
      cases htermC : cbb.term with
      | ret | br _ => simp [htermC] at hwf
      | condBr cond tBb eBb =>
        cases htermT : tbb.term with
        | ret | condBr _ _ _ => simp [htermC, htermT] at hwf
        | br mergeBb =>
          simp only [htermC, htermT] at hwf hsplit
          have hbasic :
              (tBb == thenBb && eBb != thenBb && eBb != 0 && eBb != condBb && eBb < m.blocks.size &&
               mergeBb < m.blocks.size && mergeBb != 0 && mergeBb != thenBb && mergeBb != condBb &&
               cond < m.insts.size &&
               (match m.insts[cond]? with | some ci => !ci.dead | none => false) &&
               0 < cutPos && cutPos < tbb.insts.length &&
               !(tbb.insts.contains cond) &&
               listNodupNatB tbb.insts) = true := by
            by_cases hb :
                (tBb == thenBb && eBb != thenBb && eBb != 0 && eBb != condBb && eBb < m.blocks.size &&
                 mergeBb < m.blocks.size && mergeBb != 0 && mergeBb != thenBb && mergeBb != condBb &&
                 cond < m.insts.size &&
                 (match m.insts[cond]? with | some ci => !ci.dead | none => false) &&
                 0 < cutPos && cutPos < tbb.insts.length &&
                 !(tbb.insts.contains cond) &&
                 listNodupNatB tbb.insts) = true
            · exact hb
            · have hbf : (tBb == thenBb && eBb != thenBb && eBb != 0 && eBb != condBb && eBb < m.blocks.size &&
                   mergeBb < m.blocks.size && mergeBb != 0 && mergeBb != thenBb && mergeBb != condBb &&
                   cond < m.insts.size &&
                   (match m.insts[cond]? with | some ci => !ci.dead | none => false) &&
                   0 < cutPos && cutPos < tbb.insts.length &&
                   !(tbb.insts.contains cond) &&
                   listNodupNatB tbb.insts) = false := Bool.eq_false_iff.mpr hb
              rw [ite_eq_left (by rw [hbf]; rfl)] at hwf; cases hwf
          rw [ite_eq_right (by simp only [hbasic, Bool.not_true, Bool.false_eq_true, not_false_eq_true])] at hwf
          simp only [Bool.and_eq_true, beq_iff_eq, bne_iff_ne, decide_eq_true_eq,
            Bool.not_eq_true', List.contains_eq_mem, decide_eq_false_iff_not] at hbasic
          obtain ⟨⟨⟨⟨⟨⟨⟨⟨⟨⟨⟨⟨⟨⟨htBbEq, heNeT⟩, heNe0⟩, heNeC⟩, heLt⟩,
            hmLt⟩, hmNe0⟩, hmNeT⟩, hmNeC⟩, hcondLt⟩, _hcondLive⟩, _hcutPos⟩, _hcutLt⟩,
            hcondNotThen⟩, hthenNdB⟩ := hbasic
          subst tBb
          have hthenNd : tbb.insts.Nodup := listNodupNatB_sound hthenNdB
          let head := tbb.insts.take cutPos
          let tail := tbb.insts.drop cutPos
          have htEq : tbb.insts = head ++ tail := (List.take_append_drop cutPos tbb.insts).symm
          have hhtNd : (head ++ tail).Nodup := htEq ▸ hthenNd
          obtain ⟨hheadNd, htailNd, hhtDisj⟩ := List.nodup_append.mp hhtNd
          have htailNH : ∀ tid ∈ tail, tid ∉ head := fun tid ht hh => hhtDisj tid hh tid ht rfl
          have hcondNH : cond ∉ head := fun hh => hcondNotThen (htEq ▸ List.mem_append_left tail hh)
          let exported := head.filter fun v => isLiveNonVoid m v && isUsedOutsideHead m thenBb tail mergeBb v
          have hexpSub : ∀ v ∈ exported, v ∈ head := fun v hv => (List.mem_filter.mp hv).1
          have hexpLive : ∀ v ∈ exported, isLiveNonVoid m v = true := fun v hv => by
            have h := (List.mem_filter.mp hv).2
            simp only [Bool.and_eq_true] at h; exact h.1
          have hexpNd : exported.Nodup := hheadNd.filter _
          simp only [Bool.and_eq_true] at hwf
          obtain ⟨⟨⟨⟨⟨⟨⟨⟨⟨⟨⟨⟨⟨⟨⟨⟨⟨hnoBack0, _hentryNoPhi⟩, huniquePred⟩, hallInstRes⟩, hthenPure⟩,
            hheadUnique⟩, htailUnique⟩, hsuccsBnd⟩, hheadLocal⟩, _hzeroTys⟩, hphiResUnique⟩,
            hnoDeadTail⟩, hnoDeadMerge⟩, htailReads⟩, hblkInstsBnd⟩, htermCondsBnd⟩,
            hphiReadsBnd⟩, hheadNoFwd⟩ := hwf
          let nBlk := m.blocks.size
          let nInst := m.insts.size
          let joinBb := nBlk
          let then1Bb := nBlk + 1
          let acc0 : SplitEmitAcc := {
            insts := m.insts, zeroPrependIds := [], zeroCache := [], phiMap := [], joinPhiIds := []
          }
          cases hbjp : buildJoinPhis condBb thenBb exported acc0 with
          | none =>
            have hs' : buildJoinPhis condBb thenBb exported acc0 = none := hbjp
            change (match buildJoinPhis condBb thenBb exported acc0 with | none => none | some _ => _) = some m' at hsplit
            rw [hs'] at hsplit; cases hsplit
          | some acc =>
            change (match buildJoinPhis condBb thenBb exported acc0 with | none => none | some acc => _) = some m' at hsplit
            rw [hbjp] at hsplit
            simp only [Option.some.injEq] at hsplit
            subst hsplit
            have hacc0 : AccInv nInst condBb thenBb m.insts acc0 :=
              ⟨Nat.le_refl _, fun _ _ => rfl, fun _ h => (by cases h), fun _ h => (by cases h),
               fun _ h => (by cases h), fun _ h => (by cases h), rfl, List.nodup_nil, List.nodup_nil⟩
            have hthenPureM : ∀ id ∈ tbb.insts, id < nInst ∧
                ∀ inst, m.insts[id]? = some inst →
                  inst.dead = true ∨ (inst.result = id ∧ isPureSplittablePayload inst.payload = true) := by
              intro id hid
              have h := List.all_eq_true.mp hthenPure id hid
              simp only [Bool.and_eq_true, decide_eq_true_eq] at h
              refine ⟨h.1, fun inst hg => ?_⟩
              have h2 := h.2; simp only [hg, Bool.or_eq_true, Bool.and_eq_true, beq_iff_eq] at h2
              exact h2
            have hexpLt : ∀ v ∈ exported, v < nInst := fun v hv =>
              (hthenPureM v (htEq ▸ List.mem_append_left tail (hexpSub v hv))).1
            obtain ⟨haccInv, hphiFstEq⟩ := buildJoinPhis_invariants exported acc0 acc hacc0
              hexpNd hexpLt (fun _ _ h => absurd h List.not_mem_nil) hbjp
            have hphiFstEq' : acc.phiMap.map Prod.fst = exported := by simpa [acc0] using hphiFstEq
            let insts' := rewriteExistingInsts m.blocks condBb thenBb eBb joinBb then1Bb tail acc.phiMap acc.insts
            have hinsts'Size : insts'.size = acc.insts.size := rewriteExistingInsts_size ..
            have hty' : ∀ i, i < nInst → insts'[i]?.map (·.ty) = m.insts[i]?.map (·.ty) := by
              intro i hi
              rw [rewriteExistingInsts_ty, haccInv.old_eq i hi]
            have hphiSub : ∀ pr ∈ acc.phiMap, pr.1 ∈ head ∧ nInst ≤ pr.2 := fun pr hpr =>
              ⟨hexpSub pr.1 (hphiFstEq' ▸ List.mem_map.mpr ⟨pr, hpr, rfl⟩), (haccInv.map_ok pr hpr).2.1⟩
            have hphiLive : ∀ pr ∈ acc.phiMap, isLiveNonVoid m pr.1 = true := fun pr hpr =>
              hexpLive pr.1 (hphiFstEq' ▸ List.mem_map.mpr ⟨pr, hpr, rfl⟩)
            have hnonPhiInTail : ∀ i, i ∈ tail → ∀ inst, acc.insts[i]? = some inst →
                inst.dead = true ∨ isPhiPayload inst.payload = false := by
              intro i hi inst hg
              have ⟨hlt, hp⟩ := hthenPureM i (htEq ▸ List.mem_append_right head hi)
              rw [haccInv.old_eq i hlt] at hg
              rcases hp inst hg with hd | ⟨_, hpu⟩
              · exact Or.inl hd
              · exact Or.inr (by cases hpay : inst.payload <;> simp [isPureSplittablePayload, isPhiPayload, hpay] at hpu ⊢)
            have hheadEq : ∀ i ∈ head, insts'[i]? = m.insts[i]? := by
              intro i hi
              have ⟨hlt, hp⟩ := hthenPureM i (htEq ▸ List.mem_append_left tail hi)
              have hniT : i ∉ tail := fun ht => htailNH i ht hi
              have hafter : (tail.foldl (fun arr tid => match arr[tid]? with
                | none => arr | some inst => if inst.dead then arr
                  else arr.setIfInBounds tid { inst with payload := substPayload acc.phiMap inst.payload })
                acc.insts)[i]? = m.insts[i]? := by
                rw [foldl_tail_not_mem tail acc.phiMap acc.insts i hniT, haccInv.old_eq i hlt]
              dsimp only [insts']; unfold rewriteExistingInsts
              rw [foldl_phis_preserves_nonphi _ _ _ _ _ _ _ _ i (fun inst hg => by
                rw [hafter] at hg
                rcases hp inst hg with hd | ⟨_, hpu⟩
                · exact Or.inl hd
                · exact Or.inr (by cases hpay : inst.payload <;> simp [isPureSplittablePayload, isPhiPayload, hpay] at hpu ⊢))]
              exact hafter
            have hgePres : ∀ i, nInst ≤ i → insts'[i]? = acc.insts[i]? := by
              intro i hi
              have hniT : i ∉ tail := fun ht => by
                have ⟨hlt, _⟩ := hthenPureM i (htEq ▸ List.mem_append_right head ht); omega
              have hafter : (tail.foldl (fun arr tid => match arr[tid]? with
                | none => arr | some inst => if inst.dead then arr
                  else arr.setIfInBounds tid { inst with payload := substPayload acc.phiMap inst.payload })
                acc.insts)[i]? = acc.insts[i]? :=
                foldl_tail_not_mem tail acc.phiMap acc.insts i hniT
              dsimp only [insts']; unfold rewriteExistingInsts
              rw [foldl_phis_preserves_not_in_blocks _ _ _ _ _ _ _ _ i (fun b hb bb hgb hmem => by
                have hb' := List.all_eq_true.mp hblkInstsBnd b (List.mem_range.mpr hb)
                simp only [hgb] at hb'
                have hlt := decide_eq_true_eq.mp (List.all_eq_true.mp hb' i hmem); omega)]
              exact hafter
            have hphiTy : ∀ pr ∈ acc.phiMap, insts'[pr.2]?.map (·.ty) = m.insts[pr.1]?.map (·.ty) := by
              intro pr hpr
              obtain ⟨_, hge, _, vi, zId, hvi, hpi⟩ := haccInv.map_ok pr hpr
              rw [hgePres pr.2 hge, hpi, hvi]; rfl
            have hphiMapOk : ∀ pr ∈ acc.phiMap, pr.1 < nInst ∧ nInst ≤ pr.2 ∧
                ∃ ty zId, insts'[pr.2]? = some {
                  result := pr.2, ty := ty, dead := false,
                  payload := .phi [(thenBb, pr.1), (condBb, zId)]
                } := fun pr hpr => by
              obtain ⟨h1, h2, _, vi, zId, _, hpi⟩ := haccInv.map_ok pr hpr
              exact ⟨h1, h2, vi.ty, zId, by rw [hgePres pr.2 h2]; exact hpi⟩
            have hzeroOk : ∀ z ∈ acc.zeroPrependIds, nInst ≤ z ∧ ∃ inst, insts'[z]? = some inst ∧
                inst.result = z ∧ isZeroInitPayload inst.payload = true := fun z hz => by
              have ⟨hge, _⟩ := haccInv.zero_bnd z hz
              obtain ⟨inst, hg, hr, hp⟩ := haccInv.zero_pure z hz
              exact ⟨hge, inst, by rw [hgePres z hge]; exact hg, hr, hp⟩
            have htailInst : ∀ tid ∈ tail, ∀ inst, m.insts[tid]? = some inst →
                (inst.dead = true ∧ insts'[tid]? = some inst) ∨
                (inst.dead = false ∧ inst.result = tid ∧ tid < nInst ∧
                 isPureSplittablePayload inst.payload = true ∧
                 insts'[tid]? = some { inst with payload := substPayload acc.phiMap inst.payload } ∧
                 (∀ u ∈ instNonPhiUses inst.payload, u < nInst ∧ (u ∈ head → u ∈ acc.phiMap.map Prod.fst))) := by
              intro tid htid inst hg
              have ⟨hlt, hp⟩ := hthenPureM tid (htEq ▸ List.mem_append_right head htid)
              have hgAcc : acc.insts[tid]? = some inst := by rw [haccInv.old_eq tid hlt]; exact hg
              have hafter := foldl_tail_at_nodup tail acc.phiMap acc.insts tid htailNd htid inst hgAcc
              have hnp : ∀ inst2, (tail.foldl (fun arr t => match arr[t]? with
                | none => arr | some x => if x.dead then arr
                  else arr.setIfInBounds t { x with payload := substPayload acc.phiMap x.payload })
                acc.insts)[tid]? = some inst2 → inst2.dead = true ∨ isPhiPayload inst2.payload = false := by
                intro inst2 hg2; rw [hafter] at hg2
                have hi2 := Option.some.inj hg2; subst hi2
                rcases hp inst hg with hd | ⟨_, hpu⟩
                · simp [hd]
                · by_cases hd : inst.dead
                  · simp [hd]
                  · simp only [hd, Bool.false_eq_true, ↓reduceIte]
                    exact Or.inr (by cases hpay : inst.payload <;> simp [isPureSplittablePayload, substPayload, isPhiPayload, hpay] at hpu ⊢)
              have hfin : insts'[tid]? = some (if inst.dead then inst else { inst with payload := substPayload acc.phiMap inst.payload }) := by
                dsimp only [insts']; unfold rewriteExistingInsts
                rw [foldl_phis_preserves_nonphi _ _ _ _ _ _ _ _ tid hnp, hafter]
              rcases hp inst hg with hd | ⟨hres, hpu⟩
              · exact Or.inl ⟨hd, by simpa [hd] using hfin⟩
              · by_cases hd : inst.dead
                · exact Or.inl ⟨hd, by simpa [hd] using hfin⟩
                · refine Or.inr ⟨Bool.eq_false_iff.mpr hd, hres, hlt, hpu, by simpa [hd] using hfin, fun u hu => ?_⟩
                  have hrb := List.all_eq_true.mp htailReads tid htid
                  simp only [hg, hd, Bool.false_or] at hrb
                  have huLt : u < nInst := decide_eq_true_eq.mp (List.all_eq_true.mp hrb u hu)
                  refine ⟨huLt, fun huH => ?_⟩
                  rw [hphiFstEq']
                  have hndT := List.all_eq_true.mp hnoDeadTail tid htid
                  simp only [hg, hd, Bool.false_or] at hndT
                  have huLive : isLiveNonVoid m u = true :=
                    (by simpa using List.all_eq_true.mp hndT u hu : ¬u ∈ head ∨ isLiveNonVoid m u = true).resolve_left (fun h => h huH)
                  apply List.mem_filter.mpr
                  refine ⟨huH, Bool.and_eq_true .. |>.mpr ⟨huLive, ?_⟩⟩
                  unfold isUsedOutsideHead
                  apply Bool.or_eq_true_iff.mpr; left
                  apply List.any_eq_true.mpr
                  exact ⟨tid, htid, by simp [hg, hd, hu]⟩
            have htailNone : ∀ tid ∈ tail, m.insts[tid]? = none → insts'[tid]? = none := by
              intro tid htid hnone
              have ⟨hlt, _⟩ := hthenPureM tid (htEq ▸ List.mem_append_right head htid)
              have hge := Array.getElem?_eq_none_iff.mp hnone
              exact absurd hlt (by omega)
            have hblkInstOk : ∀ b < nBlk, ∀ bb, m.blocks[b]? = some bb → b ≠ thenBb →
                (∀ id ∈ bb.insts, id < nInst ∧ id ∉ head) ∧
                (∀ id ∈ bb.insts, ∀ inst, m.insts[id]? = some inst →
                  (inst.dead = true ∧ insts'[id]? = some inst) ∨
                  (inst.dead = false ∧ inst.result = id ∧
                   match inst.payload with
                   | .phi inc =>
                     insts'[id]? = some (remapExistingPhi condBb thenBb eBb joinBb then1Bb acc.phiMap b inst) ∧
                     (∀ pr ∈ inc, pr.1 < nBlk ∧ pr.2 < nInst) ∧
                     (∀ u p, (p, u) ∈ inc →
                       if b = mergeBb ∧ p = thenBb then (u ∈ head → u ∈ acc.phiMap.map Prod.fst) else u ∉ head)
                   | pay =>
                     insts'[id]? = some inst ∧
                     (∀ u ∈ instNonPhiUses pay, u < nInst ∧ u ∉ head))) ∧
                (∀ id ∈ bb.insts, m.insts[id]? = none → insts'[id]? = none) := by
              intro b hb bb hgb hbNT
              have hbi := List.all_eq_true.mp hblkInstsBnd b (List.mem_range.mpr hb)
              simp only [hgb] at hbi
              have hhu := List.all_eq_true.mp hheadUnique b (List.mem_range.mpr hb)
              simp only [beq_iff_eq, hbNT, ↓reduceIte, hgb] at hhu
              have htu := List.all_eq_true.mp htailUnique b (List.mem_range.mpr hb)
              simp only [beq_iff_eq, hbNT, ↓reduceIte, hgb] at htu
              have hhl := List.all_eq_true.mp hheadLocal b (List.mem_range.mpr hb)
              simp only [beq_iff_eq, hbNT, ↓reduceIte, hgb, Bool.and_eq_true] at hhl
              have hpr := List.all_eq_true.mp hphiReadsBnd b (List.mem_range.mpr hb)
              simp only [hgb] at hpr
              have hpu := List.all_eq_true.mp hphiResUnique b (List.mem_range.mpr hb)
              simp only [hgb] at hpu
              have hBndNH : ∀ id ∈ bb.insts, id < nInst ∧ id ∉ head := fun id hid =>
                ⟨decide_eq_true_eq.mp (List.all_eq_true.mp hbi id hid), by
                  have := List.all_eq_true.mp hhu id hid; simpa using this⟩
              have hnone' : ∀ id ∈ bb.insts, m.insts[id]? = none → insts'[id]? = none := by
                intro id hid hg; have ⟨hlt, _⟩ := hBndNH id hid
                have hge := Array.getElem?_eq_none_iff.mp hg
                exact absurd hlt (by omega)
              refine ⟨hBndNH, fun id hid inst hg => ?_, hnone'⟩
              have ⟨idLt, idNH⟩ := hBndNH id hid
              have hresA := List.all_eq_true.mp hallInstRes id (List.mem_range.mpr idLt)
              simp only [hg, Bool.or_eq_true, beq_iff_eq] at hresA
              have hniT : id ∉ tail := by
                have := List.all_eq_true.mp htu id hid; simpa using this
              by_cases hd : inst.dead
              · have hafter : (tail.foldl (fun arr tid => match arr[tid]? with
                  | none => arr | some x => if x.dead then arr
                    else arr.setIfInBounds tid { x with payload := substPayload acc.phiMap x.payload })
                  acc.insts)[id]? = some inst := by
                  rw [foldl_tail_not_mem tail acc.phiMap acc.insts id hniT, haccInv.old_eq id idLt, hg]
                refine Or.inl ⟨hd, ?_⟩
                dsimp only [insts']; unfold rewriteExistingInsts
                rw [foldl_phis_preserves_nonphi _ _ _ _ _ _ _ _ id (fun x hx => by
                  rw [hafter] at hx; exact Or.inl (Option.some.inj hx ▸ hd))]
                exact hafter
              · have hres : inst.result = id := hresA.resolve_left (by simp [hd])
                refine Or.inr ⟨Bool.eq_false_iff.mpr hd, hres, ?_⟩
                rcases inst with ⟨ir, ity, idd, ipay⟩
                simp only at hd hres
                have hnonPhi : isPhiPayload ipay = false →
                    insts'[id]? = some ⟨ir, ity, idd, ipay⟩ ∧
                    (∀ u ∈ instNonPhiUses ipay, u < nInst ∧ u ∉ head) := by
                  intro hnp
                  have h1 := List.all_eq_true.mp hhl.2 id hid
                  simp only [hg, hd, Bool.false_eq_true, ↓reduceIte] at h1
                  have h2 := List.all_eq_true.mp hpr id hid
                  simp only [hg, hd, Bool.false_eq_true, ↓reduceIte] at h2
                  have h1' : (instNonPhiUses ipay).all (fun u => !head.contains u) = true := by
                    cases ipay with | phi _ => cases hnp | _ => exact h1
                  have h2' : (instNonPhiUses ipay).all (fun u => decide (u < m.insts.size)) = true := by
                    cases ipay with | phi _ => cases hnp | _ => exact h2
                  have hafter : (tail.foldl (fun arr tid => match arr[tid]? with
                    | none => arr | some x => if x.dead then arr
                      else arr.setIfInBounds tid { x with payload := substPayload acc.phiMap x.payload })
                    acc.insts)[id]? = some ⟨ir, ity, idd, ipay⟩ := by
                    rw [foldl_tail_not_mem tail acc.phiMap acc.insts id hniT, haccInv.old_eq id idLt, hg]
                  have hfinId : insts'[id]? = some ⟨ir, ity, idd, ipay⟩ := by
                    dsimp only [insts']; unfold rewriteExistingInsts
                    rw [foldl_phis_preserves_nonphi _ _ _ _ _ _ _ _ id (fun x hx => by
                      rw [hafter] at hx; exact Or.inr (Option.some.inj hx ▸ hnp))]
                    exact hafter
                  exact ⟨hfinId, fun u hu =>
                    ⟨decide_eq_true_eq.mp (List.all_eq_true.mp h2' u hu),
                     by simpa using List.all_eq_true.mp h1' u hu⟩⟩
                cases ipay with
                | phi inc =>
                  have hafter : (tail.foldl (fun arr tid => match arr[tid]? with
                    | none => arr | some x => if x.dead then arr
                      else arr.setIfInBounds tid { x with payload := substPayload acc.phiMap x.payload })
                    acc.insts)[id]? = some ⟨ir, ity, idd, .phi inc⟩ := by
                    rw [foldl_tail_not_mem tail acc.phiMap acc.insts id hniT, haccInv.old_eq id idLt, hg]
                  have huniqId : ∀ b2 < nBlk, ∀ bb2, m.blocks[b2]? = some bb2 → b2 ≠ b → id ∉ bb2.insts := by
                    intro b2 hb2 bb2 hgb2 hne
                    have h1 := List.all_eq_true.mp hpu id hid
                    simp only [hg, hd, Bool.false_eq_true, ↓reduceIte] at h1
                    have h2 := List.all_eq_true.mp h1 b2 (List.mem_range.mpr hb2)
                    simp only [hgb2, Bool.or_eq_true, beq_iff_eq, Bool.not_eq_true',
                      List.contains_eq_mem, decide_eq_false_iff_not] at h2
                    exact h2.resolve_left hne
                  have hremEq : insts'[id]? = some (remapExistingPhi condBb thenBb eBb joinBb then1Bb acc.phiMap b ⟨ir, ity, idd, .phi inc⟩) := by
                    dsimp only [insts']; unfold rewriteExistingInsts
                    exact foldl_phis_at m.blocks condBb thenBb eBb joinBb then1Bb acc.phiMap _ b id bb ⟨ir, ity, idd, .phi inc⟩ inc
                      hcLt htLt (Nat.le_refl _) (by omega) hb hgb hid huniqId hafter (Bool.eq_false_iff.mpr hd) rfl
                  have hincBnd : ∀ pr ∈ inc, pr.1 < nBlk ∧ pr.2 < nInst := by
                    intro pr hprMem
                    have h1 := List.all_eq_true.mp hpr id hid
                    simp only [hg, hd, Bool.false_eq_true, ↓reduceIte] at h1
                    have h2 := List.all_eq_true.mp h1 pr hprMem
                    simpa [Bool.and_eq_true, decide_eq_true_eq] using h2
                  have hincOk : ∀ u p, (p, u) ∈ inc →
                      if b = mergeBb ∧ p = thenBb then (u ∈ head → u ∈ acc.phiMap.map Prod.fst) else u ∉ head := by
                    intro u p hpuMem
                    split
                    · rename_i hbm
                      rcases hbm with ⟨rfl, rfl⟩
                      intro huH
                      rw [hphiFstEq']
                      have hndM0 := hnoDeadMerge
                      simp only [hgb] at hndM0
                      have hndM := List.all_eq_true.mp hndM0 id hid
                      simp only [hg, hd, Bool.false_eq_true, ↓reduceIte] at hndM
                      have h1 := List.all_eq_true.mp hndM (p, u) hpuMem
                      have huLive : isLiveNonVoid m u = true :=
                        (by simpa using h1 : ¬u ∈ head ∨ isLiveNonVoid m u = true).resolve_left (fun h => h huH)
                      apply List.mem_filter.mpr
                      refine ⟨huH, Bool.and_eq_true .. |>.mpr ⟨huLive, ?_⟩⟩
                      unfold isUsedOutsideHead
                      apply Bool.or_eq_true_iff.mpr; right
                      simp only [hgb]
                      apply List.any_eq_true.mpr
                      exact ⟨id, hid, by
                        simp only [hg, hd, Bool.false_eq_true, ↓reduceIte]
                        exact List.any_eq_true.mpr ⟨(p, u), hpuMem, by simp⟩⟩
                    · rename_i hnbm
                      have h1 := List.all_eq_true.mp hhl.2 id hid
                      simp only [hg, hd, Bool.false_eq_true, ↓reduceIte] at h1
                      have h2 := List.all_eq_true.mp h1 (p, u) hpuMem
                      simp only [Bool.or_eq_true, Bool.not_eq_true', List.contains_eq_mem,
                        decide_eq_false_iff_not, Bool.and_eq_true, beq_iff_eq] at h2
                      exact h2.resolve_right hnbm
                  exact ⟨hremEq, hincBnd, hincOk⟩
                | _ => exact hnonPhi rfl
            have hblkTermOk : ∀ b < nBlk, ∀ bb, m.blocks[b]? = some bb →
                (∀ s ∈ irTermSuccs bb.term, s < nBlk ∧ s ≠ 0 ∧ (s = thenBb → b = condBb)) ∧
                (∀ r ∈ irTermReads bb.term, r < nInst ∧ r ∉ head) := by
              intro b hb bb hgb
              have h0 := List.all_eq_true.mp hnoBack0 b (List.mem_range.mpr hb)
              have hp := List.all_eq_true.mp huniquePred b (List.mem_range.mpr hb)
              have hsb := List.all_eq_true.mp hsuccsBnd b (List.mem_range.mpr hb)
              have htc := List.all_eq_true.mp htermCondsBnd b (List.mem_range.mpr hb)
              simp only [hgb] at h0 hp hsb htc
              have hhl := List.all_eq_true.mp hheadLocal b (List.mem_range.mpr hb)
              refine ⟨fun s hs => ?_, fun r hr => ?_⟩
              · have hsNe0 : s ≠ 0 := fun he => by subst he; simp [hs] at h0
                have hsCond : s = thenBb → b = condBb := fun he => by
                  subst he
                  simp only [Bool.or_eq_true, Bool.not_eq_true', List.contains_eq_mem,
                    decide_eq_false_iff_not, beq_iff_eq] at hp
                  exact hp.resolve_left (fun h => h hs)
                have hsLt : s < nBlk := decide_eq_true_eq.mp (List.all_eq_true.mp hsb s hs)
                exact ⟨hsLt, hsNe0, hsCond⟩
              · have hrLt : r < nInst := decide_eq_true_eq.mp (List.all_eq_true.mp htc r hr)
                have hrNH : r ∉ head := by
                  by_cases hbt : b = thenBb
                  · subst hbt; rw [hgetT] at hgb; cases Option.some.inj hgb; simp [htermT, irTermReads] at hr
                  · simp only [beq_iff_eq, hbt, ↓reduceIte, hgb, Bool.and_eq_true] at hhl
                    have := List.all_eq_true.mp hhl.1 r hr; simpa using this
                exact ⟨hrLt, hrNH⟩
            let b0 := m.blocks[0]!
            let blocks1 := m.blocks.setIfInBounds 0 { b0 with insts := acc.zeroPrependIds ++ b0.insts }
            let cbb' := blocks1[condBb]!
            let blocks2 := blocks1.setIfInBounds condBb { cbb' with term := .condBr cond thenBb joinBb }
            let blocks3 := blocks2.setIfInBounds thenBb { id := thenBb, insts := head, term := .br joinBb }
            let joinBlock : IrBlock := { id := joinBb, insts := acc.joinPhiIds, term := .condBr cond then1Bb eBb }
            let then1Block : IrBlock := { id := then1Bb, insts := tail, term := .br mergeBb }
            let blocks' := (blocks3.push joinBlock).push then1Block
            have hsz1 : blocks1.size = nBlk := by simp [blocks1, nBlk]
            have hsz2 : blocks2.size = nBlk := by simp [blocks2, hsz1]
            have hsz3 : blocks3.size = nBlk := by simp [blocks3, hsz2]
            have hbCond : ∃ cbb0, m.blocks[condBb]? = some cbb0 ∧ cbb0.term = .condBr cond thenBb eBb ∧
                blocks'[condBb]? = some { cbb0 with
                  insts := if condBb = 0 then acc.zeroPrependIds ++ cbb0.insts else cbb0.insts
                  term := .condBr cond thenBb joinBb } := by
              refine ⟨cbb, hgetC, htermC, ?_⟩
              simp only [blocks']
              rw [getElem?_push_lt _ _ _ (by simp only [Array.size_push, hsz3]; omega),
                  getElem?_push_lt _ _ _ (by rw [hsz3]; omega)]
              rw [getElem?_setIfInBounds_ne _ _ _ _ hcNeT]
              rw [getElem?_setIfInBounds_eq _ _ _ (by rw [hsz1]; omega)]
              by_cases hc0 : condBb = 0
              · subst hc0
                have hb0eq : b0 = cbb := by simp [b0, Array.getElem!_eq_getD, hgetC]
                have hm0 : 0 < m.blocks.size := Nat.pos_of_ne_zero hnBlkPos
                have hcb1 : cbb' = { cbb with insts := acc.zeroPrependIds ++ cbb.insts } := by
                  simp [cbb', blocks1, hm0, hb0eq]
                simp [hcb1]
              · have hcb1 : cbb' = cbb := by
                  simp [cbb', Array.getElem!_eq_getD, blocks1,
                    getElem?_setIfInBounds_ne _ _ _ _ hc0, hgetC]
                simp [hc0, hcb1]
            have hbThen : ∃ tbb0, m.blocks[thenBb]? = some tbb0 ∧ tbb0.insts = head ++ tail ∧ tbb0.term = .br mergeBb ∧
                blocks'[thenBb]? = some { id := thenBb, insts := head, term := .br joinBb } := by
              refine ⟨tbb, hgetT, htEq, htermT, ?_⟩
              simp only [blocks']
              rw [getElem?_push_lt _ _ _ (by simp only [Array.size_push, hsz3]; omega),
                  getElem?_push_lt _ _ _ (by rw [hsz3]; omega)]
              rw [getElem?_setIfInBounds_eq _ _ _ (by rw [hsz2]; omega)]
            have hbJoin : blocks'[joinBb]? = some { id := joinBb, insts := acc.phiMap.map Prod.snd, term := .condBr cond then1Bb eBb } := by
              simp only [blocks', joinBlock, haccInv.join_eq]
              rw [getElem?_push_lt _ _ _ (by simp only [Array.size_push, hsz3]; omega)]
              have hp : (blocks3.push { id := joinBb, insts := acc.phiMap.map Prod.snd, term := .condBr cond then1Bb eBb })[blocks3.size]? =
                  some { id := joinBb, insts := acc.phiMap.map Prod.snd, term := .condBr cond then1Bb eBb } :=
                Array.getElem?_push_size
              rwa [hsz3] at hp
            have hbThen1 : blocks'[then1Bb]? = some { id := then1Bb, insts := tail, term := .br mergeBb } := by
              simp only [blocks', then1Block]
              have hp : ((blocks3.push joinBlock).push { id := then1Bb, insts := tail, term := .br mergeBb })[(blocks3.push joinBlock).size]? =
                  some { id := then1Bb, insts := tail, term := .br mergeBb } :=
                Array.getElem?_push_size
              rwa [Array.size_push, hsz3] at hp
            have hbOther : ∀ b < nBlk, b ≠ condBb → b ≠ thenBb → ∀ bb, m.blocks[b]? = some bb →
                blocks'[b]? = some { bb with insts := if b = 0 then acc.zeroPrependIds ++ bb.insts else bb.insts } := by
              intro b hb hbC hbT bb hgb
              simp only [blocks']
              rw [getElem?_push_lt _ _ _ (by simp only [Array.size_push, hsz3]; omega),
                  getElem?_push_lt _ _ _ (by rw [hsz3]; omega)]
              rw [getElem?_setIfInBounds_ne _ _ _ _ hbT]
              rw [getElem?_setIfInBounds_ne _ _ _ _ hbC]
              by_cases hb0 : b = 0
              · subst hb0
                have hb0eq : b0 = bb := by simp [b0, Array.getElem!_eq_getD, hgb]
                rw [getElem?_setIfInBounds_eq _ _ _ (by omega)]; simp [hb0eq]
              · rw [getElem?_setIfInBounds_ne _ _ _ _ hb0]; simp [hb0, hgb]
            exact evalIrFrom_split_sim O mm m
              { m with insts := insts', blocks := blocks' }
              env nBlk nInst condBb thenBb cutPos cond eBb mergeBb joinBb then1Bb
              head tail acc.zeroPrependIds acc.phiMap
              rfl rfl rfl rfl rfl rfl rfl rfl
              hcLt htLt heLt hmLt htNe0 hcNeT heNeT heNe0 heNeC hmNe0 hmNeT hmNeC
              hcondLt hcondNH htailNH htailNd
              (fun i hi => (hthenPureM i (htEq ▸ List.mem_append_left tail hi)).2)
              (by simpa using hheadNoFwd)
              hheadEq hty' hphiTy haccInv.fst_nd (haccInv.join_eq ▸ haccInv.join_nd)
              hphiSub hphiLive hphiMapOk hzeroOk htailInst htailNone
              hblkInstOk hblkTermOk hbCond hbThen hbJoin hbThen1 hbOther
              fuel 0 0 initIrState initIrState obs
              (Nat.pos_of_ne_zero hnBlkPos) (Ne.symm htNe0) (Nat.pos_of_ne_zero hnBlkPos) (Ne.symm htNe0) (fun h => absurd h.symm heNe0)
              ⟨rfl, rfl, rfl, fun _ _ _ => rfl⟩ hrun

/-- Soundness of multi-step certified conditional-block splitting. -/
theorem checkSplitCondSteps_sound (O : ExtOracle) (mm : MathMode)
    (pre post : IrModule) (steps : List (Nat × Nat × Nat))
    (hchk : checkSplitCondSteps pre post steps = true)
    (env : RuntimeEnv) (fuel : Nat) (obs : FinalObs)
    (hrun : evalIr O mm pre env fuel = .done obs) :
    ∃ fuel', evalIr O mm post env fuel' = .done obs := by
  unfold checkSplitCondSteps at hchk
  cases happ : applySplitSteps pre steps with
  | none => simp [happ] at hchk
  | some m' =>
    simp [happ] at hchk; subst hchk
    induction steps generalizing pre fuel with
    | nil =>
      simp [applySplitSteps] at happ; subst happ
      exact ⟨fuel, hrun⟩
    | cons stp rest ih =>
      rcases stp with ⟨c, t, p⟩
      simp only [applySplitSteps, Option.bind_eq_bind] at happ
      cases h1 : splitOneCondBlock pre c t p with
      | none => simp [h1] at happ
      | some mid =>
        simp only [h1, Option.bind_some] at happ
        exact ih mid (2 * fuel + 1) (splitOneCondBlock_refines_evalIr O mm pre mid c t p env fuel obs h1 hrun) happ

-- ============================================================================
-- Positive & Negative Controls (core-only via `decide`)
-- ============================================================================

private def mkSplitBaseIr (blocks : Array IrBlock) (insts : Array IrInst) : IrModule :=
  { isVs := false, major := 3, minor := 0
    inputs := #[], outputs := #[], samplers := #[], scratchCounts := #[]
    defFloats := [], blocks := blocks, insts := insts
    extraVsPosField := none, extraFsColorField := none, outFieldCount := 0
    maxConstIdx := 31, hasRuntimeConstWrites := false
    useDirectBanks := false, useCompactInt := false
    isRawBufferPull := false, vertexDefaultStride := 0, vertexStreamStrides := #[] }

theorem pos_split_cond_block_accepted :
    let m : IrModule := mkSplitBaseIr
      #[
        { id := 0, insts := [0, 1], term := .condBr 0 1 2 },
        { id := 1, insts := [2, 3], term := .br 2 },
        { id := 2, insts := [4], term := .ret }
      ]
      #[
        { result := 0, ty := ⟨.bool, 1⟩, dead := false, payload := .constBool true },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsZeroF32 },
        { result := 2, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsOneF32 },
        { result := 3, ty := ⟨.float32, 1⟩, dead := false, payload := .unaryOp .neg 2 },
        { result := 4, ty := ⟨.float32, 1⟩, dead := false, payload := .phi [(1, 3), (0, 1)] }
      ]
    (splitOneCondBlock m 0 1 1).isSome = true := by
  decide

theorem buggy_split_non_unique_pred_rejected :
    let m : IrModule := mkSplitBaseIr
      #[
        { id := 0, insts := [0], term := .condBr 0 1 2 },
        { id := 1, insts := [1, 2], term := .br 3 },
        { id := 2, insts := [], term := .br 1 },
        { id := 3, insts := [], term := .ret }
      ]
      #[
        { result := 0, ty := ⟨.bool, 1⟩, dead := false, payload := .constBool true },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsOneF32 },
        { result := 2, ty := ⟨.float32, 1⟩, dead := false, payload := .unaryOp .neg 1 }
      ]
    splitOneCondBlock m 0 1 1 = none := by
  decide

theorem buggy_split_discard_in_then_rejected :
    let m : IrModule := mkSplitBaseIr
      #[
        { id := 0, insts := [0], term := .condBr 0 1 2 },
        { id := 1, insts := [1, 2], term := .br 2 },
        { id := 2, insts := [], term := .ret }
      ]
      #[
        { result := 0, ty := ⟨.bool, 1⟩, dead := false, payload := .constBool true },
        { result := 1, ty := ⟨.void, 0⟩, dead := false, payload := .discard none },
        { result := 2, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsOneF32 }
      ]
    splitOneCondBlock m 0 1 1 = none := by
  decide

theorem pos_split_else_phi_remapped :
    let m : IrModule := mkSplitBaseIr
      #[
        { id := 0, insts := [0, 1], term := .condBr 0 1 2 },
        { id := 1, insts := [2, 3], term := .br 2 },
        { id := 2, insts := [4], term := .ret }
      ]
      #[
        { result := 0, ty := ⟨.bool, 1⟩, dead := false, payload := .constBool true },
        { result := 1, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsZeroF32 },
        { result := 2, ty := ⟨.float32, 1⟩, dead := false, payload := .constFloat bitsOneF32 },
        { result := 3, ty := ⟨.float32, 1⟩, dead := false, payload := .unaryOp .neg 2 },
        { result := 4, ty := ⟨.float32, 1⟩, dead := false, payload := .phi [(1, 3), (0, 1)] }
      ]
    (match splitOneCondBlock m 0 1 1 with
     | some m' => match m'.insts[4]?.map (·.payload) with
                  | some (IrPayload.phi [(4, _), (3, 1)]) => true
                  | _ => false
     | none => false) = true := by
  decide

end Dxmt9MslValidator
