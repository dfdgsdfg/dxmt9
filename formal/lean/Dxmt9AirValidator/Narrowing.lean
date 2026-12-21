import Dxmt9AirValidator.Oracle
import Dxmt9AirValidator.IrLang

/-!
# Certified AIR Validator — Demanded-Lane Vector Narrowing (`F-SHADER-3.3`)

Proves exact compact-index bounds, injectivity, packing refinement, and
lane-wise/vector-plumbing narrowing soundness for `effectiveLaneMask` /
`compactLaneIndex` in `src/dxmt9/shader/dxmt9_shader_air_ops.cpp`.
-/

namespace Dxmt9AirValidator

def maskBit (m : Fin 16) (lane : Fin 4) : Bool :=
  ((m.val >>> lane.val) &&& 1) != 0

def maskBitNat (m lane : Nat) : Bool :=
  ((m >>> lane) &&& 1) != 0

def laneCountForMask (m : Nat) : Nat :=
  (if maskBitNat m 0 then 1 else 0) +
  (if maskBitNat m 1 then 1 else 0) +
  (if maskBitNat m 2 then 1 else 0) +
  (if maskBitNat m 3 then 1 else 0)

/-- Exact mirror of `AirEmitState::compactLaneIndex(mask, origLane)`. -/
def compactLaneIndex (m origLane : Nat) : Nat :=
  let below := (m &&& 0xf) &&& ((1 <<< (origLane &&& 3)) - 1)
  (if maskBitNat below 0 then 1 else 0) +
  (if maskBitNat below 1 then 1 else 0) +
  (if maskBitNat below 2 then 1 else 0) +
  (if maskBitNat below 3 then 1 else 0)

/-- Packs the active lanes of a 4-lane vector in ascending lane order. -/
def packLanes {α : Type} (m : Nat) (v : List α) : List α :=
  ((List.range 4).filter (fun c => maskBitNat m c)).filterMap (fun c => v[c]?)

/-- Refinement relation between a full 4-lane IR value and a narrowed AIR value. -/
def narrowRefines (m : Nat) (full compact : VecVal) : Prop :=
  compact = packLanes m full

/-- **F-SHADER-3.3 (1)**: `compactLaneIndex` is strictly in bounds `[0, popcount(m))`
    for every active lane across all 16 masks and all 4 lanes. -/
theorem compactLaneIndex_lt_count (m : Fin 16) (lane : Fin 4) :
    maskBit m lane = true →
    compactLaneIndex m.val lane.val < laneCountForMask m.val := by
  revert m lane
  decide

/-- **F-SHADER-3.3 (2)**: `compactLaneIndex` is strictly monotone (hence injective)
    on active lanes for every 4-bit mask `m`. -/
theorem compactLaneIndex_strict_mono (m : Fin 16) (i j : Fin 4) :
    maskBit m i = true → maskBit m j = true → i.val < j.val →
    compactLaneIndex m.val i.val < compactLaneIndex m.val j.val := by
  revert m i j
  decide

/-- **F-SHADER-3.3 (3)**: Packing a 4-element vector produces length `laneCountForMask m`. -/
theorem packLanes_length {α : Type} (m : Fin 16) (v : List α) (hlen : v.length = 4) :
    (packLanes m.val v).length = laneCountForMask m.val := by
  have haux : ∀ idxs : List Nat, (∀ c ∈ idxs, c < 4) →
      (idxs.filterMap (fun c => v[c]?)).length = idxs.length := by
    intro idxs hlt
    induction idxs with
    | nil => rfl
    | cons c cs ih =>
      have hc : c < 4 := hlt c (by simp)
      have hcs : ∀ x ∈ cs, x < 4 := fun x hx => hlt x (by simp [hx])
      simp only [List.filterMap_cons, List.getElem?_eq_getElem (by omega : c < v.length),
                 List.length_cons]
      rw [ih hcs]
  have hcnt : ∀ k : Fin 16,
      ((List.range 4).filter (fun c => maskBitNat k.val c)).length = laneCountForMask k.val := by
    decide
  unfold packLanes
  rw [haux _ (fun c hc => (List.mem_range.mp (List.mem_filter.mp hc).1))]
  exact hcnt m

/-- **F-SHADER-3.3 (4)**: Indexing the packed vector at `compactLaneIndex m k`
    recovers the exact original lane `k` for every active lane `k`. -/
theorem packLanes_get_compact {α : Type} (m : Fin 16) (v : List α) (hlen : v.length = 4)
    (k : Fin 4) (hbit : maskBit m k = true) :
    (packLanes m.val v)[compactLaneIndex m.val k.val]? = v[k.val]? := by
  have haux : ∀ (idxs : List Nat) (pos : Nat) (tgt : Nat),
      (∀ c ∈ idxs, c < 4) → idxs[pos]? = some tgt →
      (idxs.filterMap (fun c => v[c]?))[pos]? = v[tgt]? := by
    intro idxs
    induction idxs with
    | nil => intro _ _ _ h; simp at h
    | cons c cs ih =>
      intro pos tgt hlt hget
      have hc : c < 4 := hlt c (by simp)
      have hcs : ∀ x ∈ cs, x < 4 := fun x hx => hlt x (by simp [hx])
      simp only [List.filterMap_cons, List.getElem?_eq_getElem (by omega : c < v.length)]
      cases pos with
      | zero =>
        simp only [List.getElem?_cons_zero, Option.some.injEq] at hget
        subst hget
        simp [List.getElem?_eq_getElem (by omega : c < v.length)]
      | succ p =>
        simp only [List.getElem?_cons_succ] at hget ⊢
        exact ih p tgt hcs hget
  have hcases : ∀ (m : Fin 16) (k : Fin 4), maskBit m k = true →
      ((List.range 4).filter (fun c => maskBitNat m.val c))[compactLaneIndex m.val k.val]? =
        some k.val := by
    decide
  unfold packLanes
  exact haux _ (compactLaneIndex m.val k.val) k.val
    (fun c hc => List.mem_range.mp (List.mem_filter.mp hc).1)
    (hcases m k hbit)

/-- **F-SHADER-3.3 (5)**: Lane-wise unary ops commute with `packLanes`. -/
theorem narrow_lane_unary_sound {α β : Type} (f : α → β) (m : Nat) (v : List α) :
    (packLanes m v).map f = packLanes m (v.map f) := by
  unfold packLanes
  induction ((List.range 4).filter (fun c => maskBitNat m c)) with
  | nil => rfl
  | cons c cs ih =>
    simp only [List.filterMap_cons, List.getElem?_map]
    cases hv : v[c]? with
    | none => simp [ih]
    | some x => simp [ih]

/-- **F-SHADER-3.3 (6)**: Lane-wise binary ops commute with `packLanes`. -/
theorem narrow_lane_binary_sound {α β γ : Type} (f : α → β → γ)
    (m : Nat) (a : List α) (b : List β) (ha : a.length = 4) (hb : b.length = 4) :
    List.zipWith f (packLanes m a) (packLanes m b) = packLanes m (List.zipWith f a b) := by
  unfold packLanes
  have hsub : ∀ idxs : List Nat, (∀ c ∈ idxs, c < 4) →
      List.zipWith f (idxs.filterMap (fun c => a[c]?)) (idxs.filterMap (fun c => b[c]?)) =
      idxs.filterMap (fun c => (List.zipWith f a b)[c]?) := by
    intro idxs hlt
    induction idxs with
    | nil => rfl
    | cons c cs ih =>
      have hc : c < 4 := hlt c (by simp)
      have hcs : ∀ x ∈ cs, x < 4 := fun x hx => hlt x (by simp [hx])
      have hca : c < a.length := by omega
      have hcb : c < b.length := by omega
      have hcab : c < (List.zipWith f a b).length := by
        rw [List.length_zipWith, ha, hb]; omega
      simp only [List.filterMap_cons, List.getElem?_eq_getElem hca,
                 List.getElem?_eq_getElem hcb, List.getElem?_eq_getElem hcab,
                 List.zipWith_cons_cons, List.getElem_zipWith]
      rw [ih hcs]
  apply hsub
  intro c hc
  rw [List.mem_filter] at hc
  rw [List.mem_range] at hc
  exact hc.1

/-- **F-SHADER-3.3 (7)**: Re-packing a subset mask `want ⊆ src` via `compactLaneIndex`
    recovers `packLanes want full` identically (`getValForMask` soundness). -/
theorem narrow_getValForMask_sound {α : Type} (src want : Fin 16)
    (hsub : (want.val &&& src.val) = want.val)
    (v : List α) (hlen : v.length = 4) :
    let packed := packLanes src.val v
    ((List.range 4).filter (fun c => maskBitNat want.val c)).filterMap
      (fun c => packed[compactLaneIndex src.val c]?) =
    packLanes want.val v := by
  have hbitSub : ∀ (s w : Fin 16) (k : Fin 4),
      (w.val &&& s.val) = w.val → maskBit w k = true → maskBit s k = true := by
    decide
  have haux : ∀ idxs : List Nat,
      (∀ c ∈ idxs, ∃ hc : c < 4, maskBitNat want.val c = true) →
      idxs.filterMap (fun c => (packLanes src.val v)[compactLaneIndex src.val c]?) =
      idxs.filterMap (fun c => v[c]?) := by
    intro idxs hmem
    induction idxs with
    | nil => rfl
    | cons c cs ih =>
      obtain ⟨hc, hcw⟩ := hmem c (by simp)
      have hcs : ∀ x ∈ cs, ∃ hx : x < 4, maskBitNat want.val x = true :=
        fun x hx => hmem x (by simp [hx])
      have hcsBit : maskBit src ⟨c, hc⟩ = true := hbitSub src want ⟨c, hc⟩ hsub hcw
      have hget := packLanes_get_compact src v hlen ⟨c, hc⟩ hcsBit
      simp only [List.filterMap_cons, hget, ih hcs]
  unfold packLanes
  apply haux
  intro c hc
  rw [List.mem_filter, List.mem_range] at hc
  exact ⟨hc.1, hc.2⟩

/-- **F-SHADER-3.3 (7b)**: Lane-wise ternary ops commute with `packLanes`. -/
theorem narrow_lane_ternary_sound {α β γ δ : Type} (f : α → β → γ → δ)
    (m : Nat) (a : List α) (b : List β) (c : List γ)
    (ha : a.length = 4) (hb : b.length = 4) (hc : c.length = 4) :
    zipWith3 f (packLanes m a) (packLanes m b) (packLanes m c) =
      packLanes m (zipWith3 f a b c) := by
  have hlen3 : (zipWith3 f a b c).length = 4 := by
    cases a with | nil => cases ha | cons _ a => cases a with | nil => cases ha | cons _ a =>
    cases a with | nil => cases ha | cons _ a => cases a with | nil => cases ha | cons _ a =>
    cases a with | cons _ _ => cases ha | nil =>
    cases b with | nil => cases hb | cons _ b => cases b with | nil => cases hb | cons _ b =>
    cases b with | nil => cases hb | cons _ b => cases b with | nil => cases hb | cons _ b =>
    cases b with | cons _ _ => cases hb | nil =>
    cases c with | nil => cases hc | cons _ c => cases c with | nil => cases hc | cons _ c =>
    cases c with | nil => cases hc | cons _ c => cases c with | nil => cases hc | cons _ c =>
    cases c with | cons _ _ => cases hc | nil => rfl
  have haux : ∀ idxs : List Nat, (∀ k ∈ idxs, k < 4) →
      zipWith3 f (idxs.filterMap (fun k => a[k]?)) (idxs.filterMap (fun k => b[k]?))
                 (idxs.filterMap (fun k => c[k]?)) =
      idxs.filterMap (fun k => (zipWith3 f a b c)[k]?) := by
    intro idxs hlt
    induction idxs with
    | nil => rfl
    | cons k ks ih =>
      have hk := hlt k (by simp)
      have hks : ∀ x ∈ ks, x < 4 := fun x hx => hlt x (by simp [hx])
      have hget3 : (zipWith3 f a b c)[k]? = some (f a[k] b[k] c[k]) := by
        cases a with | nil => cases ha | cons _ a => cases a with | nil => cases ha | cons _ a =>
        cases a with | nil => cases ha | cons _ a => cases a with | nil => cases ha | cons _ a =>
        cases a with | cons _ _ => cases ha | nil =>
        cases b with | nil => cases hb | cons _ b => cases b with | nil => cases hb | cons _ b =>
        cases b with | nil => cases hb | cons _ b => cases b with | nil => cases hb | cons _ b =>
        cases b with | cons _ _ => cases hb | nil =>
        cases c with | nil => cases hc | cons _ c => cases c with | nil => cases hc | cons _ c =>
        cases c with | nil => cases hc | cons _ c => cases c with | nil => cases hc | cons _ c =>
        cases c with | cons _ _ => cases hc | nil =>
        match k with
        | 0 => rfl | 1 => rfl | 2 => rfl | 3 => rfl
        | n + 4 => omega
      simp only [List.filterMap_cons, List.getElem?_eq_getElem (by omega : k < a.length),
                 List.getElem?_eq_getElem (by omega : k < b.length),
                 List.getElem?_eq_getElem (by omega : k < c.length), hget3, zipWith3]
      rw [ih hks]
  have _ := hlen3
  unfold packLanes
  apply haux
  intro k hk
  rw [List.mem_filter, List.mem_range] at hk
  exact hk.1

/-- **F-SHADER-3.3 (7c)**: Narrowed `ExtractLane` recovers exact original lane `k`. -/
theorem narrow_extractLane_sound (srcMask : Fin 16) (v : VecVal) (hlen : v.length = 4)
    (k : Fin 4) (hk : maskBit srcMask k = true) :
    (packLanes srcMask.val v).getD (compactLaneIndex srcMask.val k.val) .vUndef =
      v.getD k.val .vUndef := by
  have hget := packLanes_get_compact srcMask v hlen k hk
  rw [List.getD_eq_getElem?_getD, List.getD_eq_getElem?_getD, hget]

/-- **F-SHADER-3.3 (7d)**: Narrowed `Swizzle` over a covering `srcMask` matches `packLanes`. -/
theorem narrow_swizzle_sound (srcMask outMask : Fin 16) (lanes : Fin 4 → Fin 4)
    (hcov : ∀ c : Fin 4, maskBit outMask c = true → maskBit srcMask (lanes c) = true)
    (v : VecVal) (hlen : v.length = 4) :
    ((List.range 4).filter (fun c => maskBitNat outMask.val c)).filterMap
      (fun c => (packLanes srcMask.val v)[compactLaneIndex srcMask.val (lanes (Fin.ofNat 4 c)).val]?) =
    packLanes outMask.val
      ((List.range 4).map fun c => v.getD (lanes (Fin.ofNat 4 c)).val .vUndef) := by
  have haux : ∀ idxs : List Nat,
      (∀ c ∈ idxs, ∃ hc : c < 4, maskBitNat outMask.val c = true) →
      idxs.filterMap (fun c =>
        (packLanes srcMask.val v)[compactLaneIndex srcMask.val (lanes (Fin.ofNat 4 c)).val]?) =
      idxs.filterMap (fun c =>
        ((List.range 4).map fun k => v.getD (lanes (Fin.ofNat 4 k)).val .vUndef)[c]?) := by
    intro idxs hmem
    induction idxs with
    | nil => rfl
    | cons c cs ih =>
      obtain ⟨hc, hco⟩ := hmem c (by simp)
      have hcs : ∀ x ∈ cs, ∃ hx : x < 4, maskBitNat outMask.val x = true :=
        fun x hx => hmem x (by simp [hx])
      have hbit := hcov ⟨c, hc⟩ hco
      have hget := packLanes_get_compact srcMask v hlen (lanes ⟨c, hc⟩) hbit
      have hfin : Fin.ofNat 4 c = ⟨c, hc⟩ := by
        apply Fin.ext; simp [Nat.mod_eq_of_lt hc]
      have hrhs : ((List.range 4).map fun k => v.getD (lanes (Fin.ofNat 4 k)).val .vUndef)[c]? =
          some (v.getD (lanes ⟨c, hc⟩).val .vUndef) := by
        have hlt : c < ((List.range 4).map fun k => v.getD (lanes (Fin.ofNat 4 k)).val .vUndef).length := by
          simp; exact hc
        rw [List.getElem?_eq_getElem hlt, List.getElem_map, List.getElem_range, hfin]
      have hlhs : (packLanes srcMask.val v)[compactLaneIndex srcMask.val (lanes (Fin.ofNat 4 c)).val]? =
          some (v.getD (lanes ⟨c, hc⟩).val .vUndef) := by
        rw [hfin, hget, List.getElem?_eq_getElem (by omega : (lanes ⟨c, hc⟩).val < v.length),
            List.getD_eq_getElem?_getD,
            List.getElem?_eq_getElem (by omega : (lanes ⟨c, hc⟩).val < v.length)]
        rfl
      simp only [List.filterMap_cons, hlhs, hrhs, ih hcs]
  unfold packLanes
  apply haux
  intro c hc
  rw [List.mem_filter, List.mem_range] at hc
  exact ⟨hc.1, hc.2⟩

/-- **F-SHADER-3.3 (7e)**: Narrowed `ConstructVec` matches `packLanes`. -/
theorem narrow_constructVec_sound (outMask : Fin 16) (e0 e1 e2 e3 : SVal) :
    ((List.range 4).filter (fun c => maskBitNat outMask.val c)).map
      (fun c => [e0, e1, e2, e3].getD c .vUndef) =
    packLanes outMask.val [e0, e1, e2, e3] := by
  unfold packLanes
  have haux : ∀ idxs : List Nat, (∀ c ∈ idxs, c < 4) →
      idxs.map (fun c => [e0, e1, e2, e3].getD c .vUndef) =
      idxs.filterMap (fun c => [e0, e1, e2, e3][c]?) := by
    intro idxs hlt
    induction idxs with
    | nil => rfl
    | cons c cs ih =>
      have hc : c < 4 := hlt c (by simp)
      have hcs : ∀ x ∈ cs, x < 4 := fun x hx => hlt x (by simp [hx])
      simp only [List.map_cons, List.filterMap_cons]
      have h1 : [e0, e1, e2, e3].getD c .vUndef = [e0, e1, e2, e3][c] := by
        simp [List.getD_eq_getElem?_getD,
              List.getElem?_eq_getElem (by simpa using hc : c < [e0, e1, e2, e3].length)]
      rw [h1, List.getElem?_eq_getElem (by simpa using hc : c < [e0, e1, e2, e3].length)]
      exact congrArg ([e0, e1, e2, e3][c] :: ·) (ih hcs)
  apply haux
  intro c hc
  exact List.mem_range.mp (List.mem_filter.mp hc).1

/-- **F-SHADER-3.3 (8)**: `WriteMaskMerge` commutes with `packLanes`. -/
theorem narrow_writeMaskMerge_sound (m : Fin 16) (wmMask : Nat) (base val : VecVal)
    (hb : base.length = 4) (hv : val.length = 4) :
    packLanes m.val (writeMaskMergeVec base val wmMask) =
      ((List.range 4).filter (fun c => maskBitNat m.val c)).map fun c =>
        if (wmMask &&& (1 <<< c)) != 0 then val.getD c .vUndef else base.getD c .vUndef := by
  have _ := hb; have _ := hv
  unfold packLanes writeMaskMergeVec
  let f : Nat → SVal := fun k =>
    if (wmMask &&& (1 <<< k)) != 0 then val.getD k .vUndef else base.getD k .vUndef
  have haux : ∀ idxs : List Nat, (∀ c ∈ idxs, c < 4) →
      idxs.filterMap (fun c => ((List.range 4).map f)[c]?) = idxs.map f := by
    intro idxs hlt
    induction idxs with
    | nil => rfl
    | cons c cs ih =>
      have hc : c < 4 := hlt c (by simp)
      have hget : ((List.range 4).map f)[c]? = some (f c) := by
        rw [List.getElem?_map, List.getElem?_range hc, Option.map_some]
      simp only [List.filterMap_cons, hget, List.map_cons]
      rw [ih (fun x hx => hlt x (by simp [hx]))]
  exact haux ((List.range 4).filter (fun c => maskBitNat m.val c))
    (fun c hc => List.mem_range.mp (List.mem_filter.mp hc).1)

/-- Negative control (`F-SHADER-3.3`): using raw lane index `c` instead of
    `compactLaneIndex 0b1010 c` reads out-of-bounds/wrong lane on sparse masks. -/
theorem buggy_narrow_wrong_compact_index_refuted :
    let full : VecVal := [.vF32 10, .vF32 20, .vF32 30, .vF32 40]
    let packed := packLanes 0b1010 full
    (packed[compactLaneIndex 0b1010 3]? = some (.vF32 40)) ∧
    (packed[3]? = none) := by
  decide

end Dxmt9AirValidator
