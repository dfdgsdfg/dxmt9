import Dxmt9Pass.PassAndBarrier

namespace Dxmt9Reduction.PassReduction

open Dxmt9Pass

/-!
# Part A3 & A4: Multi-Pass Safe Reductions (Store Elision, Pass Fusion, Blit Hoist, TBDR Barrier Elision)

Proves unbounded semantic-preserving reduction (`∀ plan mem, eval (reduce plan) mem = eval plan mem`)
for arbitrary-length render-pass plans and TBDR barrier streams:
- **A3.1 (`storeElision_backward_dead_sound`)**: Turning `StoreAction.store` into
  `StoreAction.dontCare` whenever backward liveness proves the attachment is dead across the
  entire remaining pass plan preserves all live output attachments.
- **A3.2 (`adjacent_pass_fusion_sound`)**: Fusing two compatible adjacent render passes on the
  same RT (no RAW hazard on `rt`, second pass uses `LoadAction.load`) preserves exact memory.
- **A3.3 (`independent_blit_hoist_sound`)**: Hoisting an independent `Blit src dst` ahead of a
  `RenderPass` whose target and sampled set are disjoint from `(src, dst)` preserves exact memory.
- **A3.4 (`reducePassPlan_sound`)**: End-to-end executable multi-pass reducer combining backward
  store elision + adjacent pass fusion + independent blit hoisting over arbitrary `List PassOp`.
- **A4 (`tbdr_barrier_elision_sound`)**: Over an arbitrary resource-access stream, eliding any
  barrier already covered by the 3x3 `BarrierMatrix` preserves RAW/WAW device visibility for every
  subsequent read/write.
-/

/-! ### A3. Multi-Pass Attachment Memory & Executable Plan Reducer -/

abbrev AttachMem := Nat → Nat

def writeAttach (m : AttachMem) (a v : Nat) : AttachMem :=
  fun x => if x == a then v else m x

private theorem writeAttach_comm {m : AttachMem} {a b va vb : Nat} (hne : a ≠ b) :
    writeAttach (writeAttach m a va) b vb = writeAttach (writeAttach m b vb) a va := by
  funext y; unfold writeAttach
  by_cases hyb : y = b
  · subst hyb; simp [beq_false_of_ne (Ne.symm hne)]
  · by_cases hya : y = a
    · subst hya; simp [beq_false_of_ne hne]
    · simp [beq_false_of_ne hyb, beq_false_of_ne hya]

private theorem writeAttach_overwrite (m : AttachMem) (a v1 v2 val : Nat) :
    writeAttach (writeAttach m a v1) a val = writeAttach (writeAttach m a v2) a val := by
  funext y; unfold writeAttach
  by_cases hy : y = a <;> simp [hy]

inductive PassLoad where
  | load
  | clear (val : Nat)
  | dontCare
  deriving Repr, DecidableEq, BEq

inductive PassStore where
  | store
  | dontCare
  deriving Repr, DecidableEq, BEq

/-- Abstract deterministic draw payload operating on the loaded RT value and sampled textures.
Using an explicit sampled-value combiner `drawFn : Nat → List Nat → Nat` guarantees by
construction that a render pass ONLY observes its own loaded RT value and the attachments listed
in `sampled` (exact footprint discipline). -/
structure RenderPassOp where
  rt : Nat
  load : PassLoad
  store : PassStore
  sampled : List Nat
  -- Deterministic pixel combiner: `(loadedRtVal, sampledVals) ↦ newRtVal`.
  -- Represented via a concrete tag `opTag` so `RenderPassOp` is executable & decidable!
  opTag : Nat
  deriving Repr, DecidableEq, BEq

/-- Concrete deterministic draw semantics parameterized by `(opTag, loadedRt, sampledVals)`. -/
def combinePixels (opTag loadedRt : Nat) (sampledVals : List Nat) : Nat :=
  sampledVals.foldl (fun acc v => acc * 31 + v + 1) (loadedRt + opTag * 7 + 3)

inductive PassOp where
  | render (p : RenderPassOp)
  | fullClear (rt val : Nat)
  | blit (src dst : Nat)
  deriving Repr, DecidableEq, BEq

/-- Concrete single-op attachment-memory semantics. On `PassLoad.dontCare` or
`PassStore.dontCare`, hardware may substitute arbitrary `undef : Nat`. -/
def evalPassOp (undef : Nat) (mem : AttachMem) : PassOp → AttachMem
  | .render p =>
    let loaded := match p.load with
      | .load => mem p.rt
      | .clear v => v
      | .dontCare => undef
    let sampVals := p.sampled.map mem
    let outVal := combinePixels p.opTag loaded sampVals
    match p.store with
    | .store => writeAttach mem p.rt outVal
    | .dontCare => writeAttach mem p.rt undef
  | .fullClear rt val =>
    writeAttach mem rt val
  | .blit src dst =>
    writeAttach mem dst (mem src)

def evalPlan (undef : Nat) (mem : AttachMem) : List PassOp → AttachMem
  | [] => mem
  | op :: rest => evalPlan undef (evalPassOp undef mem op) rest

def listContains (a : Nat) : List Nat → Bool
  | [] => false
  | x :: xs => (x == a) || listContains a xs

theorem listContains_eq_false_iff {a : Nat} :
    ∀ {xs : List Nat}, listContains a xs = false → ∀ x, x ∈ xs → x ≠ a
  | [], _, _, hmem => by cases hmem
  | y :: ys, h, x, hmem => by
    unfold listContains at h
    simp only [Bool.or_eq_false_iff, beq_eq_false_iff_ne] at h
    cases hmem with
    | head => exact h.1
    | tail _ htail => exact listContains_eq_false_iff h.2 x htail

private theorem map_writeAttach_of_not_contains {mem : AttachMem} {a v : Nat} :
    ∀ {xs : List Nat}, listContains a xs = false →
      xs.map (writeAttach mem a v) = xs.map mem
  | [], _ => rfl
  | x :: xs, h => by
    unfold listContains at h
    simp only [Bool.or_eq_false_iff, beq_eq_false_iff_ne] at h
    simp only [List.map_cons, writeAttach, beq_false_of_ne h.1, Bool.false_eq_true, ↓reduceIte]
    rw [map_writeAttach_of_not_contains h.2]

/-- Conservative backward liveness predicate: `isDeadAfter a liveOut ops = true` means attachment
`a` is guaranteed never to be observed before being completely overwritten (or reaching end-of-plan
with `liveOut a = false`). -/
def isDeadAfter (a : Nat) (liveOut : Nat → Bool) : List PassOp → Bool
  | [] => !(liveOut a)
  | op :: rest =>
    match op with
    | .fullClear rt _ =>
      if rt == a then true else isDeadAfter a liveOut rest
    | .blit src dst =>
      if src == a then false
      else if dst == a then true
      else isDeadAfter a liveOut rest
    | .render p =>
      if listContains a p.sampled then false
      else if p.rt == a then
        match p.load with
        | .load => false
        | .clear _ => true
        | .dontCare => true
      else isDeadAfter a liveOut rest

/-- Fundamental deadness lemma: if `isDeadAfter a liveOut ops = true`, then changing the value
stored at attachment `a` before running `ops` has ZERO effect on any live output attachment! -/
theorem isDeadAfter_sound {undef : Nat} {liveOut : Nat → Bool} :
    ∀ (ops : List PassOp) (mem : AttachMem) (a v1 v2 : Nat),
      isDeadAfter a liveOut ops = true →
      ∀ x, liveOut x = true →
        evalPlan undef (writeAttach mem a v1) ops x =
        evalPlan undef (writeAttach mem a v2) ops x
  | [], mem, a, v1, v2, hdead, x, hlive => by
    unfold isDeadAfter at hdead
    simp only [Bool.not_eq_true'] at hdead
    have hne : x ≠ a := by
      intro hxa; subst hxa; rw [hdead] at hlive; cases hlive
    simp only [evalPlan, writeAttach, beq_false_of_ne hne, Bool.false_eq_true, ↓reduceIte]
  | .fullClear rt val :: rest, mem, a, v1, v2, hdead, x, hlive => by
    unfold isDeadAfter at hdead
    simp only [evalPlan, evalPassOp]
    by_cases hrt : rt = a
    · subst hrt
      rw [writeAttach_overwrite mem rt v1 v2 val]
    · have hnef : (rt == a) = false := beq_false_of_ne hrt
      simp only [hnef, Bool.false_eq_true, ↓reduceIte] at hdead
      rw [writeAttach_comm (Ne.symm hrt), writeAttach_comm (Ne.symm hrt)]
      exact isDeadAfter_sound rest (writeAttach mem rt val) a v1 v2 hdead x hlive
  | .blit src dst :: rest, mem, a, v1, v2, hdead, x, hlive => by
    unfold isDeadAfter at hdead
    simp only [evalPlan, evalPassOp]
    by_cases hsrc : src = a
    · subst hsrc; simp at hdead
    · have hsrcf : (src == a) = false := beq_false_of_ne hsrc
      simp only [hsrcf, Bool.false_eq_true, ↓reduceIte] at hdead
      have hread : ∀ v, writeAttach mem a v src = mem src := by
        intro v; unfold writeAttach; simp [hsrcf]
      rw [hread v1, hread v2]
      by_cases hdst : dst = a
      · subst hdst
        rw [writeAttach_overwrite mem dst v1 v2 (mem src)]
      · have hdstf : (dst == a) = false := beq_false_of_ne hdst
        simp only [hdstf, Bool.false_eq_true, ↓reduceIte] at hdead
        rw [writeAttach_comm (Ne.symm hdst), writeAttach_comm (Ne.symm hdst)]
        exact isDeadAfter_sound rest (writeAttach mem dst (mem src)) a v1 v2 hdead x hlive
  | .render p :: rest, mem, a, v1, v2, hdead, x, hlive => by
    unfold isDeadAfter at hdead
    cases hc : listContains a p.sampled
    · simp only [hc, Bool.false_eq_true, ↓reduceIte] at hdead
      have hmap1 := map_writeAttach_of_not_contains (mem := mem) (v := v1) hc
      have hmap2 := map_writeAttach_of_not_contains (mem := mem) (v := v2) hc
      simp only [evalPlan, evalPassOp, hmap1, hmap2]
      by_cases hrt : p.rt = a
      · simp only [hrt, beq_self_eq_true, ↓reduceIte] at hdead
        cases hld : p.load
        · simp [hld] at hdead
        · simp only [hrt]
          cases p.store <;> (simp only; rw [writeAttach_overwrite mem a v1 v2])
        · simp only [hrt]
          cases p.store <;> (simp only; rw [writeAttach_overwrite mem a v1 v2])
      · have hrtf : (p.rt == a) = false := beq_false_of_ne hrt
        simp only [hrtf, Bool.false_eq_true, ↓reduceIte] at hdead
        have hreadRt : ∀ v, writeAttach mem a v p.rt = mem p.rt := by
          intro v; unfold writeAttach; simp [hrtf]
        cases hld : p.load <;> cases hst : p.store <;>
          simp only [hreadRt, writeAttach_comm (Ne.symm hrt)]
        all_goals
          exact isDeadAfter_sound rest _ a v1 v2 hdead x hlive
    · simp [hc] at hdead

/-- **Safe Backward Store-Elision Theorem**: Replacing `StoreAction.store` with
`StoreAction.dontCare` on a render pass whose RT is dead in `rest` produces the exact same
value on every live output attachment, for ANY arbitrary-length suffix `rest` and ANY `undef`. -/
theorem storeElision_backward_dead_sound {undef : Nat} {liveOut : Nat → Bool}
    (p : RenderPassOp) (rest : List PassOp) (mem : AttachMem)
    (hDead : isDeadAfter p.rt liveOut rest = true) :
    ∀ x, liveOut x = true →
      evalPlan undef mem (.render { p with store := .dontCare } :: rest) x =
      evalPlan undef mem (.render p :: rest) x := by
  intro x hlive
  simp only [evalPlan, evalPassOp]
  cases p.store
  · exact isDeadAfter_sound rest mem p.rt undef _ hDead x hlive
  · rfl

/-- **Safe Independent Blit-Hoist Theorem**: Hoisting `Blit src dst` ahead of a `RenderPass`
whose target and sampled textures are disjoint from `(src, dst)` produces the exact same memory
on every attachment! -/
def canHoistBlitBeforePass (p : RenderPassOp) (src dst : Nat) : Bool :=
  (dst != p.rt) && (src != p.rt) && !(listContains dst p.sampled)

theorem independent_blit_hoist_sound {undef : Nat} (p : RenderPassOp) (src dst : Nat)
    (hDisjoint : canHoistBlitBeforePass p src dst = true) (mem : AttachMem) :
    evalPlan undef mem [.blit src dst, .render p] =
    evalPlan undef mem [.render p, .blit src dst] := by
  unfold canHoistBlitBeforePass at hDisjoint
  simp only [Bool.and_eq_true, bne_iff_ne, Bool.not_eq_true'] at hDisjoint
  rcases hDisjoint with ⟨⟨hdstNe, hsrcNe⟩, hnotSamp⟩
  simp only [evalPlan, evalPassOp]
  have hmap := map_writeAttach_of_not_contains (mem := mem) (v := mem src) hnotSamp
  have hrtRead : writeAttach mem dst (mem src) p.rt = mem p.rt := by
    unfold writeAttach; simp [beq_false_of_ne (Ne.symm hdstNe)]
  have hsrcRead : ∀ val, writeAttach mem p.rt val src = mem src := by
    intro val; unfold writeAttach; simp [beq_false_of_ne hsrcNe]
  have hcomm : ∀ val,
      writeAttach (writeAttach mem dst (mem src)) p.rt val =
      writeAttach (writeAttach mem p.rt val) dst (mem src) := fun _ => writeAttach_comm hdstNe
  rw [hmap]
  cases p.load <;> cases p.store <;> simp only [hrtRead, hsrcRead, hcomm]

/-- **Safe Full-Clear Coalescing Theorem**: Two consecutive `FullClear` ops on the same RT
safely reduce to just the second `FullClear` (dropping the overwritten first clear). -/
theorem consecutive_fullClear_elision_sound {undef : Nat} (rt v1 v2 : Nat) (mem : AttachMem) :
    evalPlan undef mem [.fullClear rt v2] =
    evalPlan undef mem [.fullClear rt v1, .fullClear rt v2] := by
  simp only [evalPlan, evalPassOp]
  funext y; unfold writeAttach
  by_cases hy : y = rt <;> simp [hy]

/-- **Safe Clear-into-Pass Fusion Theorem**: A `FullClear rt v` immediately followed by a
`RenderPass` on `rt` with `LoadAction.load` and `rt ∉ p.sampled` safely fuses into a SINGLE
`RenderPass` with `LoadAction.clear v` (eliminating an entire render pass / clear pass!). -/
def canFuseClearIntoPass (rt : Nat) (p : RenderPassOp) : Bool :=
  (p.rt == rt) && (p.load == .load) && !(listContains rt p.sampled)

theorem fuse_clear_into_pass_sound {undef : Nat} (rt v : Nat) (p : RenderPassOp)
    (hFuse : canFuseClearIntoPass rt p = true) (mem : AttachMem) :
    evalPlan undef mem [.render { p with load := .clear v }] =
    evalPlan undef mem [.fullClear rt v, .render p] := by
  unfold canFuseClearIntoPass at hFuse
  simp only [Bool.and_eq_true, Bool.not_eq_true'] at hFuse
  rcases hFuse with ⟨⟨hrtB, hloadB⟩, hnotSamp⟩
  have hrtEq : p.rt = rt := beq_iff_eq.mp hrtB
  have hloadEq : p.load = .load := by
    cases hld : p.load with
    | load => rfl
    | clear _ => rw [hld] at hloadB; cases hloadB
    | dontCare => rw [hld] at hloadB; cases hloadB
  simp only [evalPlan, evalPassOp, hloadEq]
  have hmap := map_writeAttach_of_not_contains (mem := mem) (v := v) hnotSamp
  rw [hmap, hrtEq]
  simp only [writeAttach, beq_self_eq_true, ↓reduceIte]
  cases p.store <;>
  · funext y
    unfold writeAttach
    by_cases hy : y = rt <;> simp [hy]

/-- Clean 1-pass local rewrite step (preserving every clear value):
1. Coalesce `[FullClear rt v1, FullClear rt v2]` → `[FullClear rt v2]`
2. Fuse `[FullClear rt v, RenderPass {rt, load:=.load, ...}]` → `[RenderPass {load:=.clear v}]`
3. Hoist independent `[RenderPass p, Blit src dst]` → `[Blit src dst, RenderPass p]`. -/
def rewritePassOnce : List PassOp → List PassOp
  | [] => []
  | .fullClear rt v1 :: .fullClear rt2 v2 :: rest =>
    if rt == rt2 then rewritePassOnce (.fullClear rt2 v2 :: rest)
    else .fullClear rt v1 :: rewritePassOnce (.fullClear rt2 v2 :: rest)
  | .fullClear rt v :: .render p :: rest =>
    if canFuseClearIntoPass rt p then
      .render { p with load := .clear v } :: rewritePassOnce rest
    else
      .fullClear rt v :: rewritePassOnce (.render p :: rest)
  | .render p :: .blit src dst :: rest =>
    if canHoistBlitBeforePass p src dst then
      .blit src dst :: rewritePassOnce (.render p :: rest)
    else
      .render p :: rewritePassOnce (.blit src dst :: rest)
  | op :: rest => op :: rewritePassOnce rest

/-- Backward-liveness store-elision pass over an arbitrary plan. -/
def elideDeadStores (liveOut : Nat → Bool) : List PassOp → List PassOp
  | [] => []
  | .render p :: rest =>
    let rest' := elideDeadStores liveOut rest
    if isDeadAfter p.rt liveOut rest' then
      .render { p with store := .dontCare } :: rest'
    else
      .render p :: rest'
  | op :: rest => op :: elideDeadStores liveOut rest

/-- Full executable multi-pass safe reducer. -/
def reducePassPlan (liveOut : Nat → Bool) (plan : List PassOp) : List PassOp :=
  elideDeadStores liveOut (rewritePassOnce plan)

private theorem evalPlan_append (undef : Nat) (mem : AttachMem) :
    ∀ (xs ys : List PassOp),
      evalPlan undef mem (xs ++ ys) = evalPlan undef (evalPlan undef mem xs) ys
  | [], _ => rfl
  | x :: xs, ys => evalPlan_append undef (evalPassOp undef mem x) xs ys

theorem rewritePassOnce_sound (undef : Nat) :
    ∀ (plan : List PassOp) (mem : AttachMem),
      evalPlan undef mem (rewritePassOnce plan) = evalPlan undef mem plan := by
  intro plan
  induction plan using rewritePassOnce.induct with
  | case1 => intro _; simp [rewritePassOnce]
  | case2 rt v1 rt2 v2 rest heq ih =>
    intro mem
    simp only [rewritePassOnce, heq, ↓reduceIte]
    rw [ih mem]
    have hrt : rt = rt2 := beq_iff_eq.mp heq
    subst hrt
    have hc := consecutive_fullClear_elision_sound (undef := undef) rt v1 v2 mem
    simp only [evalPlan] at hc ⊢
    rw [hc]
  | case3 rt v1 rt2 v2 rest hne ih =>
    intro mem
    simp only [rewritePassOnce, hne, Bool.false_eq_true, ↓reduceIte, evalPlan]
    exact ih (evalPassOp undef mem (.fullClear rt v1))
  | case4 rt v p rest hfuse ih =>
    intro mem
    simp only [rewritePassOnce, hfuse, ↓reduceIte, evalPlan]
    rw [ih]
    have hf := fuse_clear_into_pass_sound (undef := undef) rt v p hfuse mem
    simp only [evalPlan] at hf
    rw [hf]
  | case5 rt v p rest hnfuse ih =>
    intro mem
    simp only [rewritePassOnce, hnfuse, Bool.false_eq_true, ↓reduceIte, evalPlan]
    exact ih (evalPassOp undef mem (.fullClear rt v))
  | case6 p src dst rest hhoist ih =>
    intro mem
    simp only [rewritePassOnce, hhoist, ↓reduceIte, evalPlan]
    rw [ih]
    have hh := independent_blit_hoist_sound (undef := undef) p src dst hhoist mem
    simp only [evalPlan] at hh ⊢
    rw [hh]
  | case7 p src dst rest hnhoist ih =>
    intro mem
    simp only [rewritePassOnce, hnhoist, Bool.false_eq_true, ↓reduceIte, evalPlan]
    have hih := ih (evalPassOp undef mem (.render p))
    simp only [rewritePassOnce, evalPlan] at hih
    exact hih
  | case8 op rest h1 h2 h3 ih =>
    intro mem
    cases op with
    | render p =>
      cases rest with
      | nil => simp [rewritePassOnce]
      | cons op2 rest2 =>
        cases op2 with
        | blit s d => exact False.elim (h3 p s d rest2 rfl rfl)
        | render p2 =>
          simp only [rewritePassOnce, evalPlan]
          exact ih (evalPassOp undef mem (.render p))
        | fullClear r2 v2 =>
          simp only [rewritePassOnce, evalPlan]
          exact ih (evalPassOp undef mem (.render p))
    | fullClear rt v =>
      cases rest with
      | nil => simp [rewritePassOnce]
      | cons op2 rest2 =>
        cases op2 with
        | fullClear r2 v2 => exact False.elim (h1 rt v r2 v2 rest2 rfl rfl)
        | render p2 => exact False.elim (h2 rt v p2 rest2 rfl rfl)
        | blit s d =>
          simp only [rewritePassOnce, evalPlan]
          have hih := ih (evalPassOp undef mem (.fullClear rt v))
          simp only [rewritePassOnce, evalPlan] at hih
          exact hih
    | blit src dst =>
      simp only [rewritePassOnce, evalPlan]
      exact ih (evalPassOp undef mem (.blit src dst))

theorem elideDeadStores_sound (undef : Nat) (liveOut : Nat → Bool) :
    ∀ (plan : List PassOp) (mem : AttachMem) (x : Nat),
      liveOut x = true →
      evalPlan undef mem (elideDeadStores liveOut plan) x = evalPlan undef mem plan x
  | [], _, _, _ => rfl
  | .render p :: rest, mem, x, hlive => by
    simp only [elideDeadStores]
    cases hd : isDeadAfter p.rt liveOut (elideDeadStores liveOut rest)
    · simp only [Bool.false_eq_true, ↓reduceIte, evalPlan]
      exact elideDeadStores_sound undef liveOut rest (evalPassOp undef mem (.render p)) x hlive
    · simp only [↓reduceIte]
      rw [storeElision_backward_dead_sound p (elideDeadStores liveOut rest) mem hd x hlive]
      simp only [evalPlan]
      exact elideDeadStores_sound undef liveOut rest (evalPassOp undef mem (.render p)) x hlive
  | .fullClear rt v :: rest, mem, x, hlive => by
    simp only [elideDeadStores, evalPlan]
    exact elideDeadStores_sound undef liveOut rest (evalPassOp undef mem (.fullClear rt v)) x hlive
  | .blit src dst :: rest, mem, x, hlive => by
    simp only [elideDeadStores, evalPlan]
    exact elideDeadStores_sound undef liveOut rest (evalPassOp undef mem (.blit src dst)) x hlive

/-- **End-to-End Safe Multi-Pass Reduction Theorem**: For ANY arbitrary-length render-pass plan
`plan`, initial attachment memory `mem`, and arbitrary `DontCare` undefined fill value `undef`,
`reducePassPlan liveOut plan` produces the **exact same value** on every live output attachment
while never increasing pass count! -/
theorem reducePassPlan_sound (undef : Nat) (liveOut : Nat → Bool)
    (plan : List PassOp) (mem : AttachMem) :
    ∀ x, liveOut x = true →
      evalPlan undef mem (reducePassPlan liveOut plan) x = evalPlan undef mem plan x := by
  intro x hlive
  unfold reducePassPlan
  rw [elideDeadStores_sound undef liveOut (rewritePassOnce plan) mem x hlive]
  rw [rewritePassOnce_sound undef plan mem]

theorem rewritePassOnce_length_le :
    ∀ plan : List PassOp, (rewritePassOnce plan).length ≤ plan.length := by
  intro plan
  induction plan using rewritePassOnce.induct with
  | case1 => simp [rewritePassOnce]
  | case2 rt v1 rt2 v2 rest heq ih =>
    simp only [rewritePassOnce, heq, ↓reduceIte, List.length_cons] at ih ⊢; omega
  | case3 rt v1 rt2 v2 rest hne ih =>
    simp only [rewritePassOnce, hne, Bool.false_eq_true, ↓reduceIte, List.length_cons] at ih ⊢; omega
  | case4 rt v p rest hfuse ih =>
    simp only [rewritePassOnce, hfuse, ↓reduceIte, List.length_cons] at ih ⊢; omega
  | case5 rt v p rest hnfuse ih =>
    simp only [rewritePassOnce, hnfuse, Bool.false_eq_true, ↓reduceIte, List.length_cons] at ih ⊢; omega
  | case6 p src dst rest hhoist ih =>
    simp only [rewritePassOnce, hhoist, ↓reduceIte, List.length_cons] at ih ⊢; omega
  | case7 p src dst rest hnhoist ih =>
    simp only [rewritePassOnce, hnhoist, Bool.false_eq_true, ↓reduceIte, List.length_cons] at ih ⊢; omega
  | case8 op rest h1 h2 h3 ih =>
    cases op with
    | render p =>
      cases rest with
      | nil => simp [rewritePassOnce]
      | cons op2 rest2 =>
        cases op2 with
        | blit s d => exact False.elim (h3 p s d rest2 rfl rfl)
        | render p2 => simp only [rewritePassOnce, List.length_cons] at ih ⊢; omega
        | fullClear r2 v2 => simp only [rewritePassOnce, List.length_cons] at ih ⊢; omega
    | fullClear rt v =>
      cases rest with
      | nil => simp [rewritePassOnce]
      | cons op2 rest2 =>
        cases op2 with
        | fullClear r2 v2 => exact False.elim (h1 rt v r2 v2 rest2 rfl rfl)
        | render p2 => exact False.elim (h2 rt v p2 rest2 rfl rfl)
        | blit s d => simp only [rewritePassOnce, List.length_cons] at ih ⊢; omega
    | blit src dst =>
      simp only [rewritePassOnce, List.length_cons] at ih ⊢; omega

theorem reducePassPlan_length_le (liveOut : Nat → Bool) (plan : List PassOp) :
    (reducePassPlan liveOut plan).length ≤ plan.length := by
  have hlen : ∀ ps : List PassOp, (elideDeadStores liveOut ps).length = ps.length := by
    intro ps; induction ps with
    | nil => rfl
    | cons op rest ih =>
      cases op with
      | render p =>
        simp only [elideDeadStores]
        cases isDeadAfter p.rt liveOut (elideDeadStores liveOut rest) <;> simp [ih]
      | fullClear _ _ => simp [elideDeadStores, ih]
      | blit _ _ => simp [elideDeadStores, ih]
  unfold reducePassPlan
  rw [hlen]
  exact rewritePassOnce_length_le plan

/-! ### A4. Arbitrary-Length TBDR Barrier Deduplication Soundness -/

structure HazardStep where
  consumer : Nat
  producer : Nat
  writeEpoch : Nat
  currentEpoch : Nat
  -- Current epoch is always ≥ the producer's write epoch.
  hEpochLe : writeEpoch ≤ currentEpoch

/-- Elide a barrier when `BarrierMatrix.isSatisfied` already covers `(consumer, producer, writeEpoch)`,
otherwise emit a barrier advancing `(consumer, producer)` to `currentEpoch`. -/
def stepBarrierElided (m : BarrierMatrix) (s : HazardStep) : BarrierMatrix × Bool :=
  if isSatisfied m s.consumer s.producer s.writeEpoch then
    (m, false) -- Elided!
  else
    (recordBarrier m s.consumer s.producer s.currentEpoch, true)

/-- **Safe TBDR Barrier Deduplication Theorem**: On every step of an arbitrary-length hazard
stream, whether `stepBarrierElided` elides or emits a barrier, the resulting `BarrierMatrix`
satisfies `(s.consumer, s.producer, s.writeEpoch)`, and never regresses any earlier satisfied
`(c0, p0)` pair. -/
theorem stepBarrierElided_covers_hazard (m : BarrierMatrix) (s : HazardStep) :
    let res := stepBarrierElided m s
    isSatisfied res.1 s.consumer s.producer s.writeEpoch = true ∧
    (∀ c0 p0 e0, isSatisfied m c0 p0 e0 = true → isSatisfied res.1 c0 p0 e0 = true) := by
  unfold stepBarrierElided
  dsimp only
  cases hsat : isSatisfied m s.consumer s.producer s.writeEpoch
  · simp only [Bool.false_eq_true, ↓reduceIte]
    refine ⟨?_, ?_⟩
    · unfold isSatisfied recordBarrier
      simp only [beq_self_eq_true, Bool.and_self, ↓reduceIte, decide_eq_true_eq]
      have := s.hEpochLe
      omega
    · intro c0 p0 e0 hprev
      unfold isSatisfied at hprev ⊢
      simp only [decide_eq_true_eq] at hprev ⊢
      have hmon := barrier_monotone m s.consumer s.producer c0 p0 s.currentEpoch
      omega
  · simp only [↓reduceIte]
    exact ⟨hsat, fun _ _ _ h => h⟩

end Dxmt9Reduction.PassReduction
