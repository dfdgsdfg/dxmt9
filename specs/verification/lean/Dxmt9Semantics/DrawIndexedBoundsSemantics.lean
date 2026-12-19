/-!
  # R-BACK-45.21..45.24: Indexed Draw Bounds, `BaseVertexIndex`, `StageIn` vs `RawBufferPull` & Stream Frequency

  Formally verifies D3D9 indexed/instanced draw addressing and safety invariants
  shared across `dxmt9_direct_wire_predicates.hpp`, `dxmt9_vertex_descriptor.hpp`,
  and `dxmt9_direct_metal_draw.mm`:

  - `indexedTrianglesFit` is overflow-free in 64-bit arithmetic for all 32-bit
    `(primitives, first)` and implies exact byte containment
    `first * elemBytes + (3 * primitives) * elemBytes ≤ ibBytes`.
  - `tryRepeatIndexed` MUST check the CURRENT draw's `baseVertex ≥ 0` (refuting
    checking only the previous draw's `cachedStageInBaseVertexNeg_`).
  - D3D9 `D3DSTREAMSOURCE_INDEXEDDATA` instancing applies ONLY to indexed draws
    and uses stream 0 (`max 1 (freq & 0x3fffffff)`); non-indexed `DrawPrimitive`
    MUST always use `instanceCount = 1` (refuting the pre-fix `cachedInstances_`
    leak into non-indexed draws).
  - `stageInAllowedForDraw` rejects negative `baseVertex` on indexed draws and
    `INSTANCEDATA` on stream 0.
  - Exact byte-address equivalence between Metal `StageIn` (hardware `baseVertex`
    or pre-shifted stream offset) and `RawBufferPull` for all non-negative
    `baseVertex ≥ 0`.

  Pure `Init`/`Std` — zero `Mathlib`, zero custom axioms.
-/

namespace Dxmt9Semantics.DrawIndexedBounds

def kUInt32Max : Nat := 0xffffffff
def kUInt64Max : Nat := 0xffffffffffffffff
def kStreamSourceIndexedData  : Nat := 0x40000000
def kStreamSourceInstanceData : Nat := 0x80000000
def kStreamSourceCountMask    : Nat := 0x3fffffff

/-- Exact model of `indexedTrianglesFit` (`dxmt9_direct_wire_predicates.hpp:167`). -/
def indexedTrianglesFit (primitives first ibBytes : Nat) (wide : Bool) : Bool :=
  let count := 3 * primitives
  let elemBytes := if wide then 4 else 2
  count ≠ 0 && count ≤ kUInt32Max && (first + count) * elemBytes ≤ ibBytes

/-- Exact model of `canRepeatIndexed` (`dxmt9_direct_wire_predicates.hpp:159`)
    and `tryRepeatIndexed` current-draw `baseVertex` safety guard. -/
def canRepeatIndexedDraw (adjacent openPass pendingClear hazardFree reordered : Bool)
    (sections handles : Nat) (currentBaseVertex : Int) : Bool :=
  adjacent && openPass && !pendingClear && hazardFree && !reordered &&
    sections == 0 && handles == 0 && currentBaseVertex ≥ 0

/-- Pre-fix `tryRepeatIndexed` checked only `prevBaseVertexNeg`, ignoring a new
    negative `currentBaseVertex`. -/
def buggyRepeatCheckOnlyPrev (prevBaseVertexNeg : Bool) : Bool :=
  !prevBaseVertexNeg

/-- D3D9 `SetStreamSourceFreq` instance count resolution:
    - Non-indexed draws ALWAYS execute 1 instance (`D3DSTREAMSOURCE_INDEXEDDATA`
      is ignored on `DrawPrimitive` / `DrawPrimitiveUP`).
    - Indexed draws read stream 0's `D3DSTREAMSOURCE_INDEXEDDATA` count, clamped
      to at least `1`. -/
def resolveDrawInstanceCount (indexed : Bool) (stream0Freq : Nat) : Nat :=
  if indexed && (stream0Freq &&& kStreamSourceIndexedData) ≠ 0 then
    max 1 (stream0Freq &&& kStreamSourceCountMask)
  else
    1

/-- Pre-fix draw instance count reused `cachedInstances_` (from `INDEXEDDATA`)
    even on non-indexed `DrawPrimitive` calls. -/
def buggyDrawInstanceCount (stream0Freq : Nat) : Nat :=
  if (stream0Freq &&& kStreamSourceIndexedData) ≠ 0 then
    max 1 (stream0Freq &&& kStreamSourceCountMask)
  else
    1

/-- Whether Metal `MTLVertexDescriptor` `StageIn` is allowed for a draw's
    `indexed`, `baseVertex`, and `stream0Freq`. -/
def stageInAllowedForDraw (indexed : Bool) (baseVertex : Int) (stream0Freq : Nat) : Bool :=
  !(indexed && baseVertex < 0) && (stream0Freq &&& kStreamSourceInstanceData) == 0

/-- Exact vertex byte address in D3D9 / `RawBufferPull` for vertex index `idx`
    (with signed `baseVertex` applied iff `perVertexStep = true`). -/
def rawPullVertexByteAddr (streamOffset stride idx : Nat) (baseVertex : Int)
    (perVertexStep : Bool) : Int :=
  if perVertexStep then
    Int.ofNat streamOffset + (Int.ofNat idx + baseVertex) * Int.ofNat stride
  else
    Int.ofNat streamOffset + Int.ofNat idx * Int.ofNat stride

/-- Metal `StageIn` vertex byte address when `baseVertex ≥ 0` is pre-shifted into
    the stream offset (`streamOffset + baseVertex * stride`) and `hwBaseVertex = 0`. -/
def stageInShiftedVertexByteAddr (streamOffset stride idx baseVertexNat : Nat)
    (perVertexStep : Bool) : Int :=
  let shiftedOff := if perVertexStep then streamOffset + baseVertexNat * stride else streamOffset
  Int.ofNat shiftedOff + Int.ofNat idx * Int.ofNat stride

/-- **Theorem 1 (`R-BACK-45.21`)**: For all 32-bit `primitives` and `first`,
    `indexedTrianglesFit = true` implies zero 64-bit overflow and exact byte
    containment `first * elemBytes + (3 * primitives) * elemBytes ≤ ibBytes`. -/
theorem indexed_triangles_fit_implies_byte_bounds_and_no_u64_overflow :
    ∀ (primitives first ibBytes : Nat) (wide : Bool),
      first ≤ kUInt32Max →
      indexedTrianglesFit primitives first ibBytes wide = true →
      let elemBytes := if wide then 4 else 2
      (first + 3 * primitives) * elemBytes ≤ kUInt64Max ∧
      first * elemBytes + (3 * primitives) * elemBytes ≤ ibBytes := by
  intro primitives first ibBytes wide hfirst hfit
  unfold indexedTrianglesFit at hfit
  simp only [Bool.and_eq_true, decide_eq_true_eq] at hfit
  rcases hfit with ⟨⟨_, hle32⟩, hleIb⟩
  cases wide
  · simp only [Bool.false_eq_true, ↓reduceIte] at hleIb ⊢
    constructor
    · unfold kUInt32Max kUInt64Max at *; omega
    · omega
  · simp only [↓reduceIte] at hleIb ⊢
    constructor
    · unfold kUInt32Max kUInt64Max at *; omega
    · omega

/-- **Theorem 2 (`R-BACK-45.21`)**: `indexedTrianglesFit` always rejects zero
    primitives regardless of `first`, `ibBytes`, or index width. -/
theorem indexed_triangles_fit_zero_primitives_false :
    ∀ (first ibBytes : Nat) (wide : Bool),
      indexedTrianglesFit 0 first ibBytes wide = false := by
  intro first ibBytes wide
  cases wide <;> rfl

/-- **Theorem 3 (`R-BACK-45.22`)**: `canRepeatIndexedDraw = true` strictly
    requires `currentBaseVertex ≥ 0`. -/
theorem repeat_indexed_requires_non_negative_current_base_vertex :
    ∀ adj openP pend haz reord sec hnd bv,
      canRepeatIndexedDraw adj openP pend haz reord sec hnd bv = true → bv ≥ 0 := by
  intro adj openP pend haz reord sec hnd bv h
  unfold canRepeatIndexedDraw at h
  simp only [Bool.and_eq_true, decide_eq_true_eq] at h
  exact h.2

/-- **Theorem 4 (`R-BACK-45.22` negative control)**: Checking only the previous
    draw's `prevBaseVertexNeg = false` admits a negative `currentBaseVertex = -4`,
    whereas `canRepeatIndexedDraw` rejects it. -/
theorem buggy_repeat_indexed_ignoring_current_neg_base_vertex_refuted :
    buggyRepeatCheckOnlyPrev false = true ∧
    canRepeatIndexedDraw true true false true false 0 0 (-4) = false := by
  decide

/-- **Theorem 5 (`R-BACK-45.23`)**: `resolveDrawInstanceCount` is always `≥ 1`,
    always equals `1` for non-indexed draws, and returns `N` for indexed draws
    with `D3DSTREAMSOURCE_INDEXEDDATA | N` (`N ≥ 1`). -/
theorem draw_instance_count_positive_and_non_indexed_is_one :
    (∀ indexed freq, resolveDrawInstanceCount indexed freq ≥ 1) ∧
    (∀ freq, resolveDrawInstanceCount false freq = 1) ∧
    (∀ n : Nat, 1 ≤ n → n ≤ kStreamSourceCountMask →
      resolveDrawInstanceCount true (kStreamSourceIndexedData ||| n) = n) := by
  refine ⟨?_, ?_, ?_⟩
  · intro indexed freq
    unfold resolveDrawInstanceCount
    split <;> omega
  · intro freq; rfl
  · intro n hlo hhi
    unfold resolveDrawInstanceCount
    have hbit : ((kStreamSourceIndexedData ||| n) &&& kStreamSourceIndexedData) =
        kStreamSourceIndexedData := by
      unfold kStreamSourceIndexedData kStreamSourceCountMask at *
      apply Nat.eq_of_testBit_eq
      intro i
      rw [Nat.testBit_and, Nat.testBit_or]
      have hpow30 : (0x40000000 : Nat) = 2 ^ 30 := by decide
      rw [hpow30, Nat.testBit_two_pow]
      by_cases hi : 30 = i
      · subst hi; simp
      · simp [hi]
    have hmask : ((kStreamSourceIndexedData ||| n) &&& kStreamSourceCountMask) = n := by
      unfold kStreamSourceIndexedData kStreamSourceCountMask at *
      apply Nat.eq_of_testBit_eq
      intro i
      rw [Nat.testBit_and, Nat.testBit_or]
      have hpow30 : (0x40000000 : Nat) = 2 ^ 30 := by decide
      have hmask30 : (0x3fffffff : Nat) = 2 ^ 30 - 1 := by decide
      rw [hpow30, hmask30, Nat.testBit_two_pow, Nat.testBit_two_pow_sub_one]
      by_cases hi : i < 30
      · have hne : 30 ≠ i := by omega
        simp [hi, hne]
      · have hnt : n.testBit i = false := by
          apply Nat.testBit_lt_two_pow
          have hpow : 2 ^ 30 ≤ 2 ^ i := Nat.pow_le_pow_right (by decide) (by omega)
          omega
        simp [hi, hnt]
    rw [hbit, hmask]
    have hnz : kStreamSourceIndexedData ≠ 0 := by decide
    simp [hnz]
    omega

/-- **Theorem 6 (`R-BACK-45.23` negative control)**: Reusing `cachedInstances_` on
    a non-indexed `DrawPrimitive` erroneously draws `8` instances instead of `1`. -/
theorem buggy_non_indexed_draw_using_indexed_instance_count_refuted :
    let freq := kStreamSourceIndexedData ||| 8
    buggyDrawInstanceCount freq = 8 ∧
    resolveDrawInstanceCount false freq = 1 ∧
    buggyDrawInstanceCount freq ≠ resolveDrawInstanceCount false freq := by
  decide

/-- **Theorem 7 (`R-BACK-45.24`)**: `stageInAllowedForDraw` rejects negative
    `baseVertex` on indexed draws and `D3DSTREAMSOURCE_INSTANCEDATA` on stream 0. -/
theorem stage_in_rejects_negative_base_vertex_and_stream0_instanced :
    (∀ bv freq, bv < 0 → stageInAllowedForDraw true bv freq = false) ∧
    (∀ indexed bv, stageInAllowedForDraw indexed bv (kStreamSourceInstanceData ||| 1) = false) ∧
    (∀ bv, bv ≥ 0 → stageInAllowedForDraw true bv 1 = true) := by
  refine ⟨?_, ?_, ?_⟩
  · intro bv freq hneg
    unfold stageInAllowedForDraw
    simp [hneg]
  · intro indexed bv
    unfold stageInAllowedForDraw
    have hnz : ((kStreamSourceInstanceData ||| 1) &&& kStreamSourceInstanceData) ≠ 0 := by decide
    simp [beq_eq_false_iff_ne, hnz]
  · intro bv hge
    unfold stageInAllowedForDraw
    have hnot : ¬ (bv < 0) := by omega
    simp [hnot, kStreamSourceInstanceData]

/-- **Theorem 8 (`R-BACK-45.24`)**: For all non-negative `baseVertex : Nat`,
    Metal `StageIn` with pre-shifted stream offset computes the exact same vertex
    byte address as `RawBufferPull` for both per-vertex and per-instance streams. -/
theorem stage_in_and_raw_pull_vertex_address_equivalence :
    ∀ (streamOffset stride idx baseVertexNat : Nat) (perVertexStep : Bool),
      stageInShiftedVertexByteAddr streamOffset stride idx baseVertexNat perVertexStep =
      rawPullVertexByteAddr streamOffset stride idx (Int.ofNat baseVertexNat) perVertexStep := by
  intro streamOffset stride idx baseVertexNat perVertexStep
  unfold stageInShiftedVertexByteAddr rawPullVertexByteAddr
  cases perVertexStep
  · rfl
  · simp only [↓reduceIte, Int.ofNat_eq_natCast, Int.natCast_add, Int.natCast_mul]
    rw [Int.add_mul]
    omega

end Dxmt9Semantics.DrawIndexedBounds
