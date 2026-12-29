import Dxmt9AirValidator.ValidatorCore

/-!
# Certified AIR Validator — Helper Proof Lemmas (`F-SHADER-3.1`–`3.4`)

Self-contained lemmas for list/array lookup, symbolic packing and closedness,
conservative `vlk` out-of-bounds zeroing, monotone `discarded` shifting,
`Phi` prefix splitting and evaluation, initialization/aux seed soundness,
length/non-ret-output preservation, and `symIrLookup = none` invariance.
-/

namespace Dxmt9AirValidator

-- ============================================================================
-- List / Array / Lookup Helpers
-- ============================================================================

theorem getElem?_lt_size {α : Type} {a : Array α} {i : Nat} {x : α}
    (h : a[i]? = some x) : i < a.size := by
  cases Nat.lt_or_ge i a.size with
  | inl hl => exact hl
  | inr hg => rw [Array.getElem?_eq_none hg] at h; cases h

theorem find_fst_eq_map {α β : Type} (p : Nat → Bool) (f : α → β) :
    ∀ (xs : List (Nat × α)),
      (xs.map (fun e => (e.1, f e.2))).find? (fun e => p e.1) =
        (xs.find? (fun e => p e.1)).map (fun e => (e.1, f e.2))
  | [] => rfl
  | (k, _) :: tl => by
    simp only [List.map_cons, List.find?_cons]
    cases p k <;> simp [find_fst_eq_map p f tl]

theorem find?_append_opt {α : Type} (p : α → Bool) (xs ys : List α) :
    (xs ++ ys).find? p =
      match xs.find? p with
      | some x => some x
      | none => ys.find? p := by
  induction xs with
  | nil => rfl
  | cons x rest ih =>
    simp only [List.cons_append, List.find?_cons]
    cases p x <;> simp [ih]

theorem symAir_split3 {xs ys zs : List (Nat × SymVal)} {id : Nat} {sv : SymVal}
    (h : symAirLookup? (xs ++ ys ++ zs) id = some sv) :
    symAirLookup? xs id = some sv ∨ symAirLookup? ys id = some sv ∨ symAirLookup? zs id = some sv := by
  unfold symAirLookup? at h ⊢
  rw [find?_append_opt, find?_append_opt] at h
  cases hx : xs.find? (fun e => e.1 == id) with
  | some _ => simp only [hx, Option.map_some, Option.some.injEq] at h; left; simp [h]
  | none =>
    simp only [hx] at h
    cases hy : ys.find? (fun e => e.1 == id) with
    | some _ => simp only [hy, Option.map_some, Option.some.injEq] at h; right; left; simp [h]
    | none => simp only [hy] at h; right; right; exact h

theorem mem_dedupAdd {xs acc : List Nat} {z : Nat}
    (h : z ∈ dedupAdd acc xs) : z ∈ acc ∨ z ∈ xs := by
  unfold dedupAdd at h
  induction xs generalizing acc with
  | nil => exact Or.inl h
  | cons x xr ih =>
    simp only [List.foldl_cons] at h
    rcases ih h with h1 | h2
    · split at h1
      · exact Or.inl h1
      · rcases List.mem_cons.mp h1 with rfl | h1'
        · exact Or.inr (List.mem_cons_self ..)
        · exact Or.inl h1'
    · exact Or.inr (List.mem_cons_of_mem _ h2)

theorem mem_dedupAdd_left {xs acc : List Nat} {z : Nat} (h : z ∈ acc) :
    z ∈ dedupAdd acc xs := by
  unfold dedupAdd
  induction xs generalizing acc with
  | nil => exact h
  | cons x xr ih =>
    simp only [List.foldl_cons]
    apply ih
    cases acc.contains x
    · exact List.mem_cons_of_mem _ h
    · exact h

theorem mem_dedupAdd_right {xs acc : List Nat} {z : Nat} (h : z ∈ xs) :
    z ∈ dedupAdd acc xs := by
  unfold dedupAdd
  induction xs generalizing acc with
  | nil => cases h
  | cons x xr ih =>
    simp only [List.foldl_cons]
    rcases List.mem_cons.mp h with rfl | hz'
    · cases hc : acc.contains z with
      | true =>
        simp only [↓reduceIte]
        exact mem_dedupAdd_left (List.contains_iff_mem.mp hc)
      | false =>
        simp only [Bool.false_eq_true, ↓reduceIte]
        exact mem_dedupAdd_left (List.mem_cons_self ..)
    · exact ih hz'

-- ============================================================================
-- Symbolic Packing, Closedness & Well-Formedness
-- ============================================================================

theorem evalSymV_packLanesSym (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal) (m : Nat) (v : SymV) :
    evalSymV O mm env irE hist (packLanesSym m v) =
      packLanes m (evalSymV O mm env irE hist v) := by
  unfold packLanesSym packLanes evalSymV
  have haux : ∀ idxs : List Nat,
      (idxs.filterMap (fun c => v[c]?)).map (evalSymS O mm env irE hist) =
      idxs.filterMap (fun c => (v.map (evalSymS O mm env irE hist))[c]?) := by
    intro idxs
    induction idxs with
    | nil => rfl
    | cons c cs ih =>
      simp only [List.filterMap_cons, List.getElem?_map]
      cases v[c]? with
      | none => simp [ih]
      | some _ => simp [ih]
  exact haux _

theorem evalSymS_closed_congr (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE1 irE2 : Nat → VecVal) (h1 h2 : Nat → Nat → Nat → VecVal) :
    ∀ (s : SymS), symSClosed s = true →
      evalSymS O mm env irE1 h1 s = evalSymS O mm env irE2 h2 s
  | .leaf (.var _ _), hc => by cases hc
  | .leaf .undef, _ | .leaf (.bool _), _ | .leaf (.i32 _), _ | .leaf (.f32 _), _
  | .leaf (.f16 _), _ | .leaf (.input _ _), _ | .leaf (.tileColor _ _), _
  | .leaf .vertexId, _ | .leaf .instanceId, _ | .leaf (.funcConst _), _
  | .leaf (.constInt _ _), _ | .leaf (.runtimeUniform _ _ _), _
  | .leaf (.texWidth _ _), _ | .leaf (.texHeight _ _), _ => rfl
  | .un _ a, hc => by
    simp only [evalSymS, evalSymS_closed_congr O mm env irE1 irE2 h1 h2 a hc]
  | .bin _ a b, hc => by
    simp only [symSClosed, Bool.and_eq_true] at hc
    simp only [evalSymS,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 a hc.1,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 b hc.2]
  | .tri _ a b c, hc => by
    simp only [symSClosed, Bool.and_eq_true] at hc
    simp only [evalSymS,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 a hc.1.1,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 b hc.1.2,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 c hc.2]
  | .dot2 a0 a1 b0 b1, hc => by
    simp only [symSClosed, Bool.and_eq_true] at hc
    simp only [evalSymS,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 a0 hc.1.1.1,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 a1 hc.1.1.2,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 b0 hc.1.2,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 b1 hc.2]
  | .dot3 a0 a1 a2 b0 b1 b2, hc => by
    simp only [symSClosed, Bool.and_eq_true] at hc
    simp only [evalSymS,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 a0 hc.1.1.1.1.1,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 a1 hc.1.1.1.1.2,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 a2 hc.1.1.1.2,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 b0 hc.1.1.2,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 b1 hc.1.2,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 b2 hc.2]
  | .dot4 a0 a1 a2 a3 b0 b1 b2 b3, hc => by
    simp only [symSClosed, Bool.and_eq_true] at hc
    simp only [evalSymS,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 a0 hc.1.1.1.1.1.1.1,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 a1 hc.1.1.1.1.1.1.2,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 a2 hc.1.1.1.1.1.2,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 a3 hc.1.1.1.1.2,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 b0 hc.1.1.1.2,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 b1 hc.1.1.2,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 b2 hc.1.2,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 b3 hc.2]
  | .constFloat idx _, hc => by
    simp only [evalSymS, evalSymS_closed_congr O mm env irE1 irE2 h1 h2 idx hc]
  | .rawStreamLoad _ off _, hc => by
    simp only [evalSymS, evalSymS_closed_congr O mm env irE1 irE2 h1 h2 off hc]
  | .scratchLoad _ _ _ _, hc => by cases hc
  | .sample _ c0 c1 c2 c3 _ bias _ sRef _ d0 d1 d2 d3 d4 d5 _, hc => by
    simp only [symSClosed, Bool.and_eq_true] at hc
    simp only [evalSymS,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 c0 hc.1.1.1.1.1.1.1.1.1.1.1,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 c1 hc.1.1.1.1.1.1.1.1.1.1.2,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 c2 hc.1.1.1.1.1.1.1.1.1.2,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 c3 hc.1.1.1.1.1.1.1.1.2,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 bias hc.1.1.1.1.1.1.1.2,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 sRef hc.1.1.1.1.1.1.2,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 d0 hc.1.1.1.1.1.2,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 d1 hc.1.1.1.1.2,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 d2 hc.1.1.1.2,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 d3 hc.1.1.2,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 d4 hc.1.2,
      evalSymS_closed_congr O mm env irE1 irE2 h1 h2 d5 hc.2]

theorem symSClosed_symSWf (s : SymS) (hc : symSClosed s = true) (maxVer : Nat) :
    symSWf maxVer s := by
  induction s with
  | leaf _ => trivial
  | un _ a ih => exact ih hc
  | bin _ a b iha ihb =>
    simp only [symSClosed, Bool.and_eq_true] at hc
    exact ⟨iha hc.1, ihb hc.2⟩
  | tri _ a b c iha ihb ihc =>
    simp only [symSClosed, Bool.and_eq_true] at hc
    exact ⟨iha hc.1.1, ihb hc.1.2, ihc hc.2⟩
  | dot2 a0 a1 b0 b1 i0 i1 i2 i3 =>
    simp only [symSClosed, Bool.and_eq_true] at hc
    exact ⟨i0 hc.1.1.1, i1 hc.1.1.2, i2 hc.1.2, i3 hc.2⟩
  | dot3 a0 a1 a2 b0 b1 b2 i0 i1 i2 i3 i4 i5 =>
    simp only [symSClosed, Bool.and_eq_true] at hc
    exact ⟨i0 hc.1.1.1.1.1, i1 hc.1.1.1.1.2, i2 hc.1.1.1.2, i3 hc.1.1.2, i4 hc.1.2, i5 hc.2⟩
  | dot4 a0 a1 a2 a3 b0 b1 b2 b3 i0 i1 i2 i3 i4 i5 i6 i7 =>
    simp only [symSClosed, Bool.and_eq_true] at hc
    exact ⟨i0 hc.1.1.1.1.1.1.1, i1 hc.1.1.1.1.1.1.2, i2 hc.1.1.1.1.1.2, i3 hc.1.1.1.1.2,
           i4 hc.1.1.1.2, i5 hc.1.1.2, i6 hc.1.2, i7 hc.2⟩
  | constFloat idx _ ih => exact ih hc
  | rawStreamLoad _ off _ ih => exact ih hc
  | scratchLoad _ _ _ _ => cases hc
  | sample _ c0 c1 c2 c3 _ bias _ sRef _ d0 d1 d2 d3 d4 d5 _
    ic0 ic1 ic2 ic3 ib ir id0 id1 id2 id3 id4 id5 =>
    simp only [symSClosed, Bool.and_eq_true] at hc
    exact ⟨ic0 hc.1.1.1.1.1.1.1.1.1.1.1, ic1 hc.1.1.1.1.1.1.1.1.1.1.2,
           ic2 hc.1.1.1.1.1.1.1.1.1.2, ic3 hc.1.1.1.1.1.1.1.1.2,
           ib hc.1.1.1.1.1.1.1.2, ir hc.1.1.1.1.1.1.2,
           id0 hc.1.1.1.1.1.2, id1 hc.1.1.1.1.2, id2 hc.1.1.1.2,
           id3 hc.1.1.2, id4 hc.1.2, id5 hc.2⟩

theorem evalSymV_closed_congr (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE1 irE2 : Nat → VecVal) (h1 h2 : Nat → Nat → Nat → VecVal)
    (v : SymV) (hc : v.all symSClosed = true) :
    evalSymV O mm env irE1 h1 v = evalSymV O mm env irE2 h2 v := by
  unfold evalSymV
  exact List.map_congr_left fun s hs =>
    evalSymS_closed_congr O mm env irE1 irE2 h1 h2 s (List.all_eq_true.mp hc s hs)

private theorem symSWf_symIbin' {maxVer : Nat} {op : IntBinOp} {a b : SymS}
    (ha : symSWf maxVer a) (hb : symSWf maxVer b) : symSWf maxVer (symIbin op a b) := by
  unfold symIbin
  cases a with
  | leaf la =>
    cases la with
    | i32 _ =>
      cases b with
      | leaf lb =>
        cases lb with
        | i32 _ => cases op <;> trivial
        | _ => exact ⟨ha, hb⟩
      | _ => exact ⟨ha, hb⟩
    | _ => exact ⟨ha, hb⟩
  | _ => exact ⟨ha, hb⟩

private theorem symSWf_symIcmp' {maxVer : Nat} {p : IcmpPred} {a b : SymS}
    (ha : symSWf maxVer a) (hb : symSWf maxVer b) : symSWf maxVer (symIcmp p a b) := by
  unfold symIcmp
  cases a with
  | leaf la =>
    cases la with
    | i32 _ =>
      cases b with
      | leaf lb =>
        cases lb with
        | i32 _ => trivial
        | _ => exact ⟨ha, hb⟩
      | _ => exact ⟨ha, hb⟩
    | _ => exact ⟨ha, hb⟩
  | _ => exact ⟨ha, hb⟩

private theorem symSWf_symSelectVal_icmp {maxVer : Nat} {mm : MathMode}
    {p : IcmpPred} {a b t f : SymS}
    (ha : symSWf maxVer a) (hb : symSWf maxVer b)
    (ht : symSWf maxVer t) (hf : symSWf maxVer f) :
    symSWf maxVer (symSelectVal mm (symIcmp p a b) t f) := by
  have hmk : ∀ (c : SymS), (c = .leaf (.bool true) ∨ c = .leaf (.bool false) ∨
      ∃ q x y, c = .bin (.icmp q) x y) →
      symSWf maxVer c → symSWf maxVer (symSelectVal mm c t f) := by
    intro c hkind hc
    unfold symSelectVal
    rcases hkind with rfl | rfl | ⟨q, x, y, rfl⟩
    · exact ht
    · exact hf
    · exact ⟨hc, ht, hf⟩
  have hcmp : symIcmp p a b = .leaf (.bool true) ∨ symIcmp p a b = .leaf (.bool false) ∨
      ∃ q x y, symIcmp p a b = .bin (.icmp q) x y := by
    unfold symIcmp
    cases a with
    | leaf la =>
      cases la with
      | i32 wa =>
        cases b with
        | leaf lb =>
          cases lb with
          | i32 wb => cases evalIcmp p wa wb <;> simp
          | _ => exact Or.inr (Or.inr ⟨p, _, _, rfl⟩)
        | _ => exact Or.inr (Or.inr ⟨p, _, _, rfl⟩)
      | _ => exact Or.inr (Or.inr ⟨p, _, _, rfl⟩)
    | _ => exact Or.inr (Or.inr ⟨p, _, _, rfl⟩)
  exact hmk (symIcmp p a b) hcmp (symSWf_symIcmp' ha hb)

theorem symSWf_symRawStreamBase' {maxVer : Nat} {mm : MathMode} {cfg : IrModuleCfg} {stream : Nat} :
    symSWf maxVer (symRawStreamBase mm cfg stream) := by
  have hBit : ∀ s, symSWf maxVer s → symSWf maxVer (symBitcastToI32 s) := fun s hs => by
    cases s with
    | leaf l => cases l <;> first | trivial | exact hs
    | _ => exact hs
  have hRU : ∀ (src : RuntimeUniformSource) (slot k : Nat),
      symSWf maxVer (((List.range 4).map fun c => SymS.leaf (.runtimeUniform src slot c)).getD k sUndef) := by
    intro src slot k
    match k with
    | 0 | 1 | 2 | 3 => trivial
    | _ + 4 => trivial
  unfold symRawStreamBase symExtractU32
  split
  · exact symSWf_symIbin' (hBit _ (hRU _ _ _))
      (symSWf_symIbin'
        (symSWf_symSelectVal_icmp (symSWf_symIbin' trivial (hBit _ (hRU _ _ _))) trivial
          trivial (symSWf_symIbin' trivial (hBit _ (hRU _ _ _))))
        (symSWf_symSelectVal_icmp (hBit _ (hRU _ _ _)) trivial (hBit _ (hRU _ _ _)) trivial))
  · exact symSWf_symIbin'
      (symSWf_symSelectVal_icmp (hBit _ (hRU _ _ _)) trivial
        (symSWf_symIbin' trivial (symSWf_symSelectVal_icmp (hBit _ (hRU _ _ _)) trivial (hBit _ (hRU _ _ _)) trivial))
        (symSWf_symSelectVal_icmp (symSWf_symIbin' trivial (hBit _ (hRU _ _ _))) trivial
          trivial (symSWf_symIbin' trivial (hBit _ (hRU _ _ _)))))
      trivial

theorem symVClosed_symAirConst (consts : Array AirConst) :
    ∀ fuel cIdx, (symAirConst consts fuel cIdx).all symSClosed = true
  | 0, _ => rfl
  | fuel + 1, cIdx => by
    unfold symAirConst
    cases consts[cIdx]? with
    | none => rfl
    | some c =>
      cases c with
      | cNull => rfl
      | cUndef _ => simp [List.all_replicate, symSClosed, sUndef]
      | cInt _ isBool => cases isBool <;> rfl
      | cF32 _ => rfl
      | cF16 _ => rfl
      | cAgg elems =>
        rw [List.all_eq_true]
        intro s hs
        rw [List.mem_flatMap] at hs
        rcases hs with ⟨e, _, hse⟩
        exact List.all_eq_true.mp (symVClosed_symAirConst consts fuel e) s hse

private theorem symVClosed_pureConstSymForIr (m : IrModule) (id : Nat) (cs : SymV)
    (h : pureConstSymForIr m id = some cs) : cs.all symSClosed = true := by
  unfold pureConstSymForIr at h
  cases hi : m.insts[id]? with
  | none => simp [hi] at h
  | some inst =>
    simp only [hi] at h
    cases hp : inst.payload with
    | constFloat _ | constFloat4 _ _ _ _ =>
      simp only [hp] at h
      by_cases hTy : (inst.ty.scalar == .float16) = true
      · simp only [hTy, ↓reduceIte, Option.some.injEq] at h; rw [← h]; rfl
      · simp only [hTy, Bool.false_eq_true, ↓reduceIte, Option.some.injEq] at h; rw [← h]; rfl
    | constInt _ | constUInt _ | constBool _ =>
      simp only [hp] at h; cases h; rfl
    | loadConstFloat idx rel =>
      simp only [hp] at h
      cases rel with
      | some _ => cases h
      | none =>
        cases hrt : (!m.hasRuntimeConstWrites) with
        | false => simp [hrt] at h
        | true =>
          simp only [hrt, ↓reduceIte] at h
          cases hdf : lookupDefFloat m.defFloats idx with
          | none => simp [hdf] at h
          | some dv =>
            simp only [hdf] at h
            cases dv with
            | nil => cases h
            | cons v0 r0 =>
              cases v0 <;> try cases h
              cases r0 with
              | nil => cases h
              | cons v1 r1 =>
                cases v1 <;> try cases h
                cases r1 with
                | nil => cases h
                | cons v2 r2 =>
                  cases v2 <;> try cases h
                  cases r2 with
                  | nil => cases h
                  | cons v3 r3 =>
                    cases v3 <;> try cases h
                    cases r3 with
                    | nil => cases h; rfl
                    | cons _ _ => cases h
    | loadInput iid =>
      simp only [hp] at h
      cases hskip : (m.isRawBufferPull || m.isVs) with
      | true => simp [hskip] at h
      | false =>
        simp only [hskip, Bool.false_eq_true, ↓reduceIte] at h
        cases hin : m.inputs[iid]? with
        | none => simp [hin] at h
        | some info =>
          simp only [hin] at h
          by_cases h6 : info.kindTag = 6
          · simp [h6] at h; cases h; rfl
          · by_cases h7 : info.kindTag = 7
            · simp [h7] at h; cases h; rfl
            · by_cases h8 : info.kindTag = 8
              · simp [h8] at h; cases h; rfl
              · rcases Nat.eq_or_lt_of_le (Nat.zero_le info.kindTag) with _ | _
                · have hk : info.kindTag = 0 := by omega
                  simp [hk] at h
                · cases hk : info.kindTag with
                  | zero => omega
                  | succ k1 =>
                    cases k1 with
                    | zero => simp [hk] at h
                    | succ k2 =>
                      cases k2 with
                      | zero => simp [hk] at h
                      | succ k3 =>
                        cases k3 with
                        | zero => simp [hk] at h
                        | succ k4 =>
                          cases k4 with
                          | zero => simp [hk] at h
                          | succ k5 =>
                            cases k5 with
                            | zero => simp [hk] at h
                            | succ k6 =>
                              cases k6 with
                              | zero => omega
                              | succ k7 =>
                                cases k7 with
                                | zero => omega
                                | succ k8 =>
                                  cases k8 with
                                  | zero => omega
                                  | succ _ => simp [hk] at h
    | _ => simp only [hp] at h; cases h

theorem symVClosed_seedSymForIr (m : IrModule) (air : AirModule) (w : TranslationWitness)
    (id : Nat) (cSym : SymV) (h : seedSymForIr? m air w id = some cSym) :
    cSym.all symSClosed = true := by
  unfold seedSymForIr? at h
  cases hi : m.insts[id]? with
  | none => simp [hi] at h
  | some inst =>
    simp only [hi] at h
    split at h
    · cases h
    · cases hpc : pureConstSymForIr m id with
      | some cs =>
        simp only [hpc, Option.some.injEq] at h; subst h
        exact symVClosed_pureConstSymForIr m id cs hpc
      | none =>
        simp only [hpc] at h
        cases hm : w.valMap[id]?.join with
        | none => simp [hm] at h
        | some airId =>
          simp only [hm] at h
          split at h
          · cases hs : symAirLookup? (initAirSeedSymVals air) airId with
            | none => simp [hs] at h
            | some sv =>
              cases sv with
              | vec vv =>
                simp only [hs] at h
                split at h
                · rename_i hok
                  simp only [Option.some.injEq] at h; subst h
                  exact (Bool.and_eq_true _ _ |>.mp hok).2
                · cases h
              | agg _ | ptr _ => simp [hs] at h
          · cases h

theorem symVWf_seedSymForIr (m : IrModule) (air : AirModule) (w : TranslationWitness)
    (ver id : Nat) : symVWf ver (seedSymForIr m air w id) := by
  unfold seedSymForIr
  cases hs : seedSymForIr? m air w id with
  | none =>
    intro s hmem
    simp only [mkVarSym, List.mem_map, List.mem_range] at hmem
    rcases hmem with ⟨_, _, rfl⟩; trivial
  | some cSym =>
    have hcl := symVClosed_seedSymForIr m air w id cSym hs
    exact fun s hmem => symSClosed_symSWf s (List.all_eq_true.mp hcl s hmem) ver

-- ============================================================================
-- Conservative `vlk` Out-Of-Bounds Lemma
-- ============================================================================

private theorem computeVlkStep_oob (m : IrModule) (cur : Array (Array Nat))
    (hCur : ∀ id lane, lane ≥ irLanes m id → (cur.getD id #[]).getD lane 0 = 0) :
    ∀ id lane, lane ≥ irLanes m id → (computeVlkStep m cur |>.getD id #[]).getD lane 0 = 0 := by
  unfold computeVlkStep
  have hFold : ∀ (ids : List Nat) (acc : Array (Array Nat)),
      (∀ id lane, lane ≥ irLanes m id → (acc.getD id #[]).getD lane 0 = 0) →
      ∀ id lane, lane ≥ irLanes m id →
        ((ids.foldl (fun acc i =>
          match m.insts[i]? with
          | none => acc
          | some inst =>
            if inst.dead || inst.ty.scalar != .float32 then acc
            else
              let row : Array Nat := (List.range inst.ty.lanes).toArray.map fun lane =>
                match inst.payload with
                | .constFloat b =>
                  mkVlk (if f32BitsGe1e6 b then 2 else if f32BitsGe0 b then 1 else 0) (f32BitsLe1 b)
                    (f32BitsAbsGe1e3 b)
                | .constFloat4 x y z w =>
                  let b := [x, y, z, w].getD lane 0
                  mkVlk (if f32BitsGe1e6 b then 2 else if f32BitsGe0 b then 1 else 0) (f32BitsLe1 b)
                    (f32BitsAbsGe1e3 b)
                | .loadConstFloat idx none =>
                  if !m.hasRuntimeConstWrites then
                    match lookupDefFloat m.defFloats idx with
                    | some dv =>
                      match dv.getD lane .vUndef with
                      | .vF32 b =>
                        mkVlk (if f32BitsGe1e6 b then 2 else if f32BitsGe0 b then 1 else 0)
                          (f32BitsLe1 b) (f32BitsAbsGe1e3 b)
                      | _ => 0
                    | none => 0
                  else 0
                | .unaryOp .neg src => mkVlk 0 false (vlkAbsGe1e3 (vlkAt acc src lane))
                | .unaryOp .saturate _ | .unaryOp .frc _ => mkVlk 1 true
                | .unaryOp .abs src => mkVlk 1 false (vlkAbsGe1e3 (vlkAt acc src lane))
                | .unaryOp .exp2 _ | .unaryOp .exp _ => mkVlk 1 false
                | .unaryOp .sqrt src => mkVlk (if vlkLb (vlkAt acc src lane) ≥ 1 then 1 else 0) false
                | .unaryOp .rsq src | .unaryOp .rcp src =>
                  mkVlk (if vlkLb (vlkAt acc src lane) == 2 then 1 else 0) false
                | .binaryOp .slt _ _ | .binaryOp .sge _ _ => mkVlk 1 true
                | .binaryOp .dp2 l r =>
                  if l == r then
                    mkVlk (if vlkAbsGe1e3 (vlkAt acc l 0) || vlkAbsGe1e3 (vlkAt acc l 1) then 2 else 1)
                      false
                  else 0
                | .binaryOp .dp3 l r =>
                  if l == r then
                    mkVlk (if vlkAbsGe1e3 (vlkAt acc l 0) || vlkAbsGe1e3 (vlkAt acc l 1) ||
                              vlkAbsGe1e3 (vlkAt acc l 2)
                           then 2 else 1) false
                  else 0
                | .binaryOp .dp4 l r =>
                  if l == r then
                    mkVlk (if vlkAbsGe1e3 (vlkAt acc l 0) || vlkAbsGe1e3 (vlkAt acc l 1) ||
                              vlkAbsGe1e3 (vlkAt acc l 2) || vlkAbsGe1e3 (vlkAt acc l 3)
                           then 2 else 1) false
                  else 0
                | .binaryOp .mul l r =>
                  let ia := vlkAt acc l lane; let ib := vlkAt acc r lane
                  let lb := if l == r || (vlkLb ia ≥ 1 && vlkLb ib ≥ 1) then 1 else 0
                  let ub := vlkLb ia ≥ 1 && vlkUbLe1 ia && vlkLb ib ≥ 1 && vlkUbLe1 ib
                  mkVlk lb ub
                | .binaryOp .add l r =>
                  let la := vlkLb (vlkAt acc l lane); let lb := vlkLb (vlkAt acc r lane)
                  if (la == 2 && lb ≥ 1) || (la ≥ 1 && lb == 2) then mkVlk 2 false
                  else if la ≥ 1 && lb ≥ 1 then mkVlk 1 false
                  else 0
                | .binaryOp .sub l r =>
                  if isConstOneAt m l lane then
                    let ir := vlkAt acc r lane
                    mkVlk (if vlkUbLe1 ir then 1 else 0) (vlkLb ir ≥ 1)
                  else 0
                | .binaryOp .max l r =>
                  let ia := vlkAt acc l lane; let ib := vlkAt acc r lane
                  mkVlk (max (vlkLb ia) (vlkLb ib)) (vlkUbLe1 ia && vlkUbLe1 ib)
                | .binaryOp .min l r =>
                  let ia := vlkAt acc l lane; let ib := vlkAt acc r lane
                  mkVlk (min (vlkLb ia) (vlkLb ib)) (vlkUbLe1 ia || vlkUbLe1 ib)
                | .ternaryOp .mad a b c =>
                  let lc := vlkLb (vlkAt acc c lane)
                  let pos := a == b || (vlkLb (vlkAt acc a lane) ≥ 1 && vlkLb (vlkAt acc b lane) ≥ 1)
                  if lc == 2 then (if pos then mkVlk 2 false else 0)
                  else if lc ≥ 1 then (if pos then mkVlk 1 false else 0)
                  else 0
                | .ternaryOp .lrp t b c =>
                  let it := vlkAt acc t lane
                  if vlkLb it ≥ 1 && vlkUbLe1 it then
                    let j := vlkJoin (vlkAt acc b lane) (vlkAt acc c lane)
                    mkVlk (vlkLb j) (vlkUbLe1 j)
                  else 0
                | .ternaryOp .select _ t f | .ternaryOp .cmp _ t f | .ternaryOp .cnd _ t f =>
                  vlkJoin (vlkAt acc t lane) (vlkAt acc f lane)
                | .swizzle src l0 l1 l2 l3 _ =>
                  let sl := [l0, l1, l2, l3].getD lane 0
                  if irLanes m src == 1 then vlkAt acc src 0 else vlkAt acc src sl
                | .extractLane src sl => vlkAt acc src sl
                | .constructVec e0 e1 e2 e3 _ => vlkAt acc ([e0, e1, e2, e3].getD lane 0) 0
                | .writeMaskMerge b v mask =>
                  if (mask &&& (1 <<< lane)) != 0 then vlkAt acc v lane else vlkAt acc b lane
                | .phi inc =>
                  match inc with
                  | [] => 0
                  | e0 :: es => es.foldl (fun a e => vlkJoin a (vlkAt acc e.2 lane)) (vlkAt acc e0.2 lane)
                | _ => 0
              acc.setIfInBounds i row) acc).getD id #[]).getD lane 0 = 0 := by
    intro ids
    induction ids with
    | nil => intro acc hAcc; exact hAcc
    | cons i rest ih =>
      intro acc hAcc
      simp only [List.foldl_cons]
      apply ih
      intro id lane hge
      cases hi : m.insts[i]? with
      | none => exact hAcc id lane hge
      | some inst =>
        dsimp only
        cases (inst.dead || inst.ty.scalar != .float32) with
        | true => exact hAcc id lane hge
        | false =>
          by_cases heq : id = i
          · subst heq
            have hLn : irLanes m id = inst.ty.lanes := by simp [irLanes, hi]
            have hSetOob : ∀ (r : Array Nat), r.size = inst.ty.lanes →
                ((acc.setIfInBounds id r).getD id #[]).getD lane 0 = 0 := by
              intro r hr
              by_cases hlt : id < acc.size
              · have hSet : (acc.setIfInBounds id r).getD id #[] = r := by
                  simp [Array.getD, Array.setIfInBounds, hlt]
                rw [hSet]; simp [Array.getD]; intro hlt'; omega
              · simp [Array.getD, Array.setIfInBounds, hlt]
            exact hSetOob _ (by simp)
          · have hKeep : ∀ (r : Array Nat), (acc.setIfInBounds i r).getD id #[] = acc.getD id #[] := fun r => by
              simp only [Array.getD, Array.setIfInBounds]
              by_cases hi : i < acc.size
              · simp only [hi, ↓reduceDIte, Array.size_set]
                by_cases hid : id < acc.size
                · simp only [hid, ↓reduceDIte]
                  exact Array.getElem_set_ne hi hid (Ne.symm heq)
                · simp only [hid, ↓reduceDIte]
              · simp only [hi, ↓reduceDIte]
            change ((acc.setIfInBounds i _).getD id #[]).getD lane 0 = 0
            rw [hKeep]; exact hAcc id lane hge
  exact hFold (List.range m.insts.size) cur hCur

theorem computeVlk_oob (m : IrModule) (id lane : Nat) (hge : lane ≥ irLanes m id) :
    computeVlk m id lane = 0 := by
  have hAux : ∀ k cur, (∀ i l, l ≥ irLanes m i → (cur.getD i #[]).getD l 0 = 0) →
      ∀ i l, l ≥ irLanes m i → (computeVlkAux m k cur |>.getD i #[]).getD l 0 = 0 := by
    intro k; induction k with
    | zero => intro cur hc; exact hc
    | succ k' ih => intro cur hc; exact ih _ (computeVlkStep_oob m cur hc)
  have hInit : ∀ i l, l ≥ irLanes m i → ((Array.replicate m.insts.size (#[] : Array Nat)).getD i #[]).getD l 0 = 0 := by
    intro i l _
    cases h : (Array.replicate m.insts.size (#[] : Array Nat))[i]? with
    | none => simp [Array.getD]
    | some a =>
      have ha : a = #[] := Array.eq_of_mem_replicate (Array.mem_of_getElem? h)
      subst ha; simp [Array.getD]
  unfold computeVlk computeVlkTable vlkAt
  rw [hAux 4 _ hInit id lane hge]
  rfl

-- ============================================================================
-- Monotone `discarded` Shift Theorems (`F-SHADER-3.1`)
-- ============================================================================

theorem evalIrInstNonPhi_discarded_shift (O : ExtOracle) (mm : MathMode) (cfg : IrModuleCfg)
    (tyOf : Nat → Option ValueType) (env : RuntimeEnv)
    (st : IrExecState) (d0 : Bool) (inst : IrInst) :
    evalIrInstNonPhi O mm cfg tyOf env (shiftIrDisc d0 st) inst =
      shiftIrDisc d0 (evalIrInstNonPhi O mm cfg tyOf env st inst) := by
  cases st with
  | mk vals sc outs d =>
    unfold evalIrInstNonPhi shiftIrDisc
    dsimp only
    split
    · split
      · rfl
      · split <;> rfl
    · cases d0 <;> cases d <;> rfl
    · split <;> cases d0 <;> cases d <;> rfl
    · rfl
    · split <;> rfl

theorem evalIrInst_discarded_shift (O : ExtOracle) (mm : MathMode) (m : IrModule)
    (env : RuntimeEnv) (prevBb : Nat) (st : IrExecState) (d0 : Bool) (instIdx : Nat) :
    evalIrInst O mm m env prevBb (shiftIrDisc d0 st) instIdx =
      shiftIrDisc d0 (evalIrInst O mm m env prevBb st instIdx) := by
  unfold evalIrInst
  cases m.insts[instIdx]? with
  | none => rfl
  | some inst =>
    cases hd : inst.dead with
    | true => simp [hd]
    | false =>
      simp only [hd, Bool.false_eq_true, ↓reduceIte]
      have hEq := evalIrInstNonPhi_discarded_shift O mm m.toCfg
        (fun j => m.insts[j]?.map (·.ty)) env st d0 inst
      generalize evalIrInstNonPhi O mm m.toCfg
        (fun j => m.insts[j]?.map (·.ty)) env (shiftIrDisc d0 st) inst = lhs at hEq ⊢
      generalize evalIrInstNonPhi O mm m.toCfg
        (fun j => m.insts[j]?.map (·.ty)) env st inst = rhs at hEq ⊢
      cases inst.payload with
      | phi inc =>
        dsimp only [shiftIrDisc]
        cases inc.find? (fun e => e.1 == prevBb) <;> rfl
      | _ => exact hEq

theorem evalIrBlock_discarded_shift (O : ExtOracle) (mm : MathMode) (m : IrModule)
    (env : RuntimeEnv) (prevBb : Nat) (st : IrExecState) (d0 : Bool) (insts : List Nat) :
    evalIrBlock O mm m env prevBb { st with discarded := d0 || st.discarded } insts =
      let r := evalIrBlock O mm m env prevBb st insts
      { r with discarded := d0 || r.discarded } := by
  change evalIrBlock O mm m env prevBb (shiftIrDisc d0 st) insts =
    shiftIrDisc d0 (evalIrBlock O mm m env prevBb st insts)
  induction insts generalizing st with
  | nil => rfl
  | cons idx rest ih =>
    unfold evalIrBlock; simp only [List.foldl_cons]
    rw [evalIrInst_discarded_shift O mm m env prevBb st d0 idx]
    exact ih (evalIrInst O mm m env prevBb st idx)

theorem evalAirInst_discarded_shift (O : ExtOracle) (mm : MathMode) (isVs : Bool)
    (env : RuntimeEnv) (prevEmitBb : Nat) (st : AirExecState) (d0 : Bool) (inst : AirInst) :
    evalAirInst O mm isVs env prevEmitBb (shiftAirDisc d0 st) inst =
      shiftAirResDisc d0 (evalAirInst O mm isVs env prevEmitBb st inst) := by
  cases st with
  | mk vals sc d =>
    cases inst with
    | mk res op =>
      unfold evalAirInst shiftAirDisc
      dsimp only
      cases op with
      | binop _ _ _ _ | extractElt _ _ | insertElt _ _ _ | shuffleVec _ _ _
      | alloca _ _ | extractVal _ _ | insertVal _ _ _ | cmp2 _ _ _ =>
        dsimp only; cases res <;> rfl
      | ret _ | br _ | condBr _ _ _ => rfl
      | cast src _ _ _ => dsimp only; cases vals src <;> cases res <;> rfl
      | phi inc =>
        dsimp only; cases inc.find? (fun e => e.2 == prevEmitBb) <;> cases res <;> rfl
      | load ptr isSc _ =>
        dsimp only; cases (vals ptr).asPtr with
        | none => cases res <;> rfl
        | some p =>
          cases p with
          | constBuf _ isB | constBank _ _ isB =>
            dsimp only; cases (isB || isSc) <;> cases res <;> rfl
          | _ => dsimp only; cases res <;> rfl
      | vselect tv _ cv =>
        dsimp only
        cases ((vals cv).asVec.length == 1) with
        | false => cases res <;> rfl
        | true =>
          cases (vals cv).asVec.getD 0 .vUndef with
          | vBool b => cases b <;> cases res <;> rfl
          | _ => cases vals tv <;> cases res <;> rfl
      | call fn _ prod =>
        dsimp only
        cases (fn == "air.discard_fragment") with
        | true => dsimp only [shiftAirResDisc, shiftAirDisc]; cases d0 <;> cases d <;> rfl
        | false =>
          cases evalAirCall O fn _ with
          | none => dsimp only [shiftAirResDisc, shiftAirDisc]; cases d0 <;> cases d <;> rfl
          | some _ => cases prod <;> cases res <;> rfl
      | gep base idx _ _ =>
        dsimp only
        cases (vals idx).asVec.getD 0 .vUndef <;> cases (vals base).asPtr with
        | none => cases res <;> rfl
        | some p => cases p <;> cases res <;> rfl
      | store ptr _ =>
        dsimp only; cases (vals ptr).asPtr with
        | none => rfl
        | some p => cases p <;> rfl

theorem evalAirBlock_discarded_shift (O : ExtOracle) (mm : MathMode) (isVs : Bool)
    (env : RuntimeEnv) (prevEmitBb : Nat) (st : AirExecState) (d0 : Bool) (insts : List AirInst) :
    evalAirBlock O mm isVs env prevEmitBb { st with discarded := d0 || st.discarded } insts =
      match evalAirBlock O mm isVs env prevEmitBb st insts with
      | .cont r => .cont { r with discarded := d0 || r.discarded }
      | .jumped r tgt => .jumped { r with discarded := d0 || r.discarded } tgt
      | .returned r agg => .returned { r with discarded := d0 || r.discarded } agg := by
  change evalAirBlock O mm isVs env prevEmitBb (shiftAirDisc d0 st) insts =
    shiftAirResDisc d0 (evalAirBlock O mm isVs env prevEmitBb st insts)
  induction insts generalizing st with
  | nil => rfl
  | cons inst rest ih =>
    unfold evalAirBlock
    rw [evalAirInst_discarded_shift O mm isVs env prevEmitBb st d0 inst]
    cases evalAirInst O mm isVs env prevEmitBb st inst with
    | cont st' => exact ih st'
    | jumped _ _ => rfl
    | returned _ _ => rfl

-- ============================================================================
-- `Phi` Splitting & Evaluation Lemmas
-- ============================================================================

theorem splitIrPhis_append (m : IrModule) (insts : List Nat) :
    ∀ (ps body : List Nat), splitIrPhis m insts = (ps, body) →
      ∀ (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv) (prevBb : Nat) (st : IrExecState),
        evalIrBlock O mm m env prevBb st insts =
          evalIrBlock O mm m env prevBb (evalIrBlock O mm m env prevBb st ps) body := by
  induction insts with
  | nil => intro _ _ h; cases h; intro _ _ _ _ _; rfl
  | cons x xs ih =>
    intro ps body h O mm env prevBb st
    unfold splitIrPhis at h
    cases hx : m.insts[x]? with
    | none =>
      simp only [hx] at h
      have hskip : evalIrInst O mm m env prevBb st x = st := by simp [evalIrInst, hx]
      simp only [evalIrBlock, List.foldl_cons, hskip]; exact ih ps body h O mm env prevBb st
    | some inst =>
      simp only [hx] at h
      cases hd : inst.dead with
      | true =>
        simp only [hd, ↓reduceIte] at h
        have hskip : evalIrInst O mm m env prevBb st x = st := by simp [evalIrInst, hx, hd]
        simp only [evalIrBlock, List.foldl_cons, hskip]; exact ih ps body h O mm env prevBb st
      | false =>
        simp only [hd, Bool.false_eq_true, ↓reduceIte] at h
        cases hp : inst.payload with
        | phi _ =>
          simp only [hp] at h
          cases hs : splitIrPhis m xs with
          | mk ps' body' =>
            simp only [hs, Prod.mk.injEq] at h; rcases h with ⟨rfl, rfl⟩
            simp only [evalIrBlock, List.foldl_cons]
            exact ih ps' body' hs O mm env prevBb (evalIrInst O mm m env prevBb st x)
        | _ => simp only [hp] at h; injection h with hps hbd; subst hps; subst hbd; rfl

theorem splitIrPhis_all_phi (m : IrModule) :
    ∀ (xs ps body : List Nat), splitIrPhis m xs = (ps, body) →
      ∀ idx ∈ ps, match m.insts[idx]? with
        | some inst => inst.dead = true ∨ ∃ inc, inst.payload = .phi inc
        | none => True
  | [], _, _, h, _, hm => by cases h; cases hm
  | x :: xs, ps, body, h, idx, hm => by
    unfold splitIrPhis at h
    cases hx : m.insts[x]? with
    | none => simp only [hx] at h; exact splitIrPhis_all_phi m xs ps body h idx hm
    | some inst =>
      simp only [hx] at h
      cases hd : inst.dead with
      | true => simp only [hd, ↓reduceIte] at h; exact splitIrPhis_all_phi m xs ps body h idx hm
      | false =>
        simp only [hd, Bool.false_eq_true, ↓reduceIte] at h
        cases hp : inst.payload with
        | phi inc =>
          simp only [hp] at h
          cases hs : splitIrPhis m xs with
          | mk p' b' =>
            simp only [hs, Prod.mk.injEq] at h; rcases h with ⟨rfl, rfl⟩
            rcases List.mem_cons.mp hm with rfl | hm'
            · simp [hx, hp]
            · exact splitIrPhis_all_phi m xs p' b' hs idx hm'
        | _ => simp only [hp] at h; injection h with hps _; subst hps; cases hm

theorem splitIrPhis_phi_mem (m : IrModule) :
    ∀ (xs ps body : List Nat), splitIrPhis m xs = (ps, body) → ∀ idx ∈ ps, idx ∈ xs
  | [], _, _, h, _, hm => by cases h; cases hm
  | x :: xs, ps, body, h, idx, hm => by
    unfold splitIrPhis at h
    cases hx : m.insts[x]? with
    | none =>
      simp only [hx] at h
      exact List.mem_cons_of_mem _ (splitIrPhis_phi_mem m xs ps body h idx hm)
    | some inst =>
      simp only [hx] at h
      cases hd : inst.dead with
      | true =>
        simp only [hd, ↓reduceIte] at h
        exact List.mem_cons_of_mem _ (splitIrPhis_phi_mem m xs ps body h idx hm)
      | false =>
        simp only [hd, Bool.false_eq_true, ↓reduceIte] at h
        cases hp : inst.payload with
        | phi _ =>
          simp only [hp] at h
          cases hs : splitIrPhis m xs with
          | mk p' b' =>
            simp only [hs, Prod.mk.injEq] at h; rcases h with ⟨rfl, rfl⟩
            rcases List.mem_cons.mp hm with rfl | hm'
            · exact List.mem_cons_self ..
            · exact List.mem_cons_of_mem _ (splitIrPhis_phi_mem m xs p' b' hs idx hm')
        | _ => simp only [hp] at h; injection h with hps _; subst hps; cases hm

theorem splitIrPhis_body_mem (m : IrModule) :
    ∀ (xs ps body : List Nat), splitIrPhis m xs = (ps, body) → ∀ idx ∈ body, idx ∈ xs
  | [], _, _, h, _, hm => by cases h; cases hm
  | x :: xs, ps, body, h, idx, hm => by
    unfold splitIrPhis at h
    cases hx : m.insts[x]? with
    | none =>
      simp only [hx] at h
      exact List.mem_cons_of_mem _ (splitIrPhis_body_mem m xs ps body h idx hm)
    | some inst =>
      simp only [hx] at h
      cases hd : inst.dead with
      | true =>
        simp only [hd, ↓reduceIte] at h
        exact List.mem_cons_of_mem _ (splitIrPhis_body_mem m xs ps body h idx hm)
      | false =>
        simp only [hd, Bool.false_eq_true, ↓reduceIte] at h
        cases hp : inst.payload with
        | phi _ =>
          simp only [hp] at h
          cases hs : splitIrPhis m xs with
          | mk p' b' =>
            simp only [hs, Prod.mk.injEq] at h; rcases h with ⟨rfl, rfl⟩
            exact List.mem_cons_of_mem _ (splitIrPhis_body_mem m xs p' b' hs idx hm)
        | _ =>
          simp only [hp] at h; injection h with _ hbd; subst hbd; exact hm

theorem splitAirPhis_append (insts : List AirInst) :
    ∀ (ps body : List AirInst), splitAirPhis insts = (ps, body) →
      ∀ (O : ExtOracle) (mm : MathMode) (isVs : Bool) (env : RuntimeEnv)
        (prevBb : Nat) (st : AirExecState),
        evalAirBlock O mm isVs env prevBb st insts =
          match evalAirBlock O mm isVs env prevBb st ps with
          | .cont st' => evalAirBlock O mm isVs env prevBb st' body
          | other => other := by
  induction insts with
  | nil => intro _ _ h; cases h; intro _ _ _ _ _ _; rfl
  | cons x xs ih =>
    intro ps body h O mm isVs env prevBb st
    unfold splitAirPhis at h
    cases hop : x.op with
    | phi incoming =>
      simp only [hop] at h
      cases hs : splitAirPhis xs with
      | mk ps' body' =>
        simp only [hs, Prod.mk.injEq] at h; rcases h with ⟨rfl, rfl⟩
        rw [evalAirBlock, evalAirBlock]
        simp only [evalAirInst, hop]
        cases incoming.find? (fun e => e.2 == prevBb) with
        | none => exact ih ps' body' hs O mm isVs env prevBb st
        | some pair =>
          dsimp only
          cases x.result with
          | none => exact ih ps' body' hs O mm isVs env prevBb st
          | some rid => exact ih ps' body' hs O mm isVs env prevBb { st with vals := setAirVal st.vals rid (st.vals pair.1) }
    | _ => simp only [hop] at h; injection h with hps hbd; subst hps; subst hbd; rfl

theorem splitAirPhis_all_phi :
    ∀ (xs ps body : List AirInst), splitAirPhis xs = (ps, body) →
      ∀ p ∈ ps, isAirPhi p = true
  | [], _, _, h, _, hm => by cases h; cases hm
  | x :: xs, ps, body, h, p, hm => by
    unfold splitAirPhis at h
    cases hop : x.op with
    | phi _ =>
      simp only [hop] at h
      cases hs : splitAirPhis xs with
      | mk p' b' =>
        simp only [hs, Prod.mk.injEq] at h; rcases h with ⟨rfl, rfl⟩
        rcases List.mem_cons.mp hm with rfl | hm'
        · simp [isAirPhi, hop]
        · exact splitAirPhis_all_phi xs p' b' hs p hm'
    | _ => simp only [hop] at h; injection h with hps _; subst hps; cases hm

theorem splitAirPhis_phi_mem :
    ∀ (xs ps body : List AirInst), splitAirPhis xs = (ps, body) → ∀ p ∈ ps, p ∈ xs
  | [], _, _, h, _, hm => by cases h; cases hm
  | x :: xs, ps, body, h, p, hm => by
    unfold splitAirPhis at h
    cases hop : x.op with
    | phi _ =>
      simp only [hop] at h
      cases hs : splitAirPhis xs with
      | mk p' b' =>
        simp only [hs, Prod.mk.injEq] at h; rcases h with ⟨rfl, rfl⟩
        rcases List.mem_cons.mp hm with rfl | hm'
        · exact List.mem_cons_self ..
        · exact List.mem_cons_of_mem _ (splitAirPhis_phi_mem xs p' b' hs p hm')
    | _ => simp only [hop] at h; injection h with hps _; subst hps; cases hm

theorem splitAirPhis_body_mem :
    ∀ (xs ps body : List AirInst), splitAirPhis xs = (ps, body) → ∀ p ∈ body, p ∈ xs
  | [], _, _, h, _, hm => by cases h; cases hm
  | x :: xs, ps, body, h, p, hm => by
    unfold splitAirPhis at h
    cases hop : x.op with
    | phi _ =>
      simp only [hop] at h
      cases hs : splitAirPhis xs with
      | mk p' b' =>
        simp only [hs, Prod.mk.injEq] at h; rcases h with ⟨rfl, rfl⟩
        exact List.mem_cons_of_mem _ (splitAirPhis_body_mem xs p' b' hs p hm)
    | _ => simp only [hop] at h; injection h with _ hbd; subst hbd; exact hm

theorem evalIrBlock_phi_preserves_non_phi (O : ExtOracle) (mm : MathMode) (m : IrModule)
    (env : RuntimeEnv) (prevBb : Nat) (st : IrExecState) (phis : List Nat)
    (hAllPhi : ∀ idx ∈ phis, match m.insts[idx]? with
      | some inst => inst.dead = true ∨ ∃ inc, inst.payload = .phi inc
      | none => True) :
    let st' := evalIrBlock O mm m env prevBb st phis
    st'.scratches = st.scratches ∧ st'.outputs = st.outputs ∧ st'.discarded = st.discarded ∧
    (∀ id, (∀ idx ∈ phis, match m.insts[idx]? with | some i => i.dead = true ∨ i.result ≠ id | none => True) →
      st'.vals id = st.vals id) := by
  induction phis generalizing st with
  | nil => exact ⟨rfl, rfl, rfl, fun _ _ => rfl⟩
  | cons idx rest ih =>
    have hHead := hAllPhi idx (List.mem_cons_self ..)
    have hRest : ∀ x ∈ rest, _ := fun x hx => hAllPhi x (List.mem_cons_of_mem _ hx)
    have hStep : let s1 := evalIrInst O mm m env prevBb st idx
        s1.scratches = st.scratches ∧ s1.outputs = st.outputs ∧ s1.discarded = st.discarded ∧
        (∀ id, (match m.insts[idx]? with | some i => i.dead = true ∨ i.result ≠ id | none => True) →
          s1.vals id = st.vals id) := by
      unfold evalIrInst
      cases hx : m.insts[idx]? with
      | none => exact ⟨rfl, rfl, rfl, fun _ _ => rfl⟩
      | some inst =>
        simp only [hx] at hHead
        rcases hHead with hDead | ⟨inc, hp⟩
        · simp [hDead]
        · simp only [hp]
          cases hd : inst.dead with
          | true => exact ⟨rfl, rfl, rfl, fun _ _ => rfl⟩
          | false =>
            simp only [Bool.false_eq_true, ↓reduceIte]
            cases inc.find? (fun e => e.1 == prevBb) with
            | none => exact ⟨rfl, rfl, rfl, fun _ _ => rfl⟩
            | some _ =>
              refine ⟨rfl, rfl, rfl, fun id hne => ?_⟩
              rcases hne with hd' | hne'
              · cases hd'
              · simp [setVal, beq_false_of_ne (Ne.symm hne')]
    rcases ih (evalIrInst O mm m env prevBb st idx) hRest with ⟨hSc, hOut, hD, hV⟩
    refine ⟨hSc.trans hStep.1, hOut.trans hStep.2.1, hD.trans hStep.2.2.1, fun id hne => ?_⟩
    unfold evalIrBlock; simp only [List.foldl_cons]
    exact (hV id (fun x hx => hne x (List.mem_cons_of_mem _ hx))).trans
      (hStep.2.2.2 id (hne idx (List.mem_cons_self ..)))

theorem evalIrBlock_phi_value (O : ExtOracle) (mm : MathMode) (m : IrModule)
    (env : RuntimeEnv) (prevBb : Nat) (st : IrExecState) (phis : List Nat) :
    (∀ idx ∈ phis, match m.insts[idx]? with
      | some inst => inst.dead = true ∨ ∃ inc, inst.payload = .phi inc
      | none => True) →
    checkPhisDisjointIr m phis = true →
    ∀ idx ∈ phis, ∀ inst inc, m.insts[idx]? = some inst → inst.dead = false →
      inst.payload = .phi inc →
      ∀ valId, (inc.find? (fun e => e.1 == prevBb)).map Prod.snd = some valId →
        (evalIrBlock O mm m env prevBb st phis).vals inst.result = st.vals valId := by
  induction phis generalizing st with
  | nil => intro _ _ _ hmem; cases hmem
  | cons x xs ih =>
    intro hAllPhi hDisj idx hmem inst inc hGet hDead hPay valId hFind
    unfold checkPhisDisjointIr at hDisj
    simp only [Bool.and_eq_true, decide_eq_true_eq, List.all_eq_true] at hDisj
    have hNodup := hDisj.1; have hNoRead := hDisj.2
    have hRestDisj : checkPhisDisjointIr m xs = true := by
      unfold checkPhisDisjointIr
      simp only [Bool.and_eq_true, decide_eq_true_eq, List.all_eq_true]
      refine ⟨?_, ?_⟩
      · rw [List.filterMap_cons] at hNodup
        cases hx : m.insts[x]? with
        | none => simp only [hx] at hNodup; exact hNodup
        | some ix =>
          simp only [hx] at hNodup
          cases hdx : ix.dead with
          | true => simp only [hdx, ↓reduceIte] at hNodup; exact hNodup
          | false =>
            simp only [hdx, Bool.false_eq_true, ↓reduceIte] at hNodup
            exact (List.nodup_cons.mp hNodup).2
      · intro y hy; have h := hNoRead y (List.mem_cons_of_mem _ hy)
        cases hyi : m.insts[y]? with
        | none => rfl
        | some iy =>
          simp only [hyi] at h ⊢
          cases hdy : iy.dead with
          | true => rfl
          | false =>
            simp only [hdy, Bool.false_eq_true, ↓reduceIte] at h ⊢
            cases hp : iy.payload with
            | phi _ =>
              simp only [hp, List.all_eq_true] at h ⊢
              intro e he; have he' := h e he
              rcases Bool.or_eq_true _ _ |>.mp he' with hSelf | hNotDef
              · simp [hSelf]
              · simp only [Bool.not_eq_true'] at hNotDef
                apply Bool.or_eq_true _ _ |>.mpr; right
                simp only [Bool.not_eq_true']
                rw [Bool.eq_false_iff]; intro hc
                have hm' := List.contains_iff_mem.mp hc
                have hmFull : e.2 ∈ (x :: xs).filterMap fun idx =>
                    match m.insts[idx]? with
                    | some inst => if inst.dead then none else some inst.result
                    | none => none := by
                  simp only [List.filterMap_cons]
                  cases hx : m.insts[x]? with
                  | none => exact hm'
                  | some ix =>
                    cases hdx : ix.dead with
                    | true => simp only [hdx, ↓reduceIte]; exact hm'
                    | false => simp only [hdx, Bool.false_eq_true, ↓reduceIte]; exact List.mem_cons_of_mem _ hm'
                have hC : ((x :: xs).filterMap fun idx =>
                    match m.insts[idx]? with
                    | some inst => if inst.dead then none else some inst.result
                    | none => none).contains e.2 = true := List.contains_iff_mem.mpr hmFull
                exact Bool.noConfusion (hC.symm.trans hNotDef)
            | _ => rfl
    have hRestPhi : ∀ y ∈ xs, match m.insts[y]? with
        | some i => i.dead = true ∨ ∃ inc', i.payload = .phi inc'
        | none => True := fun y hy => hAllPhi y (List.mem_cons_of_mem _ hy)
    simp only [evalIrBlock, List.foldl_cons]
    rcases List.mem_cons.mp hmem with rfl | hInXs
    · have hStep : (evalIrInst O mm m env prevBb st idx).vals inst.result = st.vals valId := by
        simp only [evalIrInst, hGet, hDead, Bool.false_eq_true, ↓reduceIte, hPay]
        cases hf : inc.find? (fun e => e.1 == prevBb) with
        | none => simp [hf] at hFind
        | some _ => simp only [hf, Option.map_some, Option.some.injEq] at hFind; subst hFind; simp [setVal]
      have hNotOvw : ∀ y ∈ xs, match m.insts[y]? with
          | some i => i.dead = true ∨ i.result ≠ inst.result | none => True := by
        intro y hy
        cases hyi : m.insts[y]? with
        | none => trivial
        | some iy =>
          cases hyd : iy.dead with
          | true => exact Or.inl hyd
          | false =>
            right
            simp only [List.filterMap_cons, hGet, hDead, Bool.false_eq_true, ↓reduceIte, List.nodup_cons] at hNodup
            intro heq; exact hNodup.1 (List.mem_filterMap.mpr ⟨y, hy, by simp [hyi, hyd, heq]⟩)
      exact ((evalIrBlock_phi_preserves_non_phi O mm m env prevBb
        (evalIrInst O mm m env prevBb st idx) xs hRestPhi).2.2.2 inst.result hNotOvw).trans hStep
    · have hValPres : (evalIrInst O mm m env prevBb st x).vals valId = st.vals valId := by
        have hnr := hNoRead idx hmem
        simp only [hGet, hDead, Bool.false_eq_true, ↓reduceIte, hPay, List.all_eq_true] at hnr
        rcases Option.map_eq_some_iff.mp hFind with ⟨pair, hfp, hsnd⟩
        have hNotDefOrSelf := hnr pair (List.mem_of_find?_eq_some hfp)
        simp only [hsnd] at hNotDefOrSelf
        unfold evalIrInst
        cases hx : m.insts[x]? with
        | none => rfl
        | some ix =>
          cases hxd : ix.dead with
          | true => simp [hxd]
          | false =>
            have hne : ix.result ≠ valId := by
              rcases Bool.or_eq_true _ _ |>.mp hNotDefOrSelf with hSelf | hNotDef
              · have hEqV : valId = inst.result := beq_iff_eq.mp hSelf
                subst hEqV
                simp only [List.filterMap_cons, hx, hxd, Bool.false_eq_true, ↓reduceIte,
                  List.nodup_cons] at hNodup
                intro heq
                exact hNodup.1 (heq ▸ List.mem_filterMap.mpr ⟨idx, hInXs, by simp [hGet, hDead]⟩)
              · simp only [Bool.not_eq_true'] at hNotDef
                intro heq
                have hMem : valId ∈ (x :: xs).filterMap fun idx =>
                    match m.insts[idx]? with
                    | some inst => if inst.dead then none else some inst.result
                    | none => none := by
                  simp only [List.filterMap_cons, hx, hxd, Bool.false_eq_true, ↓reduceIte, heq]
                  exact List.mem_cons_self ..
                have hC : ((x :: xs).filterMap fun idx =>
                    match m.insts[idx]? with
                    | some inst => if inst.dead then none else some inst.result
                    | none => none).contains valId = true := List.contains_iff_mem.mpr hMem
                exact Bool.noConfusion (hC.symm.trans hNotDef)
            have hHead := hAllPhi x (List.mem_cons_self ..); simp only [hx] at hHead
            rcases hHead with hd' | ⟨incX, hpX⟩
            · rw [hxd] at hd'; cases hd'
            · simp only [hxd, Bool.false_eq_true, ↓reduceIte, hpX]
              cases incX.find? (fun e => e.1 == prevBb) <;> simp [setVal, beq_false_of_ne (Ne.symm hne)]
      rw [← hValPres]
      exact ih (evalIrInst O mm m env prevBb st x) hRestPhi hRestDisj idx hInXs inst inc hGet hDead hPay valId hFind

theorem evalAirBlock_phi_cont (O : ExtOracle) (mm : MathMode) (isVs : Bool)
    (env : RuntimeEnv) (prevBb : Nat) (phis : List AirInst) (st : AirExecState) :
    (∀ p ∈ phis, isAirPhi p = true) →
    ∃ st', evalAirBlock O mm isVs env prevBb st phis = .cont st' ∧
      st'.scratches = st.scratches ∧ st'.discarded = st.discarded ∧
      (∀ id, (∀ p ∈ phis, p.result ≠ some id) → st'.vals id = st.vals id) := by
  induction phis generalizing st with
  | nil => intro _; exact ⟨st, rfl, rfl, rfl, fun _ _ => rfl⟩
  | cons p ps ih =>
    intro hAll
    have hp := hAll p (List.mem_cons_self ..); unfold isAirPhi at hp
    cases hop : p.op with
    | phi inc =>
      have hStep : ∃ st1, evalAirInst O mm isVs env prevBb st p = .cont st1 ∧
          st1.scratches = st.scratches ∧ st1.discarded = st.discarded ∧
          (∀ id, p.result ≠ some id → st1.vals id = st.vals id) := by
        simp only [evalAirInst, hop]
        cases inc.find? (fun e => e.2 == prevBb) with
        | none => exact ⟨st, rfl, rfl, rfl, fun _ _ => rfl⟩
        | some _ =>
          cases hr : p.result with
          | none => exact ⟨st, rfl, rfl, rfl, fun _ _ => rfl⟩
          | some rid =>
            exact ⟨_, rfl, rfl, rfl, fun id hne => by
              have hrid : rid ≠ id := fun h => hne (by simp [h])
              simp [setAirVal, beq_false_of_ne (Ne.symm hrid)]⟩
      rcases hStep with ⟨st1, hE1, hSc1, hD1, hV1⟩
      rcases ih st1 (fun x hx => hAll x (List.mem_cons_of_mem _ hx)) with
        ⟨st2, hE2, hSc2, hD2, hV2⟩
      refine ⟨st2, ?_, hSc2.trans hSc1, hD2.trans hD1, fun id hne => ?_⟩
      · unfold evalAirBlock; rw [hE1]; exact hE2
      · rw [hV2 id (fun x hx => hne x (List.mem_cons_of_mem _ hx))]
        exact hV1 id (hne p (List.mem_cons_self ..))
    | _ => simp [hop] at hp

theorem evalAirBlock_phi_value (O : ExtOracle) (mm : MathMode) (isVs : Bool)
    (env : RuntimeEnv) (prevBb : Nat) (phis : List AirInst) (st : AirExecState) :
    (∀ p ∈ phis, isAirPhi p = true) →
    checkPhisDisjointAir phis = true →
    ∀ p ∈ phis, ∀ rid inc airV,
      p.result = some rid → p.op = .phi inc →
      (inc.find? (fun e => e.2 == prevBb)).map Prod.fst = some airV →
      ∃ st', evalAirBlock O mm isVs env prevBb st phis = .cont st' ∧
        st'.vals rid = st.vals airV := by
  induction phis generalizing st with
  | nil => intro _ _ _ hmem; cases hmem
  | cons x xs ih =>
    intro hAll hDisj p hmem rid inc airV hRes hOp hFind
    unfold checkPhisDisjointAir at hDisj
    simp only [Bool.and_eq_true, decide_eq_true_eq, List.all_eq_true] at hDisj
    have hNodup := hDisj.1; have hNoRead := hDisj.2
    have hRestDisj : checkPhisDisjointAir xs = true := by
      unfold checkPhisDisjointAir
      simp only [Bool.and_eq_true, decide_eq_true_eq, List.all_eq_true]
      refine ⟨?_, ?_⟩
      · rw [List.filterMap_cons] at hNodup
        cases hr : x.result with
        | none => simp only [hr] at hNodup; exact hNodup
        | some _ => simp only [hr] at hNodup; exact (List.nodup_cons.mp hNodup).2
      · intro y hy; have h := hNoRead y (List.mem_cons_of_mem _ hy)
        cases hop : y.op with
        | phi _ =>
          simp only [hop, List.all_eq_true] at h ⊢
          intro e he; have he' := h e he
          rcases Bool.or_eq_true _ _ |>.mp he' with hSelf | hNotDef
          · simp [hSelf]
          · simp only [Bool.not_eq_true'] at hNotDef
            apply Bool.or_eq_true _ _ |>.mpr; right
            simp only [Bool.not_eq_true']
            rw [Bool.eq_false_iff]; intro hc
            have hm' := List.contains_iff_mem.mp hc
            have hmFull : e.1 ∈ (x :: xs).filterMap (·.result) := by
              simp only [List.filterMap_cons]
              cases x.result with
              | none => exact hm'
              | some _ => exact List.mem_cons_of_mem _ hm'
            rw [List.contains_iff_mem.mpr hmFull] at hNotDef; cases hNotDef
        | _ => rfl
    have hxPhi := hAll x (List.mem_cons_self ..); unfold isAirPhi at hxPhi
    cases hxop : x.op with
    | phi incX =>
      have hRestAll : ∀ y ∈ xs, isAirPhi y = true := fun y hy => hAll y (List.mem_cons_of_mem _ hy)
      rcases List.mem_cons.mp hmem with rfl | hInXs
      · rw [hxop] at hOp; injection hOp with hIncEq; subst hIncEq
        have hStepEq : ∃ st1, evalAirInst O mm isVs env prevBb st p = .cont st1 ∧ st1.vals rid = st.vals airV := by
          simp only [evalAirInst, hxop, hRes]
          cases hf : incX.find? (fun e => e.2 == prevBb) with
          | none => simp [hf] at hFind
          | some _ => simp only [hf, Option.map_some, Option.some.injEq] at hFind; subst hFind; exact ⟨_, rfl, by simp [setAirVal]⟩
        rcases hStepEq with ⟨st1, hE1, hV1⟩
        rcases evalAirBlock_phi_cont O mm isVs env prevBb xs st1 hRestAll with ⟨st2, hE2, _, _, hV2⟩
        have hNotIn : ∀ y ∈ xs, y.result ≠ some rid := by
          simp only [List.filterMap_cons, hRes, List.nodup_cons] at hNodup
          intro y hy heq; exact hNodup.1 (List.mem_filterMap.mpr ⟨y, hy, by simp [heq]⟩)
        refine ⟨st2, ?_, (hV2 rid hNotIn).trans hV1⟩
        unfold evalAirBlock; rw [hE1]; exact hE2
      · have hnr := hNoRead p hmem
        simp only [hOp, List.all_eq_true] at hnr
        rcases Option.map_eq_some_iff.mp hFind with ⟨pair, hfp, hfst⟩
        have hNotDefOrSelf := hnr pair (List.mem_of_find?_eq_some hfp)
        simp only [hfst] at hNotDefOrSelf
        have hxNe : x.result ≠ some airV := by
          rcases Bool.or_eq_true _ _ |>.mp hNotDefOrSelf with hSelf | hNotDef
          · have hEqV : some rid = some airV := hRes.symm.trans (beq_iff_eq.mp hSelf)
            injection hEqV with hRidEq
            subst hRidEq
            cases hxr : x.result with
            | none => simp
            | some xr =>
              simp only [List.filterMap_cons, hxr, List.nodup_cons] at hNodup
              intro heq; injection heq with hEqX
              exact hNodup.1 (hEqX ▸ List.mem_filterMap.mpr ⟨p, hInXs, by simp [hRes]⟩)
          · simp only [Bool.not_eq_true'] at hNotDef
            intro heq
            have hMem : airV ∈ (x :: xs).filterMap (·.result) := by
              simp only [List.filterMap_cons, heq]; exact List.mem_cons_self ..
            rw [List.contains_iff_mem.mpr hMem] at hNotDef; cases hNotDef
        have hStep1 : ∃ st1, evalAirInst O mm isVs env prevBb st x = .cont st1 ∧ st1.vals airV = st.vals airV := by
          simp only [evalAirInst, hxop]
          cases incX.find? (fun e => e.2 == prevBb) with
          | none => exact ⟨st, rfl, rfl⟩
          | some _ =>
            cases hr : x.result with
            | none => exact ⟨st, rfl, rfl⟩
            | some r0 =>
              have hne : r0 ≠ airV := fun h => hxNe (by simp [hr, h])
              exact ⟨_, rfl, by simp [setAirVal, beq_false_of_ne (Ne.symm hne)]⟩
        rcases hStep1 with ⟨st1, hE1, hV1⟩
        rcases ih st1 hRestAll hRestDisj p hInXs rid inc airV hRes hOp hFind with
          ⟨st2, hE2, hV2⟩
        refine ⟨st2, ?_, hV2.trans hV1⟩
        unfold evalAirBlock; rw [hE1]; exact hE2
    | _ => simp [hxop] at hxPhi

-- ============================================================================
-- Init / Aux Seed / AIR Preservation Helpers
-- ============================================================================

theorem checkIrTypeWf_res {m : IrModule} (hWf : checkIrTypeWf m = true)
    {i : Nat} {inst : IrInst} (hi : m.insts[i]? = some inst) (hd : inst.dead = false) :
    inst.result = i ∧ instPayloadTypeOk m inst = true := by
  have hlt := getElem?_lt_size hi
  unfold checkIrTypeWf at hWf
  have h := List.all_eq_true.mp hWf i (List.mem_range.mpr hlt)
  simp only [hi, hd, Bool.false_eq_true, ↓reduceIte, Bool.and_eq_true, beq_iff_eq] at h
  exact h

theorem checkIrLaneWf_at {m : IrModule} (hWf : checkIrLaneWf m = true)
    {i : Nat} {inst : IrInst} (hi : m.insts[i]? = some inst) (hd : inst.dead = false) :
    inst.ty.lanes ≤ 4 ∧ checkIrInstLaneWf m inst = true := by
  have hlt := getElem?_lt_size hi
  unfold checkIrLaneWf at hWf
  have h := List.all_eq_true.mp hWf i (List.mem_range.mpr hlt)
  simp only [hi, hd, Bool.false_eq_true, ↓reduceIte, Bool.and_eq_true, decide_eq_true_eq] at h
  exact h

theorem symVWf_mkVarSym (ver lanes id : Nat) : symVWf ver (mkVarSym lanes id) := by
  intro s hs
  simp only [mkVarSym, List.mem_map, List.mem_range] at hs
  rcases hs with ⟨_, _, rfl⟩; trivial

theorem symVWf_packLanesSym (ver m : Nat) (v : SymV) (hv : symVWf ver v) :
    symVWf ver (packLanesSym m v) := by
  intro s hs
  unfold packLanesSym at hs
  rw [List.mem_filterMap] at hs
  rcases hs with ⟨_, _, hc⟩
  exact hv s (List.mem_of_getElem? hc)

theorem evalSymV_mkVarSym (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal) (id lanes : Nat)
    (hLen : (irE id).length = lanes) :
    evalSymV O mm env irE hist (mkVarSym lanes id) = irE id := by
  apply List.ext_getElem
  · simp [evalSymV, mkVarSym, hLen]
  · intro i _ h2
    simp only [evalSymV, mkVarSym, List.getElem_map, List.getElem_range, evalSymS, evalSymLeaf,
               List.getD, List.getElem?_eq_getElem h2, Option.getD_some]

theorem findPosNatAux_some (xs : List Nat) (x idx pos : Nat)
    (h : findPosNatAux xs x idx = some pos) :
    idx ≤ pos ∧ pos - idx < xs.length ∧ xs[pos - idx]? = some x := by
  induction xs generalizing idx with
  | nil => simp [findPosNatAux] at h
  | cons y ys ih =>
    unfold findPosNatAux at h
    by_cases hyx : y = x
    · simp only [hyx, beq_self_eq_true, ↓reduceIte, Option.some.injEq] at h
      subst h
      refine ⟨Nat.le_refl idx, by simp, by simp [hyx]⟩
    · have hb : (y == x) = false := beq_false_of_ne hyx
      simp only [hb, Bool.false_eq_true, ↓reduceIte] at h
      rcases ih (idx + 1) h with ⟨hle, hlt, hget⟩
      refine ⟨by omega, by simp only [List.length_cons]; omega, ?_⟩
      have hsub : pos - idx = (pos - (idx + 1)) + 1 := by omega
      rw [hsub, List.getElem?_cons_succ]
      exact hget

theorem packLanes_getElem?_of_all_lt {α : Type} (mk : Nat) (v : List α) (pos c : Nat)
    (hlt : (maskActiveLanes mk).all (fun k => decide (k < v.length)) = true)
    (hget : (maskActiveLanes mk)[pos]? = some c) :
    (packLanes mk v)[pos]? = v[c]? := by
  have haux : ∀ (idxs : List Nat) (p t : Nat),
      (∀ k ∈ idxs, k < v.length) → idxs[p]? = some t →
      (idxs.filterMap (fun k => v[k]?))[p]? = v[t]? := by
    intro idxs
    induction idxs with
    | nil => intro _ _ _ h; simp at h
    | cons k ks ih =>
      intro p t hAll hp
      have hk : k < v.length := hAll k (by simp)
      have hks : ∀ j ∈ ks, j < v.length := fun j hj => hAll j (by simp [hj])
      simp only [List.filterMap_cons, List.getElem?_eq_getElem hk]
      cases p with
      | zero =>
        simp only [List.getElem?_cons_zero, Option.some.injEq] at hp
        subst hp
        simp [List.getElem?_eq_getElem hk]
      | succ p' =>
        simp only [List.getElem?_cons_succ] at hp ⊢
        exact ih p' t hks hp
  unfold packLanes
  exact haux (maskActiveLanes mk) pos c
    (fun k hk => of_decide_eq_true (List.all_eq_true.mp hlt k hk))
    hget

theorem symVWf_seedSymInBlock (m : IrModule) (air : AirModule) (w : TranslationWitness)
    (ver : Nat) (ids : List Nat) (id : Nat) :
    symVWf ver (seedSymInBlock m air w ids id) := by
  have hVar : ∀ lanes, symVWf ver (mkVarSym lanes id) := fun lanes s hmem => by
    simp only [mkVarSym, List.mem_map, List.mem_range] at hmem
    rcases hmem with ⟨_, _, rfl⟩; trivial
  unfold seedSymInBlock
  cases hs : seedSymForIr? m air w id with
  | some cSym =>
    have hcl := symVClosed_seedSymForIr m air w id cSym hs
    exact fun s hmem => symSClosed_symSWf s (List.all_eq_true.mp hcl s hmem) ver
  | none =>
    dsimp only
    cases w.valMap[id]?.join with
    | none => exact hVar _
    | some airId =>
      dsimp only
      split
      · cases ids.find? (fun r => w.valMap[r]?.join == some airId) with
        | none => exact hVar _
        | some rep =>
          dsimp only
          split
          · exact hVar _
          · split
            · intro s hmem
              simp only [List.mem_map, List.mem_range] at hmem
              rcases hmem with ⟨c, _, rfl⟩
              cases findPosNat (maskActiveLanes (effectiveMask m w id)) c with
              | none => trivial
              | some pos =>
                dsimp only
                have hRepWf := symVWf_packLanesSym ver (effectiveMask m w rep)
                  (seedSymForIr m air w rep) (symVWf_seedSymForIr m air w ver rep)
                unfold List.getD
                cases hget : (packLanesSym (effectiveMask m w rep) (seedSymForIr m air w rep))[pos]? with
                | none => trivial
                | some t => exact hRepWf t (List.mem_of_getElem? hget)
            · exact hVar _
      · cases symAirLookup? (initAirSeedSymVals air) airId with
        | none => exact hVar _
        | some sv =>
          cases sv with
          | vec cSym =>
            dsimp only
            by_cases hCond :
                (cSym.all symSClosed &&
                 (maskActiveLanes (effectiveMask m w id)).length == cSym.length &&
                 (maskActiveLanes (effectiveMask m w id)).all (fun c => decide (c < irLanes m id))) = true
            · simp only [hCond, ↓reduceIte]
              simp only [Bool.and_eq_true] at hCond
              have hClAll := List.all_eq_true.mp hCond.1.1
              intro s hmem
              simp only [List.mem_map, List.mem_range] at hmem
              rcases hmem with ⟨c, _, rfl⟩
              cases findPosNat (maskActiveLanes (effectiveMask m w id)) c with
              | none => trivial
              | some pos =>
                dsimp only
                unfold List.getD
                cases hget : cSym[pos]? with
                | none => trivial
                | some t => exact symSClosed_symSWf t (hClAll t (List.mem_of_getElem? hget)) ver
            · simp only [hCond, Bool.false_eq_true, ↓reduceIte]
              exact hVar _
          | _ => exact hVar _

theorem evalSymV_seedSymInBlock (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (m : IrModule) (air : AirModule) (w : TranslationWitness) (ids : List Nat)
    (irVals : Nat → VecVal) (airVals : Nat → AirVal) (hist : Nat → Nat → Nat → VecVal)
    (hLen : ∀ id ∈ ids, ∃ inst, m.insts[id]? = some inst ∧ (irVals id).length = inst.ty.lanes)
    (hClosed : ∀ id ∈ ids, isClosedIrSeed m air w id = true →
      ∀ h, irVals id = evalSymV O mm env irVals h (seedSymForIr m air w id))
    (hMatch : ∀ id ∈ ids, ∀ airId, w.valMap[id]?.join = some airId →
      airVals airId = .vec (packLanes (effectiveMask m w id) (irVals id)))
    (hInit : ∀ airId sv, symAirLookup? (initAirSeedSymVals air) airId = some sv →
      evalSymVal O mm env irVals hist sv = airVals airId)
    (x : Nat) (hx : x ∈ ids) :
    evalSymV O mm env irVals hist (seedSymInBlock m air w ids x) = irVals x := by
  have hMkVar : ∀ (hNone : seedSymForIr? m air w x = none),
      evalSymV O mm env irVals hist (mkVarSym (irLanes m x) x) = irVals x := by
    intro _
    rcases hLen x hx with ⟨inst, hGet, hL⟩
    have hLn : irLanes m x = inst.ty.lanes := by simp [irLanes, hGet]
    rw [hLn, evalSymV_mkVarSym O mm env irVals hist x inst.ty.lanes hL]
  unfold seedSymInBlock
  cases hs : seedSymForIr? m air w x with
  | some cSym =>
    have hCl : isClosedIrSeed m air w x = true := by simp [isClosedIrSeed, hs]
    have hEq := (hClosed x hx hCl hist).symm
    unfold seedSymForIr at hEq
    simpa [hs] using hEq
  | none =>
    dsimp only
    cases hMap : w.valMap[x]?.join with
    | none => exact hMkVar hs
    | some airId =>
      dsimp only
      split
      · cases hFind : ids.find? (fun r => w.valMap[r]?.join == some airId) with
        | none => exact hMkVar hs
        | some rep =>
          dsimp only
          split
          · exact hMkVar hs
          · by_cases hCond :
                ((maskActiveLanes (effectiveMask m w x)).length ==
                   (packLanesSym (effectiveMask m w rep) (seedSymForIr m air w rep)).length &&
                 (maskActiveLanes (effectiveMask m w x)).all (fun c => decide (c < irLanes m x))) = true
            · simp only [hCond, ↓reduceIte]
              simp only [Bool.and_eq_true, beq_iff_eq] at hCond
              rcases hCond with ⟨hLenEq, hAllLt⟩
              rcases hLen x hx with ⟨xInst, hxGet, hxLen⟩
              have hxLn : irLanes m x = xInst.ty.lanes := by simp [irLanes, hxGet]
              have hRepMem : rep ∈ ids := List.mem_of_find?_eq_some hFind
              have hRepMap : w.valMap[rep]?.join = some airId :=
                beq_iff_eq.mp (by simpa using List.find?_some hFind)
              have hRepEval : evalSymV O mm env irVals hist (seedSymForIr m air w rep) = irVals rep := by
                cases hClR : isClosedIrSeed m air w rep with
                | true => exact (hClosed rep hRepMem hClR hist).symm
                | false =>
                  have hNoneR : seedSymForIr? m air w rep = none := by
                    unfold isClosedIrSeed at hClR; cases h : seedSymForIr? m air w rep <;> simp_all
                  unfold seedSymForIr; rw [hNoneR]
                  rcases hLen rep hRepMem with ⟨rInst, hrGet, hrLen⟩
                  have hrLn : irLanes m rep = rInst.ty.lanes := by simp [irLanes, hrGet]
                  rw [hrLn, evalSymV_mkVarSym O mm env irVals hist rep rInst.ty.lanes hrLen]
              have hPackedEq :
                  evalSymV O mm env irVals hist
                    (packLanesSym (effectiveMask m w rep) (seedSymForIr m air w rep)) =
                  packLanes (effectiveMask m w x) (irVals x) := by
                rw [evalSymV_packLanesSym, hRepEval]
                have hm1 := hMatch rep hRepMem airId hRepMap
                have hm2 := hMatch x hx airId hMap
                rw [hm1] at hm2
                exact AirVal.vec.inj hm2
              apply List.ext_getElem
              · simp [evalSymV, hxLn, hxLen]
              · intro c h1 h2
                simp only [evalSymV, List.getElem_map, List.getElem_range]
                cases hPos : findPosNat (maskActiveLanes (effectiveMask m w x)) c with
                | none =>
                  simp only [evalSymS, evalSymLeaf, List.getD, List.getElem?_eq_getElem h2, Option.getD_some]
                | some pos =>
                  have hPosInfo := findPosNatAux_some (maskActiveLanes (effectiveMask m w x)) c 0 pos hPos
                  have hPosLtAct : pos < (maskActiveLanes (effectiveMask m w x)).length := by
                    simpa using hPosInfo.2.1
                  have hPosLtPack :
                      pos < (packLanesSym (effectiveMask m w rep) (seedSymForIr m air w rep)).length := by
                    omega
                  have hActAt : (maskActiveLanes (effectiveMask m w x))[pos]? = some c := by
                    simpa using hPosInfo.2.2
                  have hAllLtX :
                      (maskActiveLanes (effectiveMask m w x)).all (fun k => decide (k < (irVals x).length)) = true := by
                    simpa [hxLn, hxLen] using hAllLt
                  have hPackAt :
                      (packLanes (effectiveMask m w x) (irVals x))[pos]? = (irVals x)[c]? :=
                    packLanes_getElem?_of_all_lt (effectiveMask m w x) (irVals x) pos c hAllLtX hActAt
                  have hEvalAt :
                      (evalSymV O mm env irVals hist
                        (packLanesSym (effectiveMask m w rep) (seedSymForIr m air w rep)))[pos]? =
                      some (evalSymS O mm env irVals hist
                        ((packLanesSym (effectiveMask m w rep) (seedSymForIr m air w rep))[pos]'hPosLtPack)) := by
                    simp [evalSymV, List.getElem?_map, List.getElem?_eq_getElem hPosLtPack]
                  rw [hPackedEq, hPackAt, List.getElem?_eq_getElem h2] at hEvalAt
                  simp only [List.getD, List.getElem?_eq_getElem hPosLtPack, Option.getD_some]
                  exact (Option.some.inj hEvalAt).symm
            · simp only [hCond, Bool.false_eq_true, ↓reduceIte]
              exact hMkVar hs
      · cases hLk : symAirLookup? (initAirSeedSymVals air) airId with
        | none => exact hMkVar hs
        | some sv =>
          cases sv with
          | vec cSym =>
            dsimp only
            by_cases hCond :
                (cSym.all symSClosed &&
                 (maskActiveLanes (effectiveMask m w x)).length == cSym.length &&
                 (maskActiveLanes (effectiveMask m w x)).all (fun c => decide (c < irLanes m x))) = true
            · simp only [hCond, ↓reduceIte]
              simp only [Bool.and_eq_true, beq_iff_eq] at hCond
              rcases hCond with ⟨⟨_, hLenEq⟩, hAllLt⟩
              rcases hLen x hx with ⟨xInst, hxGet, hxLen⟩
              have hxLn : irLanes m x = xInst.ty.lanes := by simp [irLanes, hxGet]
              have hPackedEq :
                  evalSymV O mm env irVals hist cSym =
                  packLanes (effectiveMask m w x) (irVals x) := by
                have h1 := hInit airId (.vec cSym) hLk
                have h2 := hMatch x hx airId hMap
                rw [h2] at h1
                exact AirVal.vec.inj h1
              apply List.ext_getElem
              · simp [evalSymV, hxLn, hxLen]
              · intro c h1 h2
                simp only [evalSymV, List.getElem_map, List.getElem_range]
                cases hPos : findPosNat (maskActiveLanes (effectiveMask m w x)) c with
                | none =>
                  simp only [evalSymS, evalSymLeaf, List.getD, List.getElem?_eq_getElem h2, Option.getD_some]
                | some pos =>
                  have hPosInfo := findPosNatAux_some (maskActiveLanes (effectiveMask m w x)) c 0 pos hPos
                  have hPosLtAct : pos < (maskActiveLanes (effectiveMask m w x)).length := by
                    simpa using hPosInfo.2.1
                  have hPosLtC : pos < cSym.length := by omega
                  have hActAt : (maskActiveLanes (effectiveMask m w x))[pos]? = some c := by
                    simpa using hPosInfo.2.2
                  have hAllLtX :
                      (maskActiveLanes (effectiveMask m w x)).all (fun k => decide (k < (irVals x).length)) = true := by
                    simpa [hxLn, hxLen] using hAllLt
                  have hPackAt :
                      (packLanes (effectiveMask m w x) (irVals x))[pos]? = (irVals x)[c]? :=
                    packLanes_getElem?_of_all_lt (effectiveMask m w x) (irVals x) pos c hAllLtX hActAt
                  have hEvalAt :
                      (evalSymV O mm env irVals hist cSym)[pos]? =
                      some (evalSymS O mm env irVals hist (cSym[pos]'hPosLtC)) := by
                    simp [evalSymV, List.getElem?_map, List.getElem?_eq_getElem hPosLtC]
                  rw [hPackedEq, hPackAt, List.getElem?_eq_getElem h2] at hEvalAt
                  simp only [List.getD, List.getElem?_eq_getElem hPosLtC, Option.getD_some]
                  exact (Option.some.inj hEvalAt).symm
            · simp only [hCond, Bool.false_eq_true, ↓reduceIte]
              exact hMkVar hs
          | _ => exact hMkVar hs

theorem symAirLookup_init_lt (air : AirModule) (id : Nat) (sv : SymVal)
    (h : symAirLookup? (initAirSeedSymVals air) id = some sv) : id < airParamEnd air := by
  unfold initAirSeedSymVals at h
  unfold airParamEnd
  rcases symAir_split3 h with hg | hc | hp
  · unfold symAirLookup? at hg
    rcases Option.map_eq_some_iff.mp hg with ⟨p, hfg, _⟩
    have hmem := List.mem_of_find?_eq_some hfg
    have hpred : p.1 = id := beq_iff_eq.mp (by simpa using List.find?_some hfg)
    rw [List.mem_filterMap] at hmem
    rcases hmem with ⟨i, hi, himg⟩; rw [List.mem_range] at hi
    cases hgi : air.globals[i]? with
    | none => simp [hgi] at himg
    | some opt =>
      cases opt with
      | none => simp [hgi] at himg
      | some _ => simp only [hgi, Option.some.injEq] at himg; rw [← himg] at hpred; dsimp only at hpred; omega
  · unfold symAirLookup? at hc
    rcases Option.map_eq_some_iff.mp hc with ⟨p, hfc, _⟩
    have hmem := List.mem_of_find?_eq_some hfc
    have hpred : p.1 = id := beq_iff_eq.mp (by simpa using List.find?_some hfc)
    rw [List.mem_map] at hmem
    rcases hmem with ⟨i, hi, rfl⟩; rw [List.mem_range] at hi; dsimp only at hpred; omega
  · unfold symAirLookup? at hp
    rcases Option.map_eq_some_iff.mp hp with ⟨p, hfp, _⟩
    have hmem := List.mem_of_find?_eq_some hfp
    have hpred : p.1 = id := beq_iff_eq.mp (by simpa using List.find?_some hfp)
    rw [List.mem_filterMap] at hmem
    rcases hmem with ⟨i, hi, himg⟩; rw [List.mem_range] at hi
    cases hpi : air.params[i]? with
    | none => simp [hpi] at himg
    | some _ => simp only [hpi, Option.some.injEq] at himg; rw [← himg] at hpred; dsimp only at hpred; omega

theorem evalAirInit_sym_match (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (air : AirModule) (id : Nat) (sv : SymVal)
    (h : symAirLookup? (initAirSeedSymVals air) id = some sv)
    (cfg : IrModuleCfg) (hEnv : envWellTyped O cfg env)
    (hAirInLen : ∀ iid kt lanes dt, AirParamRole.input iid kt lanes dt ∈ air.params.toList →
      (env.inputVal iid).length = lanes) :
    symValWf 0 sv ∧ symValBankOk mm air.isVs 0 sv ∧
    evalSymVal O mm env irE hist sv = (initAirState air env).vals id := by
  unfold initAirSeedSymVals at h
  unfold initAirState
  rcases symAir_split3 h with hg | hc | hp
  · unfold symAirLookup? at hg
    rcases Option.map_eq_some_iff.mp hg with ⟨p, hfg, hsnd⟩
    have hmem := List.mem_of_find?_eq_some hfg
    have hpred : p.1 = id := beq_iff_eq.mp (by simpa using List.find?_some hfg)
    rw [List.mem_filterMap] at hmem
    rcases hmem with ⟨i, hi, himg⟩; rw [List.mem_range] at hi
    cases hgi : air.globals[i]? with
    | none => simp [hgi] at himg
    | some opt =>
      cases opt with
      | none => simp [hgi] at himg
      | some fcId =>
        simp only [hgi, Option.some.injEq] at himg
        rw [← himg] at hpred hsnd; dsimp only at hpred hsnd; subst hsnd; subst hpred
        exact ⟨trivial, trivial, by simp only [hi, ↓reduceIte, hgi, evalSymVal, evalSymPtr]⟩
  · unfold symAirLookup? at hc
    rcases Option.map_eq_some_iff.mp hc with ⟨p, hfc, hsnd⟩
    have hmem := List.mem_of_find?_eq_some hfc
    have hpred : p.1 = id := beq_iff_eq.mp (by simpa using List.find?_some hfc)
    rw [List.mem_map] at hmem
    rcases hmem with ⟨i, hi, rfl⟩; rw [List.mem_range] at hi
    dsimp only at hpred hsnd; subst hsnd; subst hpred
    have hcl := symVClosed_symAirConst air.constants 4 i
    have h1 : ¬(air.numGlobals + air.numFunctions + i < air.numGlobals) := by omega
    have h2 : air.numGlobals + air.numFunctions + i ≥ air.numGlobals + air.numFunctions ∧
        air.numGlobals + air.numFunctions + i < air.numGlobals + air.numFunctions + air.constants.size := by omega
    have hsub : air.numGlobals + air.numFunctions + i - (air.numGlobals + air.numFunctions) = i := by omega
    refine ⟨fun s hs => symSClosed_symSWf s (List.all_eq_true.mp hcl s hs) 0, trivial, ?_⟩
    simp only [h1, h2, decide_true, Bool.and_self, ↓reduceIte, evalSymVal]
    rw [hsub]
    exact congrArg AirVal.vec (evalSymV_symAirConst O mm env irE hist air.constants 4 i)
  · unfold symAirLookup? at hp
    rcases Option.map_eq_some_iff.mp hp with ⟨p, hfp, hsnd⟩
    have hmem := List.mem_of_find?_eq_some hfp
    have hpred : p.1 = id := beq_iff_eq.mp (by simpa using List.find?_some hfp)
    rw [List.mem_filterMap] at hmem
    rcases hmem with ⟨i, hi, himg⟩; rw [List.mem_range] at hi
    cases hpi : air.params[i]? with
    | none => simp [hpi] at himg
    | some role =>
      simp only [hpi, Option.some.injEq] at himg
      rw [← himg] at hpred hsnd; dsimp only at hpred hsnd; subst hsnd; subst hpred
      have h1 : ¬(air.numGlobals + air.numFunctions + air.constants.size + i < air.numGlobals) := by omega
      have h2b : (decide (air.numGlobals + air.numFunctions + air.constants.size + i ≥ air.numGlobals + air.numFunctions) &&
          decide (air.numGlobals + air.numFunctions + air.constants.size + i < air.numGlobals + air.numFunctions + air.constants.size)) = false := by
        rw [Bool.and_eq_false_iff]; right; exact decide_eq_false (by omega)
      have h3 : air.numGlobals + air.numFunctions + air.constants.size + i ≥ air.numGlobals + air.numFunctions + air.constants.size ∧
          air.numGlobals + air.numFunctions + air.constants.size + i < air.numGlobals + air.numFunctions + air.constants.size + air.params.size := by omega
      have hsub : air.numGlobals + air.numFunctions + air.constants.size + i -
          (air.numGlobals + air.numFunctions + air.constants.size) = i := by omega
      have hwf : symValWf 0 (symAirParam role) := by
        cases role with
        | input _ _ _ _ =>
          intro s hs; simp only [List.mem_map, List.mem_range] at hs
          rcases hs with ⟨_, _, rfl⟩; trivial
        | tileColor _ =>
          intro s hs; simp only [List.mem_map, List.mem_range] at hs
          rcases hs with ⟨_, _, rfl⟩; trivial
        | vertexId | instanceId =>
          intro s hs; simp only [List.mem_singleton] at hs; subst hs; trivial
        | rawStream _ | constBuf | constBank _
        | runtimeUniform _ | texture _ _ _ _ _ | sampler _ => trivial
      have hbk : symValBankOk mm air.isVs 0 (symAirParam role) := by cases role <;> trivial
      refine ⟨hwf, hbk, ?_⟩
      simp only [h1, h2b, h3, decide_true, Bool.and_self, Bool.false_eq_true, ↓reduceIte]
      rw [hsub, hpi]
      have hmemP : role ∈ air.params.toList := Array.mem_toList_iff.mpr (Array.mem_of_getElem? hpi)
      have hInL : ∀ iid kt lanes dt, role = .input iid kt lanes dt → (env.inputVal iid).length = lanes := by
        intro iid kt lanes dt hr; rw [hr] at hmemP; exact hAirInLen iid kt lanes dt hmemP
      have hTileL : ∀ slot, role = .tileColor slot → (env.tileColor slot).length = 4 := by
        intro slot _; exact hEnv.2.2.2.2.2.2.2.1 slot
      exact evalSymVal_symAirParam O mm env irE hist role hInL hTileL

theorem evalAirInst_preserves_val (O : ExtOracle) (mm : MathMode) (isVs : Bool)
    (env : RuntimeEnv) (prevBb id : Nat) (st : AirExecState) (inst : AirInst)
    (hne : inst.result ≠ some id) :
    match evalAirInst O mm isVs env prevBb st inst with
    | .cont st' => st'.vals id = st.vals id
    | .jumped st' _ => st'.vals id = st.vals id
    | .returned st' _ => st'.vals id = st.vals id := by
  cases inst with
  | mk res op =>
    have hBind : ∀ v, (match res with | some rid => { st with vals := setAirVal st.vals rid v } | none => st).vals id = st.vals id := by
      intro v; cases res with
      | none => rfl
      | some rid =>
        have hrid : rid ≠ id := fun h => hne (by simp [h])
        simp [setAirVal, Ne.symm hrid]
    unfold evalAirInst
    dsimp only
    cases op with
    | binop _ _ _ _ | extractElt _ _ | insertElt _ _ _ | shuffleVec _ _ _
    | alloca _ _ | extractVal _ _ | insertVal _ _ _ | cmp2 _ _ _ => dsimp only; exact hBind _
    | ret _ | br _ | condBr _ _ _ => rfl
    | cast src _ _ _ => dsimp only; cases st.vals src <;> exact hBind _
    | phi inc =>
      dsimp only; cases inc.find? (fun e => e.2 == prevBb) with
      | none => rfl | some _ => exact hBind _
    | load ptr isSc _ =>
      dsimp only; cases (st.vals ptr).asPtr with
      | none => exact hBind _
      | some p =>
        cases p with
        | constBuf _ isB | constBank _ _ isB =>
          dsimp only; cases (isB || isSc) <;> exact hBind _
        | _ => dsimp only; exact hBind _
    | vselect tv _ cv =>
      dsimp only
      cases ((st.vals cv).asVec.length == 1) with
      | false => exact hBind _
      | true =>
        cases (st.vals cv).asVec.getD 0 .vUndef with
        | vBool b => cases b <;> exact hBind _
        | _ => cases st.vals tv <;> exact hBind _
    | call fn _ prod =>
      dsimp only
      cases (fn == "air.discard_fragment") with
      | true => rfl
      | false =>
        cases evalAirCall O fn _ with
        | none => rfl
        | some _ => cases prod with | false => rfl | true => exact hBind _
    | gep base idx _ _ =>
      dsimp only
      cases (st.vals idx).asVec.getD 0 .vUndef <;> cases (st.vals base).asPtr with
      | none => exact hBind _
      | some p => cases p <;> dsimp only <;> exact hBind _
    | store ptr _ =>
      dsimp only; cases (st.vals ptr).asPtr with
      | none => rfl
      | some p => cases p <;> dsimp only <;> exact hBind _

theorem evalAirBlock_preserves_val (O : ExtOracle) (mm : MathMode) (isVs : Bool)
    (env : RuntimeEnv) (prevBb id : Nat) :
    ∀ (insts : List AirInst) (st : AirExecState),
      (∀ inst ∈ insts, inst.result ≠ some id) →
      match evalAirBlock O mm isVs env prevBb st insts with
      | .cont st' => st'.vals id = st.vals id
      | .jumped st' _ => st'.vals id = st.vals id
      | .returned st' _ => st'.vals id = st.vals id
  | [], _, _ => rfl
  | inst :: rest, st, hne => by
    have h1 := evalAirInst_preserves_val O mm isVs env prevBb id st inst (hne inst (List.mem_cons_self ..))
    unfold evalAirBlock
    cases hs : evalAirInst O mm isVs env prevBb st inst with
    | cont st' =>
      rw [hs] at h1
      have h2 := evalAirBlock_preserves_val O mm isVs env prevBb id rest st'
        (fun x hx => hne x (List.mem_cons_of_mem _ hx))
      dsimp only
      cases hr : evalAirBlock O mm isVs env prevBb st' rest with
      | cont _ => simp only [hr] at h2 ⊢; exact h2.trans h1
      | jumped _ _ => simp only [hr] at h2 ⊢; exact h2.trans h1
      | returned _ _ => simp only [hr] at h2 ⊢; exact h2.trans h1
    | jumped _ _ => rw [hs] at h1; exact h1
    | returned _ _ => rw [hs] at h1; exact h1

theorem aux_mem_list {w : TranslationWitness} {id : Nat}
    (h : (∃ (sid : Nat), w.scratchAllocaIds[sid]?.join = some id) ∨
         (∃ (s : Nat), w.rawStreamBaseIds[s]?.join = some id) ∨
         (∃ (s : Nat), w.fetch4OfsIds[s]?.join = some id)) : id ∈ auxIdList w := by
  unfold auxIdList
  rcases h with ⟨sid, hs⟩ | ⟨s, hs⟩ | ⟨s, hs⟩
  · apply List.mem_append_left; apply List.mem_append_left
    cases h1 : w.scratchAllocaIds[sid]? with
    | none => simp [h1] at hs
    | some opt =>
      simp only [h1, Option.join_some] at hs
      exact List.mem_filterMap.mpr ⟨opt, Array.mem_toList_iff.mpr (Array.mem_of_getElem? h1), hs⟩
  · apply List.mem_append_left; apply List.mem_append_right
    cases h1 : w.rawStreamBaseIds[s]? with
    | none => simp [h1] at hs
    | some opt =>
      simp only [h1, Option.join_some] at hs
      exact List.mem_filterMap.mpr ⟨opt, Array.mem_toList_iff.mpr (Array.mem_of_getElem? h1), hs⟩
  · apply List.mem_append_right
    cases h1 : w.fetch4OfsIds[s]? with
    | none => simp [h1] at hs
    | some opt =>
      simp only [h1, Option.join_some] at hs
      exact List.mem_filterMap.mpr ⟨opt, Array.mem_toList_iff.mpr (Array.mem_of_getElem? h1), hs⟩

theorem evalAuxSeed_match (O : ExtOracle) (mm : MathMode) (env : RuntimeEnv)
    (m : IrModule) (air : AirModule) (w : TranslationWitness)
    (hEnv : envWellTyped O m.toCfg env)
    (irE : Nat → VecVal) (hist : Nat → Nat → Nat → VecVal)
    (airSt : AirExecState)
    (hAlloca : ∀ (sid aid : Nat), w.scratchAllocaIds[sid]?.join = some aid → airSt.vals aid = .ptr (.scratch sid 0 false))
    (hStream : ∀ (s rid : Nat), w.rawStreamBaseIds[s]?.join = some rid → airSt.vals rid = .vec [.vI32 (evalRawStreamBase m.toCfg env s)])
    (hFetch4 : ∀ (s fid : Nat) (sd : IrSamplerInfo), w.fetch4OfsIds[s]?.join = some fid → m.samplers[s]? = some sd →
      airSt.vals fid = .vec [
        .vF32 (O.fbin .div (mm == .fastMath) bitsFetch4OfsF32 (O.uiToFp (O.texWidth sd.index sd.isDepth))),
        .vF32 (O.fbin .div (mm == .fastMath) bitsFetch4OfsF32 (O.uiToFp (O.texHeight sd.index sd.isDepth)))])
    (id : Nat) (sv : SymVal)
    (hLk : symAirLookup? (buildAuxAirSeeds mm m w false) id = some sv) :
    symValWf 0 sv ∧ symValBankOk mm air.isVs 0 sv ∧
    airSt.vals id = evalSymVal O mm env irE hist sv := by
  unfold symAirLookup? buildAuxAirSeeds at hLk
  simp only [Bool.false_eq_true, ↓reduceIte] at hLk
  rw [find?_append_opt, find?_append_opt] at hLk
  have hwt := hEnv.2.2.1
  cases ha : ((List.range w.scratchAllocaIds.size).filterMap fun sid =>
      (w.scratchAllocaIds[sid]?.join).map fun aid => (aid, SymVal.ptr (.scratch sid (sI32 0)))).find?
      (fun e => e.1 == id) with
  | some p =>
    simp only [ha, Option.map_some, Option.some.injEq] at hLk
    have hmem := List.mem_of_find?_eq_some ha
    have hpred : p.1 = id := beq_iff_eq.mp (by simpa using List.find?_some ha)
    rw [List.mem_filterMap] at hmem
    rcases hmem with ⟨sid, _, himg⟩
    cases hopt : w.scratchAllocaIds[sid]?.join with
    | none => simp [hopt] at himg
    | some aid =>
      simp only [hopt, Option.map_some, Option.some.injEq] at himg
      rw [← himg] at hpred hLk; dsimp only at hpred hLk; subst hpred; subst hLk
      exact ⟨trivial, trivial, by rw [hAlloca sid aid hopt]; rfl⟩
  | none =>
    simp only [ha] at hLk
    cases hb : ((List.range w.rawStreamBaseIds.size).filterMap fun s =>
        (w.rawStreamBaseIds[s]?.join).map fun rid => (rid, SymVal.vec [symRawStreamBase mm m.toCfg s])).find?
        (fun e => e.1 == id) with
    | some p =>
      simp only [hb, Option.map_some, Option.some.injEq] at hLk
      have hmem := List.mem_of_find?_eq_some hb
      have hpred : p.1 = id := beq_iff_eq.mp (by simpa using List.find?_some hb)
      rw [List.mem_filterMap] at hmem
      rcases hmem with ⟨s, _, himg⟩
      cases hopt : w.rawStreamBaseIds[s]?.join with
      | none => simp [hopt] at himg
      | some rid =>
        simp only [hopt, Option.map_some, Option.some.injEq] at himg
        rw [← himg] at hpred hLk; dsimp only at hpred hLk; subst hpred; subst hLk
        refine ⟨fun x hx => by simp at hx; subst hx; exact symSWf_symRawStreamBase', trivial, ?_⟩
        rw [hStream s rid hopt]
        simp [evalSymVal, evalSymV, evalSymS_symRawStreamBase O mm env irE hist m.toCfg s hwt]
    | none =>
      simp only [hb] at hLk
      rcases Option.map_eq_some_iff.mp hLk with ⟨p, hfp, hsnd⟩
      have hmem := List.mem_of_find?_eq_some hfp
      have hpred : p.1 = id := beq_iff_eq.mp (by simpa using List.find?_some hfp)
      rw [List.mem_filterMap] at hmem
      rcases hmem with ⟨s, _, himg⟩
      cases hopt : w.fetch4OfsIds[s]?.join with
      | none => simp [hopt] at himg
      | some fid =>
        cases hsd : m.samplers[s]? with
        | none => simp [hopt, hsd] at himg
        | some sd =>
          simp only [hopt, hsd, Option.some.injEq] at himg
          rw [← himg] at hpred hsnd; dsimp only at hpred hsnd; subst hpred; subst hsnd
          exact ⟨fun x hx => by simp [mkFetch4OfsSym] at hx; rcases hx with rfl | rfl <;> exact ⟨trivial, trivial⟩,
                 trivial, by rw [hFetch4 s fid sd hopt hsd]; rfl⟩

-- ============================================================================
-- Length, Non-Ret Output & `symIrLookup = none` Preservation
-- ============================================================================

theorem evalIrInstNonPhi_sc_len (O : ExtOracle) (mm : MathMode) (m : IrModule)
    (env : RuntimeEnv) (hLaneWf : checkIrLaneWf m = true)
    (idx : Nat) (inst : IrInst) (hGet : m.insts[idx]? = some inst) (hDead : inst.dead = false)
    (st : IrExecState) (hScLen : ∀ sid i, (st.scratches sid i).length = 4)
    (hReadsLen : ∀ r ∈ irInstReads inst.payload,
      ∃ ri, m.insts[r]? = some ri ∧ (st.vals r).length = ri.ty.lanes) :
    ∀ sid i, ((evalIrInstNonPhi O mm m.toCfg (fun j => m.insts[j]?.map (·.ty)) env st inst).scratches sid i).length = 4 := by
  have hLnOk := (checkIrLaneWf_at hLaneWf hGet hDead).2
  intro sid i
  cases st with
  | mk vals sc outs disc =>
    cases inst with
    | mk res ty dead pay =>
      dsimp only at hScLen hReadsLen hLnOk ⊢
      unfold evalIrInstNonPhi
      dsimp only
      split
      · rename_i sid' idxId valId mask
        cases hm : (mask == 0) with
        | true => simp [hScLen]
        | false =>
          simp only [Bool.false_eq_true, ↓reduceIte]
          cases (vals idxId).getD 0 .vUndef with
          | vI32 iw =>
            dsimp only; unfold setScratch; split
            · cases hf : (mask == 0xf) with
              | true =>
                rcases hReadsLen valId (by simp [irInstReads]) with ⟨ri, hri, hrl⟩
                unfold checkIrInstLaneWf at hLnOk
                have hne : (mask != 0xf) = false := by simp [bne, hf]
                simp only [hne, Bool.false_or, beq_iff_eq,
                           irLanes, hri, Option.map_some, Option.getD_some] at hLnOk
                simp only [hri, Option.map_some]
                cases ri.ty.scalar <;> simp [hrl, hLnOk]
              | false =>
                simp only [Bool.false_eq_true, ↓reduceIte, writeMaskMergeVec, List.length_map, List.length_range]
            · exact hScLen sid i
          | _ => exact hScLen sid i
      · exact hScLen sid i
      · rename_i cid; cases scalarBool (vals cid) 0 <;> exact hScLen sid i
      · exact hScLen sid i
      · split <;> exact hScLen sid i

private theorem evalVertexStreamDecode_len (O : ExtOracle) (mm : MathMode) (cfg : IrModuleCfg)
    (env : RuntimeEnv) (stream offsetBytes dt : Nat) :
    (evalVertexStreamDecode O mm cfg env stream offsetBytes dt).length = 4 := by
  unfold evalVertexStreamDecode
  match dt with
  | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 | 11 | 12 | 14 | 15 | 16 => simp
  | 13 =>
    dsimp only
    cases env.vertexStreamLoad stream (evalRawStreamBase cfg env stream + UInt32.ofNat offsetBytes + 0) 1 <;> rfl
  | _ + 17 => simp

private theorem evalIrLoadInput_len (O : ExtOracle) (mm : MathMode) (cfg : IrModuleCfg)
    (env : RuntimeEnv) (iid : Nat) (ty : ValueType)
    (hInLen : ∀ id info, cfg.inputs[id]? = some info → (env.inputVal id).length = info.ty.lanes)
    (hOk : (match cfg.inputs[iid]? with
      | none => ty.lanes == 4
      | some info =>
        if cfg.isRawBufferPull then ty.lanes == 4
        else if !cfg.isVs then
          if info.kindTag == 6 || info.kindTag == 7 || info.kindTag == 8 ||
             info.kindTag == 1 || info.kindTag == 2 then ty.lanes == 4
          else ty.lanes == info.ty.lanes
        else
          match info.d3dType with
          | some 5 | some 7 | some 16 => info.ty.lanes == 4 && ty.lanes == 4
          | some 6 | some 13 | some 14 | some 15 => ty.lanes == 4
          | _ => ty.lanes == info.ty.lanes) = true) :
    (evalIrLoadInput O mm cfg env iid).length = ty.lanes := by
  unfold evalIrLoadInput
  cases hInfo : cfg.inputs[iid]? with
  | none =>
    simp only [hInfo, beq_iff_eq] at hOk
    simp [hOk]
  | some info =>
    have hIn := hInLen iid info hInfo
    simp only [hInfo] at hOk
    by_cases hRaw : cfg.isRawBufferPull = true
    · simp only [hRaw, ↓reduceIte, beq_iff_eq] at hOk ⊢
      split <;> (try split) <;> (try split) <;> simp [hOk]
    · have hRawF : cfg.isRawBufferPull = false := Bool.eq_false_iff.mpr hRaw
      simp only [hRawF, Bool.false_eq_true, ↓reduceIte] at hOk ⊢
      by_cases hVs : cfg.isVs = true
      · simp only [hVs, Bool.not_true, Bool.false_eq_true, ↓reduceIte] at hOk ⊢
        cases hdt : info.d3dType with
        | none => simp only [hdt, beq_iff_eq] at hOk; simp [hIn, hOk]
        | some dt =>
          simp only [hdt] at hOk ⊢
          match dt with
          | 5 => simp only [Bool.and_eq_true, beq_iff_eq] at hOk; simp [hIn, hOk.1, hOk.2]
          | 7 => simp only [Bool.and_eq_true, beq_iff_eq] at hOk; simp [hIn, hOk.1, hOk.2]
          | 16 => simp only [Bool.and_eq_true, beq_iff_eq] at hOk; simp [hIn, hOk.1, hOk.2]
          | 6 | 14 | 15 =>
            simp only [beq_iff_eq] at hOk
            simp [hOk]
          | 13 =>
            simp only [beq_iff_eq] at hOk
            cases (env.inputVal iid).getD 0 .vUndef <;> simp [hOk]
          | 0 | 1 | 2 | 3 | 4 | 8 | 9 | 10 | 11 | 12 | _ + 17 =>
            simp only [beq_iff_eq] at hOk
            simp [hIn, hOk]
      · have hVsF : cfg.isVs = false := Bool.eq_false_iff.mpr hVs
        simp only [hVsF, Bool.not_false, ↓reduceIte] at hOk ⊢
        match hkt : info.kindTag with
        | 6 | 7 | 8 | 1 =>
          simp [hkt] at hOk
          simp [hOk]
        | 2 =>
          simp [hkt] at hOk
          cases scalarBool (env.inputVal iid) 0 <;> simp [hOk]
        | 5 =>
          simp [hkt] at hOk
          cases h4 : (info.ty.lanes == 4) with
          | true =>
            have h4eq : info.ty.lanes = 4 := beq_iff_eq.mp h4
            simp only [↓reduceIte, List.length_replicate, hOk, h4eq]
          | false =>
            simp only [Bool.false_eq_true, ↓reduceIte, hIn, hOk]
        | 0 | 3 | 4 | _ + 9 =>
          simp [hkt] at hOk
          simp [hIn, hOk]

private theorem evalIrSampleVal_len (O : ExtOracle) (mm : MathMode) (cfg : IrModuleCfg)
    (env : RuntimeEnv) (hEnv : envWellTyped O cfg env)
    (outScalar : ScalarType) (sid : Nat) (kind : SampleKind)
    (cVal : VecVal) (bVal dxVal dyVal : Option VecVal) (proj flip2D : Bool) :
    (evalIrSampleVal O mm cfg env outScalar sid kind cVal bVal dxVal dyVal proj flip2D).length = 4 := by
  have hTC := hEnv.2.2.2.2.2.2.2.1
  have hSmp := hEnv.2.2.2.2.2.2.2.2.2.2.2.2.2.2.1
  unfold evalIrSampleVal
  cases hsd : cfg.samplers[sid]? with
  | none => rfl
  | some sd =>
    cases hf : sd.fusedTileSlot with
    | some slot =>
      simp only [hf]
      cases (outScalar == .float16) with
      | true => simp [List.length_map, hTC slot]
      | false => simp [hTC slot]
    | none =>
      simp only [hf]
      cases (kind == SampleKind.fetch4 && sd.texType == TexType.twoD) with
      | true => simp
      | false =>
        simp only [Bool.false_eq_true, ↓reduceIte]
        cases sd.isShadow with
        | true => simp
        | false =>
          simp only [Bool.false_eq_true, ↓reduceIte]
          cases (kind == SampleKind.grad) with
          | true =>
            simp only [↓reduceIte]
            cases sd.isDepth with
            | true => simp
            | false => cases sd.isHalf <;> cases (outScalar == .float16) <;> simp [hSmp]
          | false =>
            simp only [Bool.false_eq_true, ↓reduceIte]
            cases sd.isDepth with
            | true => simp
            | false => cases sd.isHalf <;> cases (outScalar == .float16) <;> simp [hSmp]

private theorem getValF32_len (O : ExtOracle) (t : Option ScalarType) (v : VecVal) :
    (match t with
     | some .float16 => v.map (toF32 O)
     | _ => v).length = v.length := by
  cases t with
  | none => rfl
  | some s => cases s <;> simp [List.length_map]

private theorem getValF16_len (O : ExtOracle) (t : Option ScalarType) (v : VecVal) :
    (match t with
     | some .float32 => v.map (toF16 O)
     | _ => v).length = v.length := by
  cases t with
  | none => rfl
  | some s => cases s <;> simp [List.length_map]

private theorem rdVal_len (O : ExtOracle) (t : Option ScalarType) (v : VecVal) (f16 : Bool) :
    (if f16 then v
     else match t with
       | some .float16 => v.map (toF32 O)
       | _ => v).length = v.length := by
  cases f16 with
  | true => rfl
  | false => exact getValF32_len O t v

theorem evalIrInstNonPhi_val_len (O : ExtOracle) (mm : MathMode) (m : IrModule)
    (env : RuntimeEnv) (hEnv : envWellTyped O m.toCfg env)
    (hInLen : ∀ iid info, m.toCfg.inputs[iid]? = some info → (env.inputVal iid).length = info.ty.lanes)
    (hLaneWf : checkIrLaneWf m = true)
    (idx : Nat) (inst : IrInst) (hGet : m.insts[idx]? = some inst) (hDead : inst.dead = false)
    (st : IrExecState) (hScLen : ∀ sid i, (st.scratches sid i).length = 4)
    (hReadsLen : ∀ r ∈ irInstReads inst.payload,
      ∃ ri, m.insts[r]? = some ri ∧ (st.vals r).length = ri.ty.lanes) :
    match inst.payload with
    | .storeScratch _ _ _ _ | .discard _ | .storeOutput _ _ | .phi _ => True
    | _ => ((evalIrInstNonPhi O mm m.toCfg (fun j => m.insts[j]?.map (·.ty)) env st inst).vals inst.result).length = inst.ty.lanes := by
  have hLnOk := (checkIrLaneWf_at hLaneWf hGet hDead).2
  have hUnfold : ∀ id, (∃ ri, m.insts[id]? = some ri ∧ (st.vals id).length = ri.ty.lanes) →
      ∃ ri, m.insts[id]? = some ri ∧ (st.vals id).length = ri.ty.lanes ∧ irLanes m id = ri.ty.lanes := by
    intro id ⟨ri, hri, hrl⟩
    exact ⟨ri, hri, hrl, by simp [irLanes, hri]⟩
  have hCF := hEnv.2.2.2.2.1
  have hRU := hEnv.1
  have hTC := hEnv.2.2.2.2.2.2.2.1
  have hSmp := hEnv.2.2.2.2.2.2.2.2.2.2.2.2.2.2.1
  have hZ3 : ∀ {α β γ δ : Type} (f : α → β → γ → δ) (xs : List α) (ys : List β) (zs : List γ),
      (zipWith3 f xs ys zs).length = min xs.length (min ys.length zs.length) := by
    intro _ _ _ _ f xs
    induction xs with
    | nil => intro _ _; rfl
    | cons _ _ ih =>
      intro ys zs; cases ys with | nil => rfl | cons _ _ => cases zs with | nil => rfl | cons _ _ =>
        simp only [zipWith3, List.length_cons, ih]; omega
  unfold checkIrInstLaneWf at hLnOk
  unfold evalIrInstNonPhi
  cases hp : inst.payload with
  | storeScratch _ _ _ _ | discard _ | storeOutput _ _ | phi _ => trivial
  | constFloat _ =>
    simp only [hp, beq_iff_eq] at hLnOk ⊢
    cases (inst.ty.scalar == .float16) <;> simp [setVal, hLnOk]
  | constFloat4 _ _ _ _ =>
    simp only [hp, beq_iff_eq] at hLnOk ⊢
    cases (inst.ty.scalar == .float16) <;> simp [setVal, hLnOk]
  | constInt _ | constUInt _ | constBool _ | loadConstBool _
  | loadFunctionConstant _ | extractLane _ _ =>
    simp only [hp, beq_iff_eq] at hLnOk ⊢; simp [setVal, hLnOk]
  | loadConstInt _ =>
    simp only [hp, beq_iff_eq] at hLnOk ⊢; simp [setVal, hLnOk, hCF]
  | loadConstFloat fIdx relOpt =>
    simp only [hp, beq_iff_eq] at hLnOk ⊢
    cases relOpt with
    | none =>
      dsimp only
      cases hrt : (!m.toCfg.hasRuntimeConstWrites) with
      | false => simp [setVal, hCF, hLnOk]
      | true =>
        simp only [↓reduceIte]
        cases hLk : lookupDefFloat m.toCfg.defFloats fIdx with
        | some dv =>
          unfold lookupDefFloat at hLk
          cases hfd : m.toCfg.defFloats.find? (fun e => e.1 == fIdx) with
          | none => simp [hfd] at hLk
          | some _ => simp only [hfd, Option.some.injEq] at hLk; subst hLk; simp [setVal, hLnOk]
        | none => simp [setVal, hCF, hLnOk]
    | some rId =>
      dsimp only
      cases (st.vals rId).getD 0 .vUndef with
      | vI32 _ =>
        dsimp only
        have hOv : ∀ defs eff (b : VecVal), b.length = 4 → (applyDefFloatOverlays defs eff b).length = 4 := by
          intro defs eff
          induction defs with
          | nil => intro b hb; exact hb
          | cons d ds ih =>
            intro b hb
            unfold applyDefFloatOverlays; simp only [List.foldl_cons]
            apply ih; split <;> simp [hb]
        cases hrt : (!m.toCfg.hasRuntimeConstWrites) with
        | true => simp [setVal, hOv _ _ _ (hCF _), hLnOk]
        | false => simp [setVal, hCF, hLnOk]
      | vBool _ | vF32 _ | vF16 _ | vUndef => simp [setVal, hLnOk]
  | loadScratch _ idxId =>
    simp only [hp, beq_iff_eq] at hLnOk ⊢
    cases (st.vals idxId).getD 0 .vUndef with
    | vI32 _ => simp [setVal, hScLen, hLnOk]
    | vBool _ | vF32 _ | vF16 _ | vUndef => simp [setVal, hLnOk]
  | writeMaskMerge _ _ _ =>
    simp only [hp, beq_iff_eq] at hLnOk ⊢; simp [setVal, writeMaskMergeVec, hLnOk]
  | loadVertexStream stream offsetBytes dt _ _ =>
    simp only [hp, beq_iff_eq] at hLnOk ⊢
    simp only [setVal, beq_self_eq_true, ↓reduceIte, hLnOk]
    exact evalVertexStreamDecode_len O mm m.toCfg env stream offsetBytes dt
  | loadInput iid =>
    simp only [hp] at hLnOk ⊢
    simp only [setVal, beq_self_eq_true, ↓reduceIte]
    exact evalIrLoadInput_len O mm m.toCfg env iid inst.ty hInLen hLnOk
  | unaryOp op src =>
    rcases hUnfold src (hReadsLen src (by simp [hp, irInstReads])) with ⟨rs, _, hrl, hil⟩
    simp only [hp, beq_iff_eq] at hLnOk ⊢
    simp only [setVal, beq_self_eq_true, ↓reduceIte, List.length_map]
    by_cases h1 : (op == .castF16ToF32) = true
    · simp only [h1, ↓reduceIte]
      split <;> simp [List.length_map, hrl, ← hil, hLnOk]
    · simp only [h1, Bool.false_eq_true, ↓reduceIte]
      by_cases h2 : (op == .castF32ToF16) = true
      · simp only [h2, ↓reduceIte]
        split <;> simp [List.length_map, hrl, ← hil, hLnOk]
      · simp only [h2, Bool.false_eq_true, ↓reduceIte]
        cases (inst.ty.scalar == .float16)
        · simp only [Bool.false_eq_true, ↓reduceIte]
          split <;> simp [List.length_map, hrl, ← hil, hLnOk]
        · simp only [↓reduceIte, hrl, ← hil, hLnOk]
  | binaryOp op lhs rhs =>
    simp only [hp] at hLnOk ⊢
    cases op with
    | dp2 | dp3 | dp4 =>
      simp only [beq_iff_eq] at hLnOk
      simp [setVal, hLnOk]
    | crs =>
      simp only [beq_iff_eq] at hLnOk
      cases (inst.ty.scalar == .float16) <;> simp [setVal, hLnOk]
    | _ =>
      simp only [Bool.and_eq_true, beq_iff_eq] at hLnOk
      rcases hUnfold lhs (hReadsLen lhs (by simp [hp, irInstReads])) with ⟨rl, _, hll, hil⟩
      rcases hUnfold rhs (hReadsLen rhs (by simp [hp, irInstReads])) with ⟨rr, _, hrrl, hir⟩
      simp only [setVal, beq_self_eq_true, ↓reduceIte, List.length_zipWith]
      split
      · simp [hll, hrrl, ← hil, ← hir, ← hLnOk.1, ← hLnOk.2]
      · split <;> split <;>
          simp [List.length_map, hll, hrrl, ← hil, ← hir, ← hLnOk.1, ← hLnOk.2]
  | ternaryOp op a b c =>
    simp only [hp] at hLnOk ⊢
    cases op with
    | dp2Add =>
      simp only [beq_iff_eq] at hLnOk
      simp [setVal, hLnOk]
    | select =>
      rcases hUnfold a (hReadsLen a (by simp [hp, irInstReads])) with ⟨ra, _, hral, hia⟩
      rcases hUnfold b (hReadsLen b (by simp [hp, irInstReads])) with ⟨rb, _, hrbl, hib⟩
      rcases hUnfold c (hReadsLen c (by simp [hp, irInstReads])) with ⟨rc, _, hrcl, hic⟩
      have hAL : (st.vals a).length = irLanes m a := by rw [hral, hia]
      by_cases h1 : (irLanes m a == 1) = true
      · simp only [h1, ↓reduceIte, Bool.and_eq_true, beq_iff_eq] at hLnOk
        have h1' : ((st.vals a).length == 1) = true := by rw [hAL]; exact h1
        simp only [h1', ↓reduceIte]
        cases (st.vals a).getD 0 .vUndef with
        | vBool bv =>
          cases bv with
          | true =>
            simp only [setVal, beq_self_eq_true, ↓reduceIte]
            cases (inst.ty.scalar == .float16)
            · simp only [Bool.false_eq_true, ↓reduceIte]; split <;> simp [List.length_map, hrbl, ← hib, ← hLnOk.1]
            · simp only [↓reduceIte, hrbl, ← hib, ← hLnOk.1]
          | false =>
            simp only [setVal, beq_self_eq_true, ↓reduceIte]
            cases (inst.ty.scalar == .float16)
            · simp only [Bool.false_eq_true, ↓reduceIte]; split <;> simp [List.length_map, hrcl, ← hic, ← hLnOk.2]
            · simp only [↓reduceIte, hrcl, ← hic, ← hLnOk.2]
        | _ =>
          simp only [setVal, beq_self_eq_true, ↓reduceIte, List.length_replicate]
          cases (inst.ty.scalar == .float16)
          · simp only [Bool.false_eq_true, ↓reduceIte]; split <;> simp [List.length_map, hrbl, ← hib, ← hLnOk.1]
          · simp only [↓reduceIte, hrbl, ← hib, ← hLnOk.1]
      · simp only [h1, Bool.false_eq_true, ↓reduceIte, Bool.and_eq_true, beq_iff_eq] at hLnOk
        have h1' : ((st.vals a).length == 1) = false := by rw [hAL]; exact Bool.eq_false_iff.mpr h1
        simp only [h1', Bool.false_eq_true, ↓reduceIte, setVal, beq_self_eq_true, hZ3]
        cases (inst.ty.scalar == .float16)
        · simp only [Bool.false_eq_true, ↓reduceIte]
          split <;> split <;> simp [List.length_map, hAL, hrbl, hrcl, ← hib, ← hic, ← hLnOk.1.1, ← hLnOk.1.2, ← hLnOk.2]
        · simp only [↓reduceIte, hAL, hrbl, hrcl, ← hib, ← hic, ← hLnOk.1.1, ← hLnOk.1.2, ← hLnOk.2]; simp
    | mad | lrp | cmp | cnd =>
      simp only [Bool.and_eq_true, beq_iff_eq] at hLnOk
      rcases hUnfold a (hReadsLen a (by simp [hp, irInstReads])) with ⟨ra, _, hral, hia⟩
      rcases hUnfold b (hReadsLen b (by simp [hp, irInstReads])) with ⟨rb, _, hrbl, hib⟩
      rcases hUnfold c (hReadsLen c (by simp [hp, irInstReads])) with ⟨rc, _, hrcl, hic⟩
      simp only [setVal, beq_self_eq_true, ↓reduceIte, hZ3]
      cases (inst.ty.scalar == .float16)
      · simp only [Bool.false_eq_true, ↓reduceIte]
        split <;> split <;> split <;>
          simp [List.length_map, hral, hrbl, hrcl, ← hia, ← hib, ← hic, ← hLnOk.1.1, ← hLnOk.1.2, ← hLnOk.2]
      · simp only [↓reduceIte, hral, hrbl, hrcl, ← hia, ← hib, ← hic, ← hLnOk.1.1, ← hLnOk.1.2, ← hLnOk.2]; simp
  | swizzle _ l0 l1 l2 l3 outLanes =>
    simp only [hp, Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at hLnOk ⊢
    have hSwzLen : ∀ (sv : VecVal),
        ((match (if sv.length = 1 then some (List.replicate outLanes (sv.getD 0 .vUndef))
                 else some (([l0, l1, l2, l3].take outLanes).map fun l => sv.getD l .vUndef)) with
          | some v => { st with vals := setVal st.vals inst.result v }
          | none => st).vals inst.result).length = inst.ty.lanes := by
      intro sv
      by_cases h1 : sv.length = 1
      · simp [h1, setVal, hLnOk.1]
      · simp [h1, setVal, hLnOk.1, Nat.min_eq_left hLnOk.2]
    exact hSwzLen _
  | constructVec _ _ _ _ cnt =>
    simp only [hp, Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at hLnOk ⊢
    simp [setVal, List.length_take, hLnOk.1, Nat.min_eq_left hLnOk.2]
  | sampleTex sid kind coord biasOpt ddxOpt ddyOpt proj flip2D =>
    simp only [hp, beq_iff_eq] at hLnOk ⊢
    simp only [setVal, beq_self_eq_true, ↓reduceIte, hLnOk]
    exact evalIrSampleVal_len O mm m.toCfg env hEnv inst.ty.scalar sid kind _ _ _ _ proj flip2D
  | loadRuntimeUniform src field _ =>
    simp only [hp, beq_iff_eq] at hLnOk ⊢
    cases field <;> simp [runtimeUniformFieldLanes, setVal, hRU src _, hLnOk]

theorem evalIrInstNonPhi_vals_ne (O : ExtOracle) (mm : MathMode) (cfg : IrModuleCfg)
    (tyOf : Nat → Option ValueType) (env : RuntimeEnv)
    (st : IrExecState) (inst : IrInst) (id : Nat) (hne : inst.result ≠ id) :
    (evalIrInstNonPhi O mm cfg tyOf env st inst).vals id = st.vals id := by
  cases st; unfold evalIrInstNonPhi; dsimp only
  split
  · split
    · rfl
    · split <;> rfl
  · rfl
  · split <;> rfl
  · rfl
  · split
    · simp [setVal, beq_false_of_ne (Ne.symm hne)]
    · rfl

theorem evalIrInstNonPhi_vals_storeScratch (O : ExtOracle) (mm : MathMode) (cfg : IrModuleCfg)
    (tyOf : Nat → Option ValueType) (env : RuntimeEnv) (st : IrExecState) (inst : IrInst)
    {sid idxId valId mask : Nat} (hp : inst.payload = .storeScratch sid idxId valId mask) :
    (evalIrInstNonPhi O mm cfg tyOf env st inst).vals = st.vals := by
  cases st; unfold evalIrInstNonPhi; simp only [hp]
  cases (mask == 0) with
  | true => rfl
  | false => cases (‹Nat → VecVal› idxId).getD 0 .vUndef <;> rfl

theorem evalIrInstNonPhi_vals_discard (O : ExtOracle) (mm : MathMode) (cfg : IrModuleCfg)
    (tyOf : Nat → Option ValueType) (env : RuntimeEnv) (st : IrExecState) (inst : IrInst)
    {opt : Option Nat} (hp : inst.payload = .discard opt) :
    (evalIrInstNonPhi O mm cfg tyOf env st inst).vals = st.vals := by
  cases st; unfold evalIrInstNonPhi; simp only [hp]
  cases opt with
  | none => rfl
  | some cid => dsimp only; cases scalarBool (‹Nat → VecVal› cid) 0 <;> rfl

theorem evalIrInstNonPhi_vals_storeOutput (O : ExtOracle) (mm : MathMode) (cfg : IrModuleCfg)
    (tyOf : Nat → Option ValueType) (env : RuntimeEnv) (st : IrExecState) (inst : IrInst)
    {oid vid : Nat} (hp : inst.payload = .storeOutput oid vid) :
    (evalIrInstNonPhi O mm cfg tyOf env st inst).vals = st.vals := by
  cases st; unfold evalIrInstNonPhi; simp only [hp]

theorem evalIrBlock_body_len (O : ExtOracle) (mm : MathMode) (m : IrModule)
    (env : RuntimeEnv) (hEnv : envWellTyped O m.toCfg env)
    (hInLen : ∀ iid info, m.toCfg.inputs[iid]? = some info → (env.inputVal iid).length = info.ty.lanes)
    (hTypeWf : checkIrTypeWf m = true) (hLaneWf : checkIrLaneWf m = true)
    (prevBb : Nat) :
    ∀ (body : List Nat) (st : IrExecState) (avail : List Nat),
      (∀ idx ∈ body, !isLivePhiIr m idx = true) →
      checkBodyReadsAvail m body avail = true →
      (∀ id ∈ avail, ∃ i, m.insts[id]? = some i ∧ (st.vals id).length = i.ty.lanes) →
      (∀ sid i, (st.scratches sid i).length = 4) →
      (∀ id ∈ dedupAdd avail (defsOfList m body),
        ∃ i, m.insts[id]? = some i ∧ ((evalIrBlock O mm m env prevBb st body).vals id).length = i.ty.lanes) ∧
      (∀ sid i, ((evalIrBlock O mm m env prevBb st body).scratches sid i).length = 4)
  | [], st, _, _, _, hAv, hSc => ⟨hAv, hSc⟩
  | idx :: rest, st, avail, hNoPhi, hRd, hAv, hSc => by
    have hHeadNP := hNoPhi idx (List.mem_cons_self ..)
    have hRestNP : ∀ y ∈ rest, !isLivePhiIr m y = true := fun y hy => hNoPhi y (List.mem_cons_of_mem _ hy)
    unfold checkBodyReadsAvail at hRd
    cases hGet : m.insts[idx]? with
    | none =>
      simp only [hGet] at hRd
      have hSkip : evalIrInst O mm m env prevBb st idx = st := by simp [evalIrInst, hGet]
      simp only [evalIrBlock, List.foldl_cons, hSkip, defsOfList, List.filterMap_cons, hGet]
      exact evalIrBlock_body_len O mm m env hEnv hInLen hTypeWf hLaneWf prevBb rest st avail hRestNP hRd hAv hSc
    | some inst =>
      cases hd : inst.dead with
      | true =>
        simp only [hGet, hd, ↓reduceIte] at hRd
        have hSkip : evalIrInst O mm m env prevBb st idx = st := by simp [evalIrInst, hGet, hd]
        simp only [evalIrBlock, List.foldl_cons, hSkip, defsOfList, List.filterMap_cons, hGet, hd]
        exact evalIrBlock_body_len O mm m env hEnv hInLen hTypeWf hLaneWf prevBb rest st avail hRestNP hRd hAv hSc
      | false =>
        simp only [hGet, hd, Bool.false_eq_true, ↓reduceIte, Bool.and_eq_true, List.all_eq_true] at hRd
        have hReads : ∀ r ∈ irInstReads inst.payload,
            ∃ ri, m.insts[r]? = some ri ∧ (st.vals r).length = ri.ty.lanes :=
          fun r hr => hAv r (List.contains_iff_mem.mp (hRd.1 r hr))
        have hResEq := (checkIrTypeWf_res hTypeWf hGet hd).1
        have hScNext := evalIrInstNonPhi_sc_len O mm m env hLaneWf idx inst hGet hd st hSc hReads
        have hValNext := evalIrInstNonPhi_val_len O mm m env hEnv hInLen hLaneWf idx inst hGet hd st hSc hReads
        cases hp : inst.payload with
        | phi _ => simp [isLivePhiIr, hGet, hd, hp] at hHeadNP
        | storeScratch sid' idxId valId mask =>
          simp only [hp] at hRd
          have hE : evalIrInst O mm m env prevBb st idx =
              evalIrInstNonPhi O mm m.toCfg (fun j => m.insts[j]?.map (·.ty)) env st inst := by
            simp [evalIrInst, hGet, hd, hp]
          have hValUnch : (evalIrInst O mm m env prevBb st idx).vals = st.vals := by
            rw [hE]; exact evalIrInstNonPhi_vals_storeScratch O mm m.toCfg _ env st inst hp
          simp only [evalIrBlock, List.foldl_cons, defsOfList, List.filterMap_cons, hGet, hd, hp]
          exact evalIrBlock_body_len O mm m env hEnv hInLen hTypeWf hLaneWf prevBb rest _ avail hRestNP hRd.2
            (fun id hid => by rw [hValUnch]; exact hAv id hid) (by rw [hE]; exact hScNext)
        | discard opt =>
          simp only [hp] at hRd
          have hE : evalIrInst O mm m env prevBb st idx =
              evalIrInstNonPhi O mm m.toCfg (fun j => m.insts[j]?.map (·.ty)) env st inst := by
            simp [evalIrInst, hGet, hd, hp]
          have hValUnch : (evalIrInst O mm m env prevBb st idx).vals = st.vals := by
            rw [hE]; exact evalIrInstNonPhi_vals_discard O mm m.toCfg _ env st inst hp
          simp only [evalIrBlock, List.foldl_cons, defsOfList, List.filterMap_cons, hGet, hd, hp]
          exact evalIrBlock_body_len O mm m env hEnv hInLen hTypeWf hLaneWf prevBb rest _ avail hRestNP hRd.2
            (fun id hid => by rw [hValUnch]; exact hAv id hid) (by rw [hE]; exact hScNext)
        | storeOutput oid vid =>
          simp only [hp] at hRd
          have hE : evalIrInst O mm m env prevBb st idx =
              evalIrInstNonPhi O mm m.toCfg (fun j => m.insts[j]?.map (·.ty)) env st inst := by
            simp [evalIrInst, hGet, hd, hp]
          have hValUnch : (evalIrInst O mm m env prevBb st idx).vals = st.vals := by
            rw [hE]; exact evalIrInstNonPhi_vals_storeOutput O mm m.toCfg _ env st inst hp
          simp only [evalIrBlock, List.foldl_cons, defsOfList, List.filterMap_cons, hGet, hd, hp]
          exact evalIrBlock_body_len O mm m env hEnv hInLen hTypeWf hLaneWf prevBb rest _ avail hRestNP hRd.2
            (fun id hid => by rw [hValUnch]; exact hAv id hid) (by rw [hE]; exact hScNext)
        | _ =>
          simp only [hp] at hRd
          have hE : evalIrInst O mm m env prevBb st idx =
              evalIrInstNonPhi O mm m.toCfg (fun j => m.insts[j]?.map (·.ty)) env st inst := by
            simp [evalIrInst, hGet, hd, hp]
          let avail1 := if avail.contains inst.result then avail else inst.result :: avail
          have hAv1 : ∀ id ∈ avail1, ∃ i, m.insts[id]? = some i ∧
              ((evalIrInst O mm m env prevBb st idx).vals id).length = i.ty.lanes := by
            intro id hid
            by_cases heq : id = inst.result
            · subst heq; refine ⟨inst, by rwa [hResEq], ?_⟩; rw [hE]; simpa [hp] using hValNext
            · have hInOld : id ∈ avail := by
                dsimp only [avail1] at hid; split at hid
                · exact hid
                · exact (List.mem_cons.mp hid).resolve_left heq
              have hKeep : (evalIrInst O mm m env prevBb st idx).vals id = st.vals id := by
                rw [hE]; exact evalIrInstNonPhi_vals_ne O mm m.toCfg _ env st inst id (Ne.symm heq)
              rw [hKeep]; exact hAv id hInOld
          have hDefEq : dedupAdd avail (defsOfList m (idx :: rest)) = dedupAdd avail1 (defsOfList m rest) := by
            simp [defsOfList, hGet, hd, hp, dedupAdd, avail1]
          rw [hDefEq]; simp only [evalIrBlock, List.foldl_cons]
          exact evalIrBlock_body_len O mm m env hEnv hInLen hTypeWf hLaneWf prevBb rest _ avail1 hRestNP hRd.2 hAv1
            (by rw [hE]; exact hScNext)

theorem evalIrInstNonPhi_non_ret_no_out (O : ExtOracle) (mm : MathMode) (cfg : IrModuleCfg)
    (tyOf : Nat → Option ValueType) (env : RuntimeEnv) (st : IrExecState) (inst : IrInst)
    (hNoOut : match inst.payload with | .storeOutput _ _ => false | _ => true = true) :
    (evalIrInstNonPhi O mm cfg tyOf env st inst).outputs = st.outputs := by
  cases st with
  | mk vals sc outs disc =>
    cases inst with
    | mk res ty dead pay =>
      unfold evalIrInstNonPhi
      dsimp only at hNoOut ⊢
      split
      · rename_i _ _ _ mask
        cases (mask == 0) with
        | true => rfl
        | false => cases (vals _).getD 0 .vUndef <;> rfl
      · rfl
      · rename_i cid; cases scalarBool (vals cid) 0 <;> rfl
      · cases hNoOut
      · split <;> rfl

theorem evalIrBlock_non_ret_no_out (O : ExtOracle) (mm : MathMode) (m : IrModule)
    (env : RuntimeEnv) (prevBb : Nat) :
    ∀ (xs : List Nat) (st : IrExecState),
      (∀ idx ∈ xs, match m.insts[idx]? with
        | some inst => if inst.dead then true else match inst.payload with | .storeOutput _ _ => false | _ => true
        | none => true) →
      (evalIrBlock O mm m env prevBb st xs).outputs = st.outputs
  | [], _, _ => rfl
  | idx :: rest, st, hNoOut => by
    have h1 := hNoOut idx (List.mem_cons_self ..)
    have hStep : (evalIrInst O mm m env prevBb st idx).outputs = st.outputs := by
      unfold evalIrInst
      cases hgi : m.insts[idx]? with
      | none => rfl
      | some inst =>
        simp only [hgi] at h1
        cases hd : inst.dead with
        | true => simp [hd]
        | false =>
          simp only [hd, Bool.false_eq_true, ↓reduceIte] at h1 ⊢
          have hEq := evalIrInstNonPhi_non_ret_no_out O mm m.toCfg (fun j => m.insts[j]?.map (·.ty)) env st inst
          generalize evalIrInstNonPhi O mm m.toCfg (fun j => m.insts[j]?.map (·.ty)) env st inst = r at hEq ⊢
          cases hp : inst.payload with
          | phi inc =>
            dsimp only
            cases inc.find? (fun e => e.1 == prevBb) <;> rfl
          | storeOutput _ _ => simp [hp] at h1
          | _ => exact hEq (by simp [hp])
    simp only [evalIrBlock, List.foldl_cons]
    exact (evalIrBlock_non_ret_no_out O mm m env prevBb rest _ (fun y hy => hNoOut y (List.mem_cons_of_mem _ hy))).trans hStep

private theorem symExecIrInst_vals_shape (mm : MathMode) (m : IrModule) (symSt : SymIrState)
    (idx : Nat) (hNP : !isLivePhiIr m idx = true) (hOk : (symExecIrInst mm m symSt idx).ok = true) :
    match m.insts[idx]? with
    | none => (symExecIrInst mm m symSt idx).vals = symSt.vals
    | some inst =>
      if inst.dead then (symExecIrInst mm m symSt idx).vals = symSt.vals
      else match inst.payload with
        | .storeScratch _ _ _ _ | .discard _ | .storeOutput _ _ =>
          (symExecIrInst mm m symSt idx).vals = symSt.vals
        | .phi _ => False
        | _ => ∃ v, (symExecIrInst mm m symSt idx).vals = symIrSet symSt.vals inst.result v := by
  unfold symExecIrInst at hOk ⊢
  cases hso : symSt.ok with
  | false => simp [hso] at hOk
  | true =>
    simp only [hso, Bool.not_true, Bool.false_eq_true, ↓reduceIte] at hOk ⊢
    cases hgi : m.insts[idx]? with
    | none => rfl
    | some inst =>
      simp only [hgi] at hOk
      cases inst with
      | mk res ty dead pay =>
        cases dead with
        | true => simp
        | false =>
          simp only [Bool.false_eq_true, ↓reduceIte] at hOk ⊢
          have hBindGuard : ∀ (b : Bool) (v : SymV),
              (if b = true then { symSt with vals := symIrSet symSt.vals res v, ok := true }
               else { symSt with ok := false }).ok = true →
              ∃ v', (if b = true then { symSt with vals := symIrSet symSt.vals res v, ok := true }
                     else { symSt with ok := false }).vals =
                symIrSet symSt.vals res v' := by
            intro b v h; cases b with | true => exact ⟨v, rfl⟩ | false => cases h
          have hStoreGuard : ∀ (b : Bool) (w : ScratchWrite),
              (if b = true then { symSt with ok := false }
               else { symSt with scratchLog := w :: symSt.scratchLog, ok := true }).ok = true →
              (if b = true then { symSt with ok := false }
               else { symSt with scratchLog := w :: symSt.scratchLog, ok := true }).vals = symSt.vals := by
            intro b w h; cases b with | true => cases h | false => rfl
          cases pay with
          | phi _ => simp [isLivePhiIr, hgi] at hNP
          | storeScratch _ idxId valId mask =>
            dsimp only at hOk ⊢
            by_cases hm : (mask == 0) = true
            · simp only [hm, ↓reduceIte]
            · have hmf := Bool.eq_false_iff.mpr hm
              simp only [hmf, Bool.false_eq_true, ↓reduceIte] at hOk ⊢
              cases hI : symIrLookup symSt.vals idxId with
              | none => simp only [hI] at hOk; exact Bool.noConfusion hOk
              | some _ =>
                cases hV : symIrLookup symSt.vals valId with
                | none => simp only [hI, hV, Option.map_none] at hOk; exact Bool.noConfusion hOk
                | some _ =>
                  simp only [hI, hV, Option.map_some] at hOk ⊢
                  exact hStoreGuard _ _ hOk
          | discard opt =>
            dsimp only at hOk ⊢
            cases opt with
            | none => rfl
            | some _ => cases hOk
          | storeOutput _ _ =>
            dsimp only at hOk ⊢
            split at hOk
            · rfl
            · exact Bool.noConfusion hOk
          | constFloat _ | constFloat4 _ _ _ _ =>
            dsimp only at hOk ⊢; cases (ty.scalar == .float16) <;> exact ⟨_, rfl⟩
          | constInt _ | constUInt _ | constBool _
          | loadInput _ | loadConstBool _ | loadRuntimeUniform _ _ _
          | loadFunctionConstant _ | loadVertexStream _ _ _ _ _ => exact ⟨_, rfl⟩
          | loadConstFloat idx' relOpt =>
            dsimp only at hOk ⊢
            cases relOpt with
            | none =>
              by_cases hrt : (!m.toCfg.hasRuntimeConstWrites) = true
              · simp only [hrt, ↓reduceIte] at hOk ⊢
                cases hLk : lookupDefFloat m.toCfg.defFloats idx' with
                | some _ => exact ⟨_, rfl⟩
                | none =>
                  simp only [hLk] at hOk
                  dsimp only at hOk ⊢
                  by_cases hc : (if m.toCfg.useDirectBanks then min idx' m.toCfg.maxConstIdx else idx') < 4294967296
                  · simp only [hc, ↓reduceIte]; exact ⟨_, rfl⟩
                  · simp only [hc, ↓reduceIte] at hOk; exact Bool.noConfusion hOk
              · simp only [hrt, Bool.false_eq_true, ↓reduceIte] at hOk ⊢
                by_cases hc : idx' < 4294967296
                · simp only [hc, ↓reduceIte]; exact ⟨_, rfl⟩
                · simp only [hc, ↓reduceIte] at hOk; exact Bool.noConfusion hOk
            | some rId =>
              dsimp only at hOk ⊢
              cases hR : symIrLookup symSt.vals rId with
              | some _ => exact ⟨_, rfl⟩
              | none => simp only [hR] at hOk; exact Bool.noConfusion hOk
          | loadConstInt idx' =>
            dsimp only at hOk ⊢
            by_cases hc : (if m.toCfg.useCompactInt then 0 else if m.toCfg.isVs then 256 else 224) + idx' < 4294967296
            · simp only [hc, ↓reduceIte]; exact ⟨_, rfl⟩
            · simp only [hc, ↓reduceIte] at hOk; exact Bool.noConfusion hOk
          | loadScratch _ idxId =>
            dsimp only at hOk ⊢
            cases hR : symIrLookup symSt.vals idxId with
            | some _ => exact ⟨_, rfl⟩
            | none => simp only [hR] at hOk; exact Bool.noConfusion hOk
          | unaryOp op src =>
            dsimp only at hOk ⊢
            split at *
            · exact ⟨_, rfl⟩
            · exact Bool.noConfusion hOk
          | binaryOp op lhs rhs =>
            dsimp only at hOk ⊢
            split at *
            · cases op <;> exact ⟨_, rfl⟩
            · exact Bool.noConfusion hOk
          | ternaryOp op aId bId cId =>
            dsimp only at hOk ⊢
            cases hF : (ty.scalar == .float16) <;> simp only [hF, Bool.false_eq_true, ↓reduceIte] at hOk ⊢
            all_goals
              cases op with
              | dp2Add =>
                cases hA : symIrLookup symSt.vals aId <;>
                  cases hB : symIrLookup symSt.vals bId <;>
                  cases hC : symIrLookup symSt.vals cId <;>
                  simp only [hA, hB, hC, Option.map_none, Option.map_some] at hOk ⊢
                all_goals first | exact ⟨_, rfl⟩ | exact Bool.noConfusion hOk
              | select =>
                cases hA : symIrLookup symSt.vals aId <;>
                  cases hB : symIrLookup symSt.vals bId <;>
                  cases hC : symIrLookup symSt.vals cId <;>
                  simp only [hA, hB, hC, Option.map_none, Option.map_some] at hOk ⊢
                all_goals
                  first
                  | exact Bool.noConfusion hOk
                  | (rename_i cond _ _
                     by_cases h1 : (cond.length == 1) = true
                     · simp only [h1, ↓reduceIte] at hOk ⊢; exact hBindGuard _ _ hOk
                     · simp only [Bool.eq_false_iff.mpr h1, Bool.false_eq_true, ↓reduceIte]
                       exact ⟨_, rfl⟩)
              | mad | lrp | cmp | cnd =>
                cases hA : symIrLookup symSt.vals aId <;>
                  cases hB : symIrLookup symSt.vals bId <;>
                  cases hC : symIrLookup symSt.vals cId <;>
                  simp only [hA, hB, hC, Option.map_none, Option.map_some] at hOk ⊢
                all_goals first | exact ⟨_, rfl⟩ | exact Bool.noConfusion hOk
          | swizzle src _ _ _ _ _ =>
            dsimp only at hOk ⊢
            cases hF : (ty.scalar == .float16) <;> simp only [hF, Bool.false_eq_true, ↓reduceIte] at hOk ⊢
            all_goals
              revert hOk; split <;> intro hOk
              · rename_i sv _
                cases (sv.length == 1) <;> exact ⟨_, rfl⟩
              · exact Bool.noConfusion hOk
          | extractLane src _ =>
            dsimp only at hOk ⊢
            cases hF : (ty.scalar == .float16) <;> simp only [hF, Bool.false_eq_true, ↓reduceIte] at hOk ⊢
            all_goals
              revert hOk; split <;> intro hOk
              · exact ⟨_, rfl⟩
              · exact Bool.noConfusion hOk
          | constructVec _ _ _ _ _ =>
            dsimp only at hOk ⊢
            cases hF : (ty.scalar == .float16) <;> simp only [hF, Bool.false_eq_true, ↓reduceIte] at hOk ⊢
            all_goals
              revert hOk; split <;> intro hOk
              · exact ⟨_, rfl⟩
              · exact Bool.noConfusion hOk
          | writeMaskMerge baseId valId _ =>
            dsimp only at hOk ⊢
            cases hF : (ty.scalar == .float16) <;> simp only [hF, Bool.false_eq_true, ↓reduceIte] at hOk ⊢
            all_goals
              revert hOk; split <;> intro hOk
              · exact ⟨_, rfl⟩
              · exact Bool.noConfusion hOk
          | sampleTex sid kind coordId biasOpt ddxOpt ddyOpt _ _ =>
            dsimp only at hOk ⊢
            cases hC : symIrLookup symSt.vals coordId with
            | none => simp only [hC, Option.map_none] at hOk; exact Bool.noConfusion hOk
            | some _ =>
              simp only [hC, Option.map_some] at hOk ⊢
              cases biasOpt with
              | none =>
                dsimp only at hOk ⊢
                cases ddxOpt with
                | none =>
                  dsimp only at hOk ⊢
                  cases ddyOpt with
                  | none => dsimp only at hOk ⊢; exact hBindGuard _ _ hOk
                  | some dyId =>
                    cases hDy : symIrLookup symSt.vals dyId with
                    | none => simp only [hDy, Option.map_none] at hOk; exact Bool.noConfusion hOk
                    | some _ => simp only [hDy, Option.map_some] at hOk ⊢; exact hBindGuard _ _ hOk
                | some dxId =>
                  cases hDx : symIrLookup symSt.vals dxId with
                  | none => simp only [hDx, Option.map_none] at hOk; exact Bool.noConfusion hOk
                  | some _ =>
                    simp only [hDx, Option.map_some] at hOk ⊢
                    cases ddyOpt with
                    | none => dsimp only at hOk ⊢; exact hBindGuard _ _ hOk
                    | some dyId =>
                      cases hDy : symIrLookup symSt.vals dyId with
                      | none => simp only [hDy, Option.map_none] at hOk; exact Bool.noConfusion hOk
                      | some _ => simp only [hDy, Option.map_some] at hOk ⊢; exact hBindGuard _ _ hOk
              | some bId =>
                cases hB : symIrLookup symSt.vals bId with
                | none => simp only [hB, Option.map_none] at hOk; exact Bool.noConfusion hOk
                | some _ =>
                  simp only [hB, Option.map_some] at hOk ⊢
                  cases ddxOpt with
                  | none =>
                    dsimp only at hOk ⊢
                    cases ddyOpt with
                    | none => dsimp only at hOk ⊢; exact hBindGuard _ _ hOk
                    | some dyId =>
                      cases hDy : symIrLookup symSt.vals dyId with
                      | none => simp only [hDy, Option.map_none] at hOk; exact Bool.noConfusion hOk
                      | some _ => simp only [hDy, Option.map_some] at hOk ⊢; exact hBindGuard _ _ hOk
                  | some dxId =>
                    cases hDx : symIrLookup symSt.vals dxId with
                    | none => simp only [hDx, Option.map_none] at hOk; exact Bool.noConfusion hOk
                    | some _ =>
                      simp only [hDx, Option.map_some] at hOk ⊢
                      cases ddyOpt with
                      | none => dsimp only at hOk ⊢; exact hBindGuard _ _ hOk
                      | some dyId =>
                        cases hDy : symIrLookup symSt.vals dyId with
                        | none => simp only [hDy, Option.map_none] at hOk; exact Bool.noConfusion hOk
                        | some _ => simp only [hDy, Option.map_some] at hOk ⊢; exact hBindGuard _ _ hOk

theorem symExecIrInst_vals_unchanged_of_lookup_none (O : ExtOracle) (mm : MathMode) (m : IrModule)
    (env : RuntimeEnv) (prevBb : Nat) (symSt : SymIrState) (irSt : IrExecState)
    (idx id : Nat)
    (hNP : !isLivePhiIr m idx = true)
    (hOk : (symExecIrInst mm m symSt idx).ok = true)
    (hNone : symIrLookup (symExecIrInst mm m symSt idx).vals id = none) :
    symIrLookup symSt.vals id = none ∧
      (evalIrInst O mm m env prevBb irSt idx).vals id = irSt.vals id := by
  have hShape := symExecIrInst_vals_shape mm m symSt idx hNP hOk
  cases hgi : m.insts[idx]? with
  | none =>
    simp only [hgi] at hShape
    exact ⟨hShape ▸ hNone, by simp [evalIrInst, hgi]⟩
  | some inst =>
    simp only [hgi] at hShape
    cases hd : inst.dead with
    | true =>
      simp only [hd, ↓reduceIte] at hShape
      exact ⟨hShape ▸ hNone, by simp [evalIrInst, hgi, hd]⟩
    | false =>
      simp only [hd, Bool.false_eq_true, ↓reduceIte] at hShape
      have hIrVal : (evalIrInst O mm m env prevBb irSt idx).vals id =
          (evalIrInstNonPhi O mm m.toCfg (fun j => m.insts[j]?.map (·.ty)) env irSt inst).vals id := by
        unfold evalIrInst; simp only [hgi, hd, Bool.false_eq_true, ↓reduceIte]
        cases hp : inst.payload with
        | phi _ => simp [isLivePhiIr, hgi, hd, hp] at hNP
        | _ => rfl
      rw [hIrVal]
      cases hp : inst.payload with
      | phi _ => simp [hp] at hShape
      | storeScratch _ _ _ _ =>
        simp only [hp] at hShape
        exact ⟨hShape ▸ hNone, congrFun (evalIrInstNonPhi_vals_storeScratch O mm m.toCfg _ env irSt inst hp) id⟩
      | discard _ =>
        simp only [hp] at hShape
        exact ⟨hShape ▸ hNone, congrFun (evalIrInstNonPhi_vals_discard O mm m.toCfg _ env irSt inst hp) id⟩
      | storeOutput _ _ =>
        simp only [hp] at hShape
        exact ⟨hShape ▸ hNone, congrFun (evalIrInstNonPhi_vals_storeOutput O mm m.toCfg _ env irSt inst hp) id⟩
      | _ =>
        simp only [hp] at hShape
        rcases hShape with ⟨v, hv⟩
        rw [hv] at hNone
        have hne : inst.result ≠ id := fun heq => by
          subst heq; rw [symIrLookup_set_self] at hNone; cases hNone
        rw [symIrLookup_set_ne symSt.vals inst.result id v (Ne.symm hne)] at hNone
        exact ⟨hNone, evalIrInstNonPhi_vals_ne O mm m.toCfg _ env irSt inst id hne⟩

theorem evalIrBlock_vals_unchanged_of_sym_none (O : ExtOracle) (mm : MathMode) (m : IrModule)
    (env : RuntimeEnv) (prevBb : Nat) :
    ∀ (body : List Nat) (symSt : SymIrState) (irSt : IrExecState) (id : Nat),
      (∀ idx ∈ body, !isLivePhiIr m idx = true) →
      (body.foldl (symExecIrInst mm m) symSt).ok = true →
      symIrLookup (body.foldl (symExecIrInst mm m) symSt).vals id = none →
      symIrLookup symSt.vals id = none ∧
        (evalIrBlock O mm m env prevBb irSt body).vals id = irSt.vals id
  | [], _, _, _, _, _, hNone => ⟨hNone, rfl⟩
  | idx :: rest, symSt, irSt, id, hNP, hOk, hNone => by
    simp only [List.foldl_cons] at hOk hNone
    have hStepOk : (symExecIrInst mm m symSt idx).ok = true := by
      cases h : (symExecIrInst mm m symSt idx).ok with
      | true => rfl
      | false =>
        have hStick : ∀ (ys : List Nat) (s : SymIrState), s.ok = false →
            (ys.foldl (symExecIrInst mm m) s).ok = false := by
          intro ys; induction ys with
          | nil => intro _ hs; exact hs
          | cons _ yr ihy => intro s hs; simp only [List.foldl_cons]; apply ihy; simp [symExecIrInst, hs]
        rw [hStick rest _ h] at hOk; cases hOk
    have ⟨hMidNone, hIrTail⟩ := evalIrBlock_vals_unchanged_of_sym_none O mm m env prevBb
      rest (symExecIrInst mm m symSt idx) (evalIrInst O mm m env prevBb irSt idx) id
      (fun y hy => hNP y (List.mem_cons_of_mem _ hy)) hOk hNone
    have ⟨hStartNone, hIrHead⟩ := symExecIrInst_vals_unchanged_of_lookup_none O mm m env prevBb
      symSt irSt idx id (hNP idx (List.mem_cons_self ..)) hStepOk hMidNone
    exact ⟨hStartNone, by unfold evalIrBlock; simp only [List.foldl_cons]; exact hIrTail.trans hIrHead⟩

end Dxmt9AirValidator
