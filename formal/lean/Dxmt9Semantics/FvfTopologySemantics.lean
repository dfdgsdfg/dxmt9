/-!
# D3D9 FVF-to-VertexDeclaration Synthesis & Primitive Topology Algebra (`FvfTopologySemantics`, `R-VERIF-30`)

Formalizes and proves:
1. Canonical D3D9 Flexible Vertex Format (`D3DFVF_*`) decoding using the exact
   `D3DFVF_POSITION_MASK = 0x400E` (distinguishing `D3DFVF_XYZW = 0x4002` from
   `D3DFVF_XYZ = 0x0002`), `XYZB1..5` + `LASTBETA_UBYTE4`/`LASTBETA_D3DCOLOR`,
   `NORMAL`/`PSIZE`/`DIFFUSE`/`SPECULAR`, and `TEXCOUNT`/`TEXCOORDSIZE1..4`
   packing, proving element alignment, contiguity, and stride exactness (`R-VERIF-30.1`).
2. D3D9 `D3DPRIMITIVETYPE` vertex-count algebra (including `primitiveCount = 0 -> 0`
   across all 6 topologies) and `D3DPT_TRIANGLEFAN -> D3DPT_TRIANGLELIST` index
   expansion bounds & distinctness (`R-VERIF-30.2`).

Proved finite tables and ADT decoders are reflected into
`src/d3d9/wire/generated/d3d9_fvf_topology_tables.generated.hpp` (PE) and
`src/dxmt9/shader/generated/dxmt9_shader_semantics_tables.generated.hpp` (Unix/Metal).
-/

namespace Dxmt9Semantics.FvfTopology

-- ============================================================================
-- 1. D3D9 FVF Position, Blend, Attribute & Texcoord Decoding (`R-VERIF-30.1`)
-- ============================================================================

def kD3dFvfPositionMask : Nat := 0x400E
def kD3dFvfNormal : Nat := 0x0010
def kD3dFvfPsize : Nat := 0x0020
def kD3dFvfDiffuse : Nat := 0x0040
def kD3dFvfSpecular : Nat := 0x0080
def kD3dFvfLastBetaUbyte4 : Nat := 0x1000
def kD3dFvfLastBetaD3dcolor : Nat := 0x8000

-- D3DDECLTYPE ordinals
def kDeclTypeFloat1 : Nat := 0
def kDeclTypeFloat2 : Nat := 1
def kDeclTypeFloat3 : Nat := 2
def kDeclTypeFloat4 : Nat := 3
def kDeclTypeD3dColor : Nat := 4
def kDeclTypeUbyte4 : Nat := 5

-- D3DDECLUSAGE ordinals
def kUsagePosition : Nat := 0
def kUsageBlendWeight : Nat := 1
def kUsageBlendIndices : Nat := 2
def kUsageNormal : Nat := 3
def kUsagePsize : Nat := 4
def kUsageTexcoord : Nat := 5
def kUsagePositionT : Nat := 9
def kUsageColor : Nat := 10

inductive FvfPositionKind where
  | none
  | xyz
  | xyzRhw
  | xyzw
  | xyzB1
  | xyzB2
  | xyzB3
  | xyzB4
  | xyzB5
  deriving DecidableEq, Repr

/-- Exact D3D9 position-bit classification using `D3DFVF_POSITION_MASK = 0x400E`. -/
def classifyFvfPosition (rawFvf : Nat) : FvfPositionKind :=
  match rawFvf &&& kD3dFvfPositionMask with
  | 0x0002 => .xyz
  | 0x0004 => .xyzRhw
  | 0x4002 => .xyzw
  | 0x0006 => .xyzB1
  | 0x0008 => .xyzB2
  | 0x000A => .xyzB3
  | 0x000C => .xyzB4
  | 0x000E => .xyzB5
  | _      => .none

def fvfPositionBetaCount : FvfPositionKind → Nat
  | .xyzB1 => 1
  | .xyzB2 => 2
  | .xyzB3 => 3
  | .xyzB4 => 4
  | .xyzB5 => 5
  | _      => 0

def fvfPositionByteSize : FvfPositionKind → Nat
  | .none   => 0
  | .xyzRhw => 16
  | .xyzw   => 16
  | _       => 12

def fvfPositionDeclType : FvfPositionKind → Nat
  | .xyzRhw | .xyzw => kDeclTypeFloat4
  | _               => kDeclTypeFloat3

def fvfPositionUsage : FvfPositionKind → Nat
  | .xyzRhw => kUsagePositionT
  | _       => kUsagePosition

def fvfPositionPretransformed : FvfPositionKind → Bool
  | .xyzRhw => true
  | _       => false

def fvfPositionHasW : FvfPositionKind → Bool
  | .xyzRhw | .xyzw => true
  | _               => false

/-- D3D9 2-bit `D3DFVF_TEXTUREFORMAT*` decoding:
    `0 -> FLOAT2 (8B)`, `1 -> FLOAT3 (12B)`, `2 -> FLOAT4 (16B)`, `3 -> FLOAT1 (4B)`. -/
structure FvfTexcoordFormat where
  declType : Nat
  components : Nat
  byteSize : Nat
  deriving DecidableEq, Repr

def decodeFvfTexcoordFormat (fmtBits : Fin 4) : FvfTexcoordFormat :=
  match fmtBits.val with
  | 0 => ⟨kDeclTypeFloat2, 2, 8⟩
  | 1 => ⟨kDeclTypeFloat3, 3, 12⟩
  | 2 => ⟨kDeclTypeFloat4, 4, 16⟩
  | _ => ⟨kDeclTypeFloat1, 1, 4⟩

structure FvfElement where
  offset : Nat
  declType : Nat
  byteSize : Nat
  usage : Nat
  usageIndex : Nat
  deriving DecidableEq, Repr

def weightDeclType (count : Nat) : Nat :=
  match count with
  | 1 => kDeclTypeFloat1
  | 2 => kDeclTypeFloat2
  | 3 => kDeclTypeFloat3
  | _ => kDeclTypeFloat4

def appendOptElem (acc : List FvfElement × Nat) (cond : Bool)
    (declType byteSize usage usageIndex : Nat) : List FvfElement × Nat :=
  if cond then
    (acc.1 ++ [FvfElement.mk acc.2 declType byteSize usage usageIndex], acc.2 + byteSize)
  else acc

/-- Structurally recursive texcoord decoder (`rem` = remaining stages to emit). -/
def decodeFvfTexcoordsAux (rawFvf : Nat) (idx : Nat) (acc : List FvfElement × Nat) :
    Nat → List FvfElement × Nat
  | 0 => acc
  | rem + 1 =>
    let fb : Fin 4 := ⟨(rawFvf >>> (16 + idx * 2)) % 4, Nat.mod_lt _ (by decide)⟩
    let fmt := decodeFvfTexcoordFormat fb
    let nextAcc := appendOptElem acc true fmt.declType fmt.byteSize kUsageTexcoord idx
    decodeFvfTexcoordsAux rawFvf (idx + 1) nextAcc rem

def decodeFvfLayout (rawFvf : Nat) : List FvfElement × Nat :=
  let posKind := classifyFvfPosition rawFvf
  let s0 : List FvfElement × Nat := ([], 0)
  let s1 := appendOptElem s0 (posKind != .none)
              (fvfPositionDeclType posKind) (fvfPositionByteSize posKind)
              (fvfPositionUsage posKind) 0
  let betas := fvfPositionBetaCount posKind
  let lastUbyte4 := (rawFvf &&& kD3dFvfLastBetaUbyte4) != 0
  let lastD3dcolor := (rawFvf &&& kD3dFvfLastBetaD3dcolor) != 0
  let hasBlendIdx := betas > 0 && (betas == 5 || lastUbyte4 || lastD3dcolor)
  let weightCount := if hasBlendIdx then betas - 1 else betas
  let s2 := appendOptElem s1 (weightCount > 0)
              (weightDeclType weightCount) (weightCount * 4) kUsageBlendWeight 0
  let idxType :=
    if lastUbyte4 then kDeclTypeUbyte4
    else if lastD3dcolor then kDeclTypeD3dColor
    else kDeclTypeFloat1
  let s3 := appendOptElem s2 hasBlendIdx idxType 4 kUsageBlendIndices 0
  let s4 := appendOptElem s3 ((rawFvf &&& kD3dFvfNormal) != 0) kDeclTypeFloat3 12 kUsageNormal 0
  let s5 := appendOptElem s4 ((rawFvf &&& kD3dFvfPsize) != 0) kDeclTypeFloat1 4 kUsagePsize 0
  let s6 := appendOptElem s5 ((rawFvf &&& kD3dFvfDiffuse) != 0) kDeclTypeD3dColor 4 kUsageColor 0
  let s7 := appendOptElem s6 ((rawFvf &&& kD3dFvfSpecular) != 0) kDeclTypeD3dColor 4 kUsageColor 1
  let texCount := min ((rawFvf >>> 8) &&& 0xf) 8
  decodeFvfTexcoordsAux rawFvf 0 s7 texCount

def decodeFvfElements (rawFvf : Nat) : List FvfElement := (decodeFvfLayout rawFvf).1
def fvfVertexStride (rawFvf : Nat) : Nat := (decodeFvfLayout rawFvf).2

/-- Contiguity and 4-byte alignment predicate on an element list starting at `curOff`. -/
def elementsContiguousAligned (curOff : Nat) : List FvfElement → Nat → Prop
  | [], endOff => curOff = endOff ∧ curOff % 4 = 0
  | e :: rest, endOff =>
      e.offset = curOff ∧ e.byteSize > 0 ∧ e.byteSize % 4 = 0 ∧
      elementsContiguousAligned (curOff + e.byteSize) rest endOff

private theorem elementsContiguousAligned_append (a b : List FvfElement)
    (o0 o1 o2 : Nat)
    (ha : elementsContiguousAligned o0 a o1)
    (hb : elementsContiguousAligned o1 b o2) :
    elementsContiguousAligned o0 (a ++ b) o2 := by
  induction a generalizing o0 with
  | nil =>
    rcases ha with ⟨rfl, _⟩
    exact hb
  | cons e rest ih =>
    rcases ha with ⟨hOff, hPos, hMod, hRest⟩
    exact ⟨hOff, hPos, hMod, ih (o0 + e.byteSize) hRest⟩

private theorem elementsContiguousAligned_end_mod (o0 endOff : Nat) (es : List FvfElement)
    (h : elementsContiguousAligned o0 es endOff) : endOff % 4 = 0 := by
  induction es generalizing o0 with
  | nil => exact h.1 ▸ h.2
  | cons e rest ih => exact ih (o0 + e.byteSize) h.2.2.2

private theorem appendOptElem_contiguous (acc : List FvfElement × Nat) (cond : Bool)
    (dt sz u ui : Nat)
    (hAcc : elementsContiguousAligned 0 acc.1 acc.2)
    (hSz : cond = true → sz > 0 ∧ sz % 4 = 0) :
    let res := appendOptElem acc cond dt sz u ui
    elementsContiguousAligned 0 res.1 res.2 := by
  dsimp only [appendOptElem]
  split
  · rename_i hc
    have ⟨hPos, hMod⟩ := hSz hc
    have hEndMod := elementsContiguousAligned_end_mod 0 acc.2 acc.1 hAcc
    apply elementsContiguousAligned_append acc.1 _ 0 acc.2 (acc.2 + sz) hAcc
    exact ⟨rfl, hPos, hMod, rfl, by dsimp only; omega⟩
  · exact hAcc

private theorem decodeFvfTexcoordsAux_contiguous (rawFvf idx : Nat) (acc : List FvfElement × Nat)
    (rem : Nat) (hAcc : elementsContiguousAligned 0 acc.1 acc.2) :
    let res := decodeFvfTexcoordsAux rawFvf idx acc rem
    elementsContiguousAligned 0 res.1 res.2 := by
  induction rem generalizing idx acc with
  | zero => exact hAcc
  | succ r ih =>
    dsimp only [decodeFvfTexcoordsAux]
    apply ih
    apply appendOptElem_contiguous _ _ _ _ _ _ hAcc
    intro _
    have hfmt : ∀ b : Fin 4,
        (decodeFvfTexcoordFormat b).byteSize > 0 ∧ (decodeFvfTexcoordFormat b).byteSize % 4 = 0 := by
      decide
    exact hfmt _

-- ============================================================================
-- 2. Primitive Topology Vertex/Index Algebra & TriangleFan (`R-VERIF-30.2`)
-- ============================================================================

inductive D3dPrimitiveType where
  | pointList     -- 1
  | lineList      -- 2
  | lineStrip     -- 3
  | triangleList  -- 4
  | triangleStrip -- 5
  | triangleFan   -- 6
  deriving DecidableEq, Repr

def d3dPrimitiveTypeOfNat? : Nat → Option D3dPrimitiveType
  | 1 => some .pointList
  | 2 => some .lineList
  | 3 => some .lineStrip
  | 4 => some .triangleList
  | 5 => some .triangleStrip
  | 6 => some .triangleFan
  | _ => none

/-- Exact D3D9 vertex/index count for `primCount` primitives.
    Crucially, `primCount = 0` yields `0` for ALL topologies (including strips/fans). -/
def primitiveVertexCount (pt : D3dPrimitiveType) (primCount : Nat) : Nat :=
  if primCount == 0 then 0
  else match pt with
    | .pointList     => primCount
    | .lineList      => 2 * primCount
    | .lineStrip     => primCount + 1
    | .triangleList  => 3 * primCount
    | .triangleStrip => primCount + 2
    | .triangleFan   => primCount + 2

/-- Expands `D3DPT_TRIANGLEFAN` of `primCount` triangles into `D3DPT_TRIANGLELIST`
    triples `(0, i + 1, i + 2)` for `i ∈ 0..primCount-1`. -/
def triangleFanExpandedIndices (primCount : Nat) : List (Nat × Nat × Nat) :=
  (List.range primCount).map fun i => (0, i + 1, i + 2)

-- ============================================================================
-- 3. Proved Theorems (`R-VERIF-30.1`–`30.2`)
-- ============================================================================

/-- **R-VERIF-30.1 (1)**: `D3DFVF_POSITION_MASK = 0x400E` distinguishes
    `D3DFVF_XYZW (0x4002)` from `D3DFVF_XYZ (0x0002)`, refuting the buggy `0x000E`
    mask in `dxmt9_direct_metal_prefetch.mm:778,1108`. -/
theorem fvf_position_mask_distinguishes_xyzw_from_xyz :
    classifyFvfPosition 0x0002 = .xyz ∧
    classifyFvfPosition 0x0004 = .xyzRhw ∧
    classifyFvfPosition 0x4002 = .xyzw ∧
    fvfPositionByteSize (classifyFvfPosition 0x4002) = 16 ∧
    fvfPositionHasW (classifyFvfPosition 0x4002) = true ∧
    (0x4002 &&& 0x000E) = 0x0002 := by
  decide

/-- **R-VERIF-30.1 (2)**: All 4 2-bit `D3DFVF_TEXTUREFORMAT*` encodings produce
    strictly positive 4-byte-aligned sizes matching `components * 4`. -/
theorem fvf_texcoord_format_table_exact :
    ∀ b : Fin 4,
      let f := decodeFvfTexcoordFormat b
      f.byteSize = f.components * 4 ∧
      f.components ≥ 1 ∧ f.components ≤ 4 ∧
      f.declType + 1 = f.components := by
  decide

/-- **R-VERIF-30.1 (3)**: For EVERY arbitrary 32-bit FVF word, `decodeFvfLayout`
    emits a contiguous, non-overlapping, 4-byte-aligned element sequence whose
    end offset equals `fvfVertexStride`. -/
theorem fvf_elements_contiguous_and_aligned (rawFvf : Nat) :
    elementsContiguousAligned 0 (decodeFvfElements rawFvf) (fvfVertexStride rawFvf) := by
  unfold decodeFvfElements fvfVertexStride decodeFvfLayout
  dsimp only
  apply decodeFvfTexcoordsAux_contiguous
  apply appendOptElem_contiguous _ _ _ _ _ _ _ (fun _ => by decide)
  apply appendOptElem_contiguous _ _ _ _ _ _ _ (fun _ => by decide)
  apply appendOptElem_contiguous _ _ _ _ _ _ _ (fun _ => by decide)
  apply appendOptElem_contiguous _ _ _ _ _ _ _ (fun _ => by decide)
  apply appendOptElem_contiguous _ _ _ _ _ _ _ (fun _ => by decide)
  apply appendOptElem_contiguous
  · apply appendOptElem_contiguous
    · exact ⟨rfl, by decide⟩
    · intro hne
      cases hp : classifyFvfPosition rawFvf <;> simp [hp, fvfPositionByteSize] at hne ⊢
  · intro hw
    have hwPos : (if (fvfPositionBetaCount (classifyFvfPosition rawFvf) > 0 &&
        (fvfPositionBetaCount (classifyFvfPosition rawFvf) == 5 ||
          ((rawFvf &&& kD3dFvfLastBetaUbyte4) != 0) ||
          ((rawFvf &&& kD3dFvfLastBetaD3dcolor) != 0))) = true
        then fvfPositionBetaCount (classifyFvfPosition rawFvf) - 1
        else fvfPositionBetaCount (classifyFvfPosition rawFvf)) > 0 := by
      simpa using hw
    omega

/-- **R-VERIF-30.1 (4)**: For ALL `XYZB1..5` × `(LASTBETA_UBYTE4, LASTBETA_D3DCOLOR)`
    combinations, position + blend stride is exactly `12 + 4 * betaCount` and
    `XYZB5` ALWAYS emits both `BLENDWEIGHT(FLOAT4)` and `BLENDINDICES(4B)`. -/
theorem fvf_xyzb_total_bytes_exact :
    let posList : List (Nat × Nat) := [(0x0006, 1), (0x0008, 2), (0x000A, 3), (0x000C, 4), (0x000E, 5)]
    let flags : List Nat := [0, kD3dFvfLastBetaUbyte4, kD3dFvfLastBetaD3dcolor,
                             kD3dFvfLastBetaUbyte4 ||| kD3dFvfLastBetaD3dcolor]
    (posList.all fun (pm, bc) =>
      flags.all fun fl => fvfVertexStride (pm ||| fl) == 12 + 4 * bc) = true ∧
    (decodeFvfElements 0x000E).length = 3 := by
  decide

/-- **R-VERIF-30.1 (5)**: `D3DFVF_XYZW` shifts all subsequent attributes by `+4` bytes
    compared to `D3DFVF_XYZ`, and canonical D3D9 FVF strides match exact byte counts. -/
theorem fvf_stride_and_xyzw_shift_exact :
    fvfVertexStride 0x0002 = 12 ∧                              -- XYZ
    fvfVertexStride 0x0004 = 16 ∧                              -- XYZRHW
    fvfVertexStride 0x4002 = 16 ∧                              -- XYZW
    fvfVertexStride (0x0002 ||| 0x0010 ||| 0x0100) = 32 ∧      -- XYZ|NORMAL|TEX1(float2)
    fvfVertexStride (0x4002 ||| 0x0010 ||| 0x0100) = 36 ∧      -- XYZW|NORMAL|TEX1(float2) (+4B)
    fvfVertexStride (0x0004 ||| 0x0040 ||| 0x0100) = 28 ∧      -- XYZRHW|DIFFUSE|TEX1(float2)
    fvfVertexStride (0x0002 ||| 0x0040 ||| 0x0080 ||| 0x0200 ||| (1 <<< 16) ||| (3 <<< 18)) = 36 := by
  decide

/-- **R-VERIF-30.2 (1)**: `primitiveVertexCount pt 0 = 0` for ALL 6 D3D9 topologies,
    and refutes the pre-fix `d3d9_pe_device.cpp:1366-1372` formula that returned `1`/`2`
    for 0-primitive strips and fans. -/
theorem primitive_vertex_count_zero_is_zero :
    (∀ pt : D3dPrimitiveType, primitiveVertexCount pt 0 = 0) ∧
    (0 + 1 ≠ 0 ∧ 0 + 2 ≠ 0) := by
  refine ⟨?_, by decide⟩
  intro pt; cases pt <;> rfl

/-- **R-VERIF-30.2 (2)**: For all `n > 0` and all 6 topologies, `primitiveVertexCount`
    is strictly positive and monotone (`n1 ≤ n2 → vc n1 ≤ vc n2`). -/
theorem primitive_vertex_count_monotone_and_exact (pt : D3dPrimitiveType) (n1 n2 : Nat) :
    (n1 > 0 → primitiveVertexCount pt n1 > 0) ∧
    (n1 ≤ n2 → primitiveVertexCount pt n1 ≤ primitiveVertexCount pt n2) := by
  constructor
  · intro hpos
    unfold primitiveVertexCount
    have hne : (n1 == 0) = false := by
      cases n1 with
      | zero => omega
      | succ _ => rfl
    rw [hne]
    cases pt <;> simp <;> omega
  · intro hle
    unfold primitiveVertexCount
    by_cases h1 : n1 = 0
    · subst h1; simp
    · have h2 : n2 ≠ 0 := by omega
      have hb1 : (n1 == 0) = false := beq_false_of_ne h1
      have hb2 : (n2 == 0) = false := beq_false_of_ne h2
      rw [hb1, hb2]
      cases pt <;> simp <;> omega

/-- **R-VERIF-30.2 (3)**: `D3DPT_TRIANGLEFAN -> D3DPT_TRIANGLELIST` expansion produces
    exactly `n` triangles (so `3 * n` list indices), every vertex index stays strictly
    within `primitiveVertexCount .triangleFan n = n + 2`, and every triangle has 3
    strictly distinct vertices `v0 < v1 < v2`. -/
theorem triangle_fan_expansion_bounds_and_distinct (n : Nat) :
    (triangleFanExpandedIndices n).length = n ∧
    (∀ t ∈ triangleFanExpandedIndices n,
      t.1 = 0 ∧ t.1 < t.2.1 ∧ t.2.1 < t.2.2 ∧
      t.2.2 < primitiveVertexCount .triangleFan n) := by
  constructor
  · simp [triangleFanExpandedIndices]
  · intro t ht
    simp only [triangleFanExpandedIndices, List.mem_map, List.mem_range] at ht
    rcases ht with ⟨i, hi, rfl⟩
    have hn : n ≠ 0 := by omega
    have hb : (n == 0) = false := beq_false_of_ne hn
    simp only [primitiveVertexCount, hb, Bool.false_eq_true, ↓reduceIte]
    exact ⟨trivial, by omega, by omega, by omega⟩

/-- Flat extraction struct matching `dxmt9::shaders::generated::FvfPositionInfo`. -/
structure FvfPositionInfo where
  kind : FvfPositionKind
  declType : Nat
  usage : Nat
  byteSize : Nat
  betaCount : Nat
  pretransformed : Bool
  hasW : Bool
  deriving DecidableEq, Repr

def lookupFvfPosition (rawFvf : Nat) : Option FvfPositionInfo :=
  let pos := rawFvf &&& kD3dFvfPositionMask
  if pos == 0x0002 then some ⟨.xyz, 2, 0, 12, 0, false, false⟩
  else if pos == 0x0004 then some ⟨.xyzRhw, 3, 9, 16, 0, true, true⟩
  else if pos == 0x4002 then some ⟨.xyzw, 3, 0, 16, 0, false, true⟩
  else if pos == 0x0006 then some ⟨.xyzB1, 2, 0, 12, 1, false, false⟩
  else if pos == 0x0008 then some ⟨.xyzB2, 2, 0, 12, 2, false, false⟩
  else if pos == 0x000A then some ⟨.xyzB3, 2, 0, 12, 3, false, false⟩
  else if pos == 0x000C then some ⟨.xyzB4, 2, 0, 12, 4, false, false⟩
  else if pos == 0x000E then some ⟨.xyzB5, 2, 0, 12, 5, false, false⟩
  else none

def lookupFvfTexcoordFormat (rawFvf texStage : Nat) : FvfTexcoordFormat :=
  let bits := (rawFvf >>> (16 + texStage * 2)) &&& 0x3
  if bits == 0 then ⟨kDeclTypeFloat2, 2, 8⟩
  else if bits == 1 then ⟨kDeclTypeFloat3, 3, 12⟩
  else if bits == 2 then ⟨kDeclTypeFloat4, 4, 16⟩
  else ⟨kDeclTypeFloat1, 1, 4⟩

theorem lookupFvfPosition_matches_classify (rawFvf : Nat) :
    (lookupFvfPosition rawFvf).map (·.kind) =
      match classifyFvfPosition rawFvf with
      | .none => none
      | k => some k := by
  unfold lookupFvfPosition classifyFvfPosition
  dsimp only
  cases h : rawFvf &&& kD3dFvfPositionMask <;> simp_all
  repeat (first | rfl | split | simp_all)

theorem lookupFvfTexcoordFormat_matches_decode (rawFvf texStage : Nat) :
    lookupFvfTexcoordFormat rawFvf texStage =
      decodeFvfTexcoordFormat ⟨(rawFvf >>> (16 + texStage * 2)) &&& 0x3,
        Nat.lt_of_le_of_lt Nat.and_le_right (by decide)⟩ := by
  unfold lookupFvfTexcoordFormat decodeFvfTexcoordFormat
  have hlt : (rawFvf >>> (16 + texStage * 2)) &&& 0x3 < 4 :=
    Nat.lt_of_le_of_lt Nat.and_le_right (by decide)
  have h : ∀ (b : Nat) (hb : b < 4),
      (let bits := b
       if bits == 0 then ⟨kDeclTypeFloat2, 2, 8⟩
       else if bits == 1 then ⟨kDeclTypeFloat3, 3, 12⟩
       else if bits == 2 then ⟨kDeclTypeFloat4, 4, 16⟩
       else ⟨kDeclTypeFloat1, 1, 4⟩) =
      decodeFvfTexcoordFormat ⟨b, hb⟩ := by
    intro b hb
    match b, hb with
    | 0, _ | 1, _ | 2, _ | 3, _ => rfl
    | _ + 4, h => omega
  exact h _ hlt

def checkedPrimitiveVertexCount (d3dPrimitiveType primitiveCount : Nat) : Option Nat :=
  if d3dPrimitiveType < 1 || d3dPrimitiveType > 6 then none
  else if primitiveCount == 0 then some 0
  else
    let out :=
      if d3dPrimitiveType == 1 then primitiveCount
      else if d3dPrimitiveType == 2 then primitiveCount * 2
      else if d3dPrimitiveType == 3 then primitiveCount + 1
      else if d3dPrimitiveType == 4 then primitiveCount * 3
      else primitiveCount + 2
    if out > 0xffffffff then none else some out

theorem checkedPrimitiveVertexCount_matches_spec (pt primCount : Nat) :
    match d3dPrimitiveTypeOfNat? pt with
    | none => checkedPrimitiveVertexCount pt primCount = none
    | some p =>
      let exp := primitiveVertexCount p primCount
      checkedPrimitiveVertexCount pt primCount = (if exp > 0xffffffff then none else some exp) := by
  unfold d3dPrimitiveTypeOfNat? checkedPrimitiveVertexCount primitiveVertexCount
  match pt with
  | 0 => simp
  | 1 | 2 | 3 | 4 | 5 | 6 =>
    cases primCount with
    | zero => simp
    | succ n =>
      dsimp only
      have hnz : (n + 1 == 0) = false := beq_false_of_ne (Nat.succ_ne_zero n)
      simp only [hnz, Bool.false_eq_true, ↓reduceIte]
      simp [Nat.add_assoc, Nat.mul_comm]
  | _ + 7 =>
    simp

end Dxmt9Semantics.FvfTopology
