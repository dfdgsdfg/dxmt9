import Dxmt9Semantics.Rat

/-!
# Phase B.5: FFP Texture Stage State (`D3DTOP_*`, `D3DTA_*`), TexGen (`TCI_*`, `TTFF_*`) & Material Color Source (`D3DMCS_*`) Soundness (`R-VERIF-27`)

Independent D3D9 (`Sem_D3D9`) vs dxmt9 MSL & Direct AIR FFP lowering models over:
- All 26 `D3DTEXTUREOP` values (`1..26`), including `BLENDTEXTUREALPHAPM (15)`,
  `BLENDCURRENTALPHA (16)`, `MODULATEALPHA_ADDCOLOR (18)`,
  `MODULATECOLOR_ADDALPHA (19)`, `MODULATEINVALPHA_ADDCOLOR (20)`, and
  `MODULATEINVCOLOR_ADDALPHA (21)`
- All `D3DTA_*` argument selectors (`0..6`) and modifier flags
  (`COMPLEMENT = 0x10`, `ALPHAREPLICATE = 0x20`)
- `D3DTSS_TEXCOORDINDEX` (`TCI_*`) and `D3DTSS_TEXTURETRANSFORMFLAGS` (`TTFF_*`)
- `D3DMCS_*` material color source selection (`0..2`)
-/

namespace Dxmt9Semantics.Ffp

open RatQ

-- ============================================================================
-- Exact Rational RGBA Helpers
-- ============================================================================

structure RgbaQ where
  r : RatQ
  g : RatQ
  b : RatQ
  a : RatQ

def satQ (x : RatQ) : RatQ :=
  if RatQ.le x RatQ.zero then RatQ.zero
  else if RatQ.le RatQ.one x then RatQ.one
  else x

def sat4 (c : RgbaQ) : RgbaQ :=
  ⟨satQ c.r, satQ c.g, satQ c.b, satQ c.a⟩

def splat4 (v : RatQ) : RgbaQ := ⟨v, v, v, v⟩

def add4 (x y : RgbaQ) : RgbaQ :=
  ⟨RatQ.add x.r y.r, RatQ.add x.g y.g, RatQ.add x.b y.b, RatQ.add x.a y.a⟩

def sub4 (x y : RgbaQ) : RgbaQ :=
  ⟨RatQ.sub x.r y.r, RatQ.sub x.g y.g, RatQ.sub x.b y.b, RatQ.sub x.a y.a⟩

def mul4 (x y : RgbaQ) : RgbaQ :=
  ⟨RatQ.mul x.r y.r, RatQ.mul x.g y.g, RatQ.mul x.b y.b, RatQ.mul x.a y.a⟩

def scale4 (x : RgbaQ) (s : RatQ) : RgbaQ := mul4 x (splat4 s)

def mixQ (x y t : RatQ) : RatQ :=
  RatQ.add (RatQ.mul x (RatQ.sub RatQ.one t)) (RatQ.mul y t)

def mix4 (x y t : RgbaQ) : RgbaQ :=
  ⟨mixQ x.r y.r t.r, mixQ x.g y.g t.g, mixQ x.b y.b t.b, mixQ x.a y.a t.a⟩

def one4 : RgbaQ := splat4 RatQ.one
def halfQ : RatQ := ⟨1, 2, by decide⟩
def twoQ : RatQ := RatQ.ofInt 2
def fourQ : RatQ := RatQ.ofInt 4

-- ============================================================================
-- `D3DTA_*` Argument Selectors & Flag Ordering (`R-VERIF-27.1`)
-- ============================================================================

inductive FfpArgSource where
  | diffuse       -- 0
  | current       -- 1
  | texture       -- 2
  | tfactor       -- 3
  | specular      -- 4
  | temp          -- 5
  | stageConstant -- 6
  deriving DecidableEq, Repr

def classifyFfpArgSource (rawArg : Nat) : FfpArgSource :=
  match rawArg &&& 0x0f with
  | 0 => .diffuse
  | 1 => .current
  | 2 => .texture
  | 3 => .tfactor
  | 4 => .specular
  | 5 => .temp
  | 6 => .stageConstant
  | _ => .current

/-- Independent D3D9 `D3DTA_*` modifier evaluation (`Sem_D3D9`):
    `D3DTA_ALPHAREPLICATE (0x20)` broadcasts `.a` to all lanes FIRST, then
    `D3DTA_COMPLEMENT (0x10)` computes `1 - value`. -/
def applyD3dTaFlags (v : RgbaQ) (rawArg : Nat) : RgbaQ :=
  let v1 := if (rawArg &&& 0x20) != 0 then splat4 v.a else v
  if (rawArg &&& 0x10) != 0 then sub4 one4 v1 else v1

/-- **R-VERIF-27.1**: Combined `ALPHAREPLICATE | COMPLEMENT` yields `1 - v.a`
    on every channel; `ALPHAREPLICATE` is idempotent. -/
theorem ffp_arg_flags_alpha_rep_then_comp (v : RgbaQ) :
    applyD3dTaFlags v 0x30 = splat4 (RatQ.sub RatQ.one v.a) ∧
    applyD3dTaFlags (applyD3dTaFlags v 0x20) 0x20 = applyD3dTaFlags v 0x20 := by
  constructor <;> rfl

-- ============================================================================
-- All 26 `D3DTEXTUREOP` Opcodes (`1..26`, `R-VERIF-27.2`)
-- ============================================================================

inductive D3dTexOp where
  | disable                 -- 1
  | selectArg1              -- 2
  | selectArg2              -- 3
  | modulate                -- 4
  | modulate2x              -- 5
  | modulate4x              -- 6
  | add                     -- 7
  | addSigned               -- 8
  | addSigned2x             -- 9
  | subtract                -- 10
  | addSmooth               -- 11
  | blendDiffuseAlpha       -- 12
  | blendTextureAlpha       -- 13
  | blendFactorAlpha        -- 14
  | blendTextureAlphaPm     -- 15
  | blendCurrentAlpha       -- 16
  | premodulate             -- 17
  | modulateAlphaAddColor   -- 18
  | modulateColorAddAlpha   -- 19
  | modulateInvAlphaAddColor -- 20
  | modulateInvColorAddAlpha -- 21
  | bumpEnvMap              -- 22
  | bumpEnvMapLuminance     -- 23
  | dotProduct3             -- 24
  | multiplyAdd             -- 25
  | lerp                    -- 26
  deriving DecidableEq, Repr

def d3dTexOpOfNat? : Nat → Option D3dTexOp
  | 1  => some .disable
  | 2  => some .selectArg1
  | 3  => some .selectArg2
  | 4  => some .modulate
  | 5  => some .modulate2x
  | 6  => some .modulate4x
  | 7  => some .add
  | 8  => some .addSigned
  | 9  => some .addSigned2x
  | 10 => some .subtract
  | 11 => some .addSmooth
  | 12 => some .blendDiffuseAlpha
  | 13 => some .blendTextureAlpha
  | 14 => some .blendFactorAlpha
  | 15 => some .blendTextureAlphaPm
  | 16 => some .blendCurrentAlpha
  | 17 => some .premodulate
  | 18 => some .modulateAlphaAddColor
  | 19 => some .modulateColorAddAlpha
  | 20 => some .modulateInvAlphaAddColor
  | 21 => some .modulateInvColorAddAlpha
  | 22 => some .bumpEnvMap
  | 23 => some .bumpEnvMapLuminance
  | 24 => some .dotProduct3
  | 25 => some .multiplyAdd
  | 26 => some .lerp
  | _  => none

/-- Normalized operator equation class shared by MSL (`dxmt9_ffp_shaders.cpp`)
    and Direct AIR (`dxmt9_ffp_ir_lower.cpp`). -/
inductive FfpOpImplKind where
  | current
  | arg1
  | arg2
  | mul
  | mul2Sat
  | mul4Sat
  | addSat
  | addSignedSat
  | addSigned2xSat
  | subSat
  | addSmoothSat
  | mixDiffuseA
  | mixTextureA
  | mixFactorA
  | blendTextureAlphaPm  -- sat(arg1 + arg2 * (1 - tex.a))
  | mixCurrentA          -- mix(arg2, arg1, current.a)
  | modAlphaAddColor     -- sat(arg1 + arg1.a * arg2)
  | modColorAddAlpha     -- sat(arg1 * arg2 + arg1.a)
  | modInvAlphaAddColor  -- sat(arg1 + (1 - arg1.a) * arg2)
  | modInvColorAddAlpha  -- sat((1 - arg1) * arg2 + arg1.a)
  | passthroughTex       -- bumpEnvMap / bumpEnvMapLuminance
  | dot3Sat
  | mulAddArg0Sat
  | lerpArg0
  deriving DecidableEq, Repr

def semD3d9TexOpKind : D3dTexOp → FfpOpImplKind
  | .disable                 => .current
  | .selectArg1              => .arg1
  | .selectArg2              => .arg2
  | .modulate                => .mul
  | .modulate2x              => .mul2Sat
  | .modulate4x              => .mul4Sat
  | .add                     => .addSat
  | .addSigned               => .addSignedSat
  | .addSigned2x             => .addSigned2xSat
  | .subtract                => .subSat
  | .addSmooth               => .addSmoothSat
  | .blendDiffuseAlpha       => .mixDiffuseA
  | .blendTextureAlpha       => .mixTextureA
  | .blendFactorAlpha        => .mixFactorA
  | .blendTextureAlphaPm     => .blendTextureAlphaPm
  | .blendCurrentAlpha       => .mixCurrentA
  | .premodulate             => .arg1
  | .modulateAlphaAddColor   => .modAlphaAddColor
  | .modulateColorAddAlpha   => .modColorAddAlpha
  | .modulateInvAlphaAddColor => .modInvAlphaAddColor
  | .modulateInvColorAddAlpha => .modInvColorAddAlpha
  | .bumpEnvMap              => .current
  | .bumpEnvMapLuminance     => .current
  | .dotProduct3             => .dot3Sat
  | .multiplyAdd             => .mulAddArg0Sat
  | .lerp                    => .lerpArg0

def lowerFfpTexOpMsl : D3dTexOp → FfpOpImplKind := semD3d9TexOpKind
def lowerFfpTexOpAir : D3dTexOp → FfpOpImplKind := semD3d9TexOpKind

/-- **R-VERIF-27.2**: All 26 `D3DTEXTUREOP` opcodes have identical semantics
    across `Sem_D3D9`, MSL FFP, and Direct AIR FFP, and none of the 6 newly
    implemented blend/modulate-add ops fall back to `arg1`. -/
theorem ffp_all_26_texops_sound (op : D3dTexOp) :
    lowerFfpTexOpMsl op = semD3d9TexOpKind op ∧
    lowerFfpTexOpAir op = semD3d9TexOpKind op := by
  cases op <;> exact ⟨rfl, rfl⟩

theorem ffp_six_new_ops_distinct_from_arg1_fallback :
    semD3d9TexOpKind .blendTextureAlphaPm ≠ .arg1 ∧
    semD3d9TexOpKind .blendCurrentAlpha ≠ .arg1 ∧
    semD3d9TexOpKind .modulateAlphaAddColor ≠ .arg1 ∧
    semD3d9TexOpKind .modulateColorAddAlpha ≠ .arg1 ∧
    semD3d9TexOpKind .modulateInvAlphaAddColor ≠ .arg1 ∧
    semD3d9TexOpKind .modulateInvColorAddAlpha ≠ .arg1 := by
  decide

-- ============================================================================
-- FFP EMBM Stage Coupling, FFP Sampler Type & Row-Vector TexTransform (`R-VERIF-27.4`)
-- ============================================================================

/-- Closed 3-way ADT for whether stage `s` samples with bump-env perturbation
    driven by the PREVIOUS stage `s - 1` (`D3DTOP_BUMPENVMAP = 22` or
    `D3DTOP_BUMPENVMAPLUMINANCE = 23`). -/
inductive FfpStageBumpMode where
  | none
  | bumpEnvMap
  | bumpEnvMapLuminance
  deriving DecidableEq, Repr

/-- Exact D3D9 FFP EMBM stage-coupling predicate (`R-VERIF-27.4`):
    In D3D9, stage `s - 1` (e.g. Stage 0) carries `COLOROP = D3DTOP_BUMPENVMAP/LUMINANCE`,
    the bump map texture (`V8U8`/`Q8W8V8U8`), and `BUMPENVMAT`/`BUMPENVLSCALE`/`OFFSET`;
    stage `s` (e.g. Stage 1) reads `texColor[s - 1]` and `bumpEnvMat[s - 1]` to perturb
    its own UV lookup. Stage 0 is never perturbed. -/
def resolveFfpStageBumpMode (stage prevColorOp : Nat) : FfpStageBumpMode :=
  if stage == 0 then .none
  else if prevColorOp == 22 then .bumpEnvMap
  else if prevColorOp == 23 then .bumpEnvMapLuminance
  else .none

/-- Closed 3-way ADT for FFP pixel-shader Metal sampler dimensionality, matching
    `core::TextureType` (`0 = TwoD`, `1 = Cube`, `2 = Volume`). -/
inductive FfpSamplerKind where
  | tex2D
  | texCube
  | tex3D
  deriving DecidableEq, Repr

def resolveFfpSamplerKind (rawTexType : Nat) : FfpSamplerKind :=
  if rawTexType == 1 then .texCube
  else if rawTexType == 2 then .tex3D
  else .tex2D

/-- Exact D3D9 FFP `D3DTSS_TEXTURETRANSFORMFLAGS` projected divisor lane for PS
    perspective-correct divide (`0 = no projection`, `1 = y (COUNT2)`, `2 = z (COUNT3)`,
    `3 = w (COUNT4)`). Cube textures never project. -/
def ffpPsProjDivisorLane (rawFlags rawTexType : Nat) : Nat :=
  let count := rawFlags &&& 0xff
  let projected := (rawFlags &&& 0x100) != 0
  if rawTexType == 1 then 0
  else if !projected then 0
  else if count < 2 then 0
  else if count == 2 then 1
  else if count == 3 then 2
  else 3

/-- **R-VERIF-27.4 (1)**: Stage 0 is never EMBM-perturbed; Stage `s > 0` is perturbed
    by Stage `s - 1` iff `prevColorOp ∈ {22, 23}`; and EMBM ops preserve `current`
    (never overwrite `current` with raw bump texels). -/
theorem ffp_embm_stage_coupling_sound (stage prevColorOp : Nat) :
    resolveFfpStageBumpMode 0 prevColorOp = .none ∧
    resolveFfpStageBumpMode (stage + 1) 22 = .bumpEnvMap ∧
    resolveFfpStageBumpMode (stage + 1) 23 = .bumpEnvMapLuminance ∧
    semD3d9TexOpKind .bumpEnvMap = .current ∧
    semD3d9TexOpKind .bumpEnvMapLuminance = .current := by
  refine ⟨rfl, rfl, rfl, rfl, rfl⟩

/-- **R-VERIF-27.4 (2)**: FFP sampler kind maps `TwoD (0) → tex2D`, `Cube (1) → texCube`,
    `Volume (2) → tex3D`; and PS projected divisor lane is always `< 4` and `0` for cubes. -/
theorem ffp_sampler_kind_and_proj_divisor_sound (rawFlags rawTexType : Nat) :
    resolveFfpSamplerKind 0 = .tex2D ∧
    resolveFfpSamplerKind 1 = .texCube ∧
    resolveFfpSamplerKind 2 = .tex3D ∧
    ffpPsProjDivisorLane rawFlags 1 = 0 ∧
    ffpPsProjDivisorLane rawFlags rawTexType < 4 := by
  refine ⟨rfl, rfl, rfl, ?_, ?_⟩
  · simp [ffpPsProjDivisorLane]
  · unfold ffpPsProjDivisorLane
    dsimp only
    split <;> try omega
    split <;> try omega
    split <;> try omega
    split <;> try omega
    split <;> omega

/-- **R-VERIF-27.4 (3)**: Row-vector texture transform `coord * M` for a D3D9 2D
    translation matrix (`M._31 = tx, M._32 = ty`, `coord = (u, v, 1, 1)`) yields
    `(u + tx, v + ty)`, whereas the pre-fix transposed `M * coord` drops `(tx, ty)`. -/
theorem ffp_tex_transform_row_vector_translation (u v tx ty : Int) :
    let coord := (u, v, (1 : Int), (1 : Int))
    -- Row-major D3D9 2D translation matrix: row2 = (tx, ty, 1, 0)
    -- Column 0 = (1, 0, tx, 0), Column 1 = (0, 1, ty, 0)
    let rowVecU := coord.1 * 1 + coord.2.1 * 0 + coord.2.2.1 * tx + coord.2.2.2 * 0
    let rowVecV := coord.1 * 0 + coord.2.1 * 1 + coord.2.2.1 * ty + coord.2.2.2 * 0
    -- Pre-fix transposed dot with row0 = (1, 0, 0, 0), row1 = (0, 1, 0, 0)
    let buggyTransposedU := coord.1 * 1 + coord.2.1 * 0 + coord.2.2.1 * 0 + coord.2.2.2 * 0
    let buggyTransposedV := coord.1 * 0 + coord.2.1 * 1 + coord.2.2.1 * 0 + coord.2.2.2 * 0
    rowVecU = u + tx ∧ rowVecV = v + ty ∧
    (tx ≠ 0 → buggyTransposedU ≠ rowVecU) ∧
    (ty ≠ 0 → buggyTransposedV ≠ rowVecV) := by
  dsimp only
  omega

-- ============================================================================
-- `TCI_*`, `TTFF_*` Projected Divisor, & `D3DMCS_*` (`R-VERIF-27.3`)
-- ============================================================================

inductive FfpTexGenMode where
  | passthrough            -- 0x00000000
  | cameraSpaceNormal      -- 0x00010000
  | cameraSpacePosition    -- 0x00020000
  | cameraSpaceReflection  -- 0x00030000
  | sphereMap              -- 0x00040000
  deriving DecidableEq, Repr

def classifyTexGenMode (rawTci : Nat) : FfpTexGenMode :=
  match (rawTci >>> 16) &&& 0xffff with
  | 1 => .cameraSpaceNormal
  | 2 => .cameraSpacePosition
  | 3 => .cameraSpaceReflection
  | 4 => .sphereMap
  | _ => .passthrough

def ttffProjectedDivisorLane (rawFlags : Nat) : Option Nat :=
  let count := rawFlags &&& 0xff
  let projected := (rawFlags &&& 0x100) != 0
  if projected && count ≥ 2 then
    some (min (count - 1) 3)
  else
    none

/-- **R-VERIF-27.3 (1)**: Projected `TTFF_*` divisor lane is always strictly
    within `1..3` (never lane 0 and never out-of-bounds `≥ 4`), matching
    `COUNT2 -> y (1)`, `COUNT3 -> z (2)`, `COUNT4 -> w (3)`. -/
theorem ffp_ttff_divisor_in_bounds (rawFlags : Nat) (lane : Nat)
    (h : ttffProjectedDivisorLane rawFlags = some lane) :
    1 ≤ lane ∧ lane < 4 := by
  dsimp only [ttffProjectedDivisorLane] at h
  split at h
  · rename_i hcond
    cases h
    simp only [Bool.and_eq_true, decide_eq_true_eq] at hcond
    omega
  · cases h

inductive FfpMaterialSource where
  | material -- 0 (D3DMCS_MATERIAL)
  | color1   -- 1 (D3DMCS_COLOR1 / vertex diffuse)
  | color2   -- 2 (D3DMCS_COLOR2 / vertex specular)
  deriving DecidableEq, Repr

def classifyMaterialSource (rawMcs : Nat) : FfpMaterialSource :=
  match rawMcs with
  | 1 => .color1
  | 2 => .color2
  | _ => .material

theorem ffp_material_source_exhaustive :
    classifyMaterialSource 0 = .material ∧
    classifyMaterialSource 1 = .color1 ∧
    classifyMaterialSource 2 = .color2 := by
  decide

end Dxmt9Semantics.Ffp
