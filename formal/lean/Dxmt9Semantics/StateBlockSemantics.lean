import Dxmt9Semantics.ApiConstants

/-!
# D3D9 StateBlock Capture/Apply Set Algebra & Default State (`StateBlockSemantics`, `R-VERIF-29`)

Formalizes and proves the Microsoft Direct3D 9 StateBlock membership partitions
(`D3DSBT_ALL`, `D3DSBT_PIXELSTATE`, `D3DSBT_VERTEXSTATE`, `Explicit`), initial /
`Reset()` default values (`D3DRS_*`, `D3DTSS_*`, `D3DSAMP_*`), and abstract
`Capture` / `Apply` algebraic restoration laws.

Proved finite tables are reflected directly into
`src/d3d9/wire/generated/d3d9_stateblock_tables.generated.hpp` via `CodegenMain.lean`
and consumed by `src/d3d9/pe/d3d9_pe_state_views.hpp` and
`src/d3d9/pe/d3d9_pe_default_state.hpp`.
-/

namespace Dxmt9Semantics.StateBlock

open Dxmt9Semantics.ApiConstants

-- ============================================================================
-- 1. Closed ADTs & D3D9 StateBlock Scope Classification (`R-VERIF-29.1`)
-- ============================================================================

inductive StateBlockDisposition where
  | all
  | vertexState
  | pixelState
  | explicit
  deriving DecidableEq, Repr

/-- Maps D3D9 `D3DSTATEBLOCKTYPE` (`ALL`, `PIXELSTATE`, `VERTEXSTATE`) to disposition. -/
def dispositionFromD3dType (rawType : Nat) : StateBlockDisposition :=
  if rawType == kD3DSBT_PIXELSTATE then .pixelState
  else if rawType == kD3DSBT_VERTEXSTATE then .vertexState
  else .all

/-- Closed 4-way classification for mixed render/TSS/sampler state keys. -/
inductive StateBlockScope where
  | none
  | pixelOnly
  | vertexOnly
  | pixelAndVertex
  deriving DecidableEq, Repr

def scopeSelected (disp : StateBlockDisposition) (scope : StateBlockScope) : Bool :=
  match disp with
  | .all | .explicit => true
  | .pixelState => scope == .pixelOnly || scope == .pixelAndVertex
  | .vertexState => scope == .vertexOnly || scope == .pixelAndVertex

/-- Official Microsoft D3D9 `D3DSBT_PIXELSTATE` render-state set (61 states). -/
def isD3d9PixelRenderState (key : Nat) : Bool :=
  key == kD3DRS_ZENABLE || key == kD3DRS_FILLMODE || key == kD3DRS_SHADEMODE ||
  key == kD3DRS_ZWRITEENABLE || key == kD3DRS_ALPHATESTENABLE || key == kD3DRS_LASTPIXEL ||
  key == kD3DRS_SRCBLEND || key == kD3DRS_DESTBLEND ||
  (key >= kD3DRS_ZFUNC && key <= kD3DRS_ALPHABLENDENABLE) ||
  (key >= kD3DRS_FOGSTART && key <= kD3DRS_FOGDENSITY) ||
  (key >= kD3DRS_STENCILENABLE && key <= kD3DRS_TEXTUREFACTOR) ||
  (key >= kD3DRS_WRAP0 && key <= kD3DRS_WRAP7) ||
  key == kD3DRS_COLORWRITEENABLE || key == kD3DRS_BLENDOP ||
  key == kD3DRS_SCISSORTESTENABLE || key == kD3DRS_SLOPESCALEDEPTHBIAS ||
  key == kD3DRS_ANTIALIASEDLINEENABLE ||
  (key >= kD3DRS_TWOSIDEDSTENCILMODE && key <= kD3DRS_DEPTHBIAS) ||
  (key >= kD3DRS_WRAP8 && key <= kD3DRS_BLENDOPALPHA)

/-- Official Microsoft D3D9 `D3DSBT_VERTEXSTATE` render-state set (45 states). -/
def isD3d9VertexRenderState (key : Nat) : Bool :=
  key == kD3DRS_SHADEMODE || key == kD3DRS_CULLMODE || key == kD3DRS_FOGENABLE ||
  key == kD3DRS_SPECULARENABLE ||
  (key >= kD3DRS_FOGCOLOR && key <= kD3DRS_FOGDENSITY) || key == kD3DRS_RANGEFOGENABLE ||
  (key >= kD3DRS_CLIPPING && key <= kD3DRS_LIGHTING) || key == kD3DRS_AMBIENT ||
  (key >= kD3DRS_FOGVERTEXMODE && key <= kD3DRS_NORMALIZENORMALS) ||
  (key >= kD3DRS_DIFFUSEMATERIALSOURCE && key <= kD3DRS_EMISSIVEMATERIALSOURCE) ||
  key == kD3DRS_VERTEXBLEND || key == kD3DRS_CLIPPLANEENABLE ||
  (key >= kD3DRS_POINTSIZE && key <= kD3DRS_PATCHEDGESTYLE) ||
  key == kD3DRS_POINTSIZE_MAX || key == kD3DRS_INDEXEDVERTEXBLENDENABLE ||
  key == kD3DRS_TWEENFACTOR ||
  (key >= kD3DRS_POSITIONDEGREE && key <= kD3DRS_NORMALDEGREE) ||
  (key >= kD3DRS_MINTESSELLATIONLEVEL && key <= kD3DRS_ENABLEADAPTIVETESSELLATION)

def renderStateScope (key : Nat) : StateBlockScope :=
  match isD3d9PixelRenderState key, isD3d9VertexRenderState key with
  | false, false => .none
  | true,  false => .pixelOnly
  | false, true  => .vertexOnly
  | true,  true  => .pixelAndVertex

def renderStateSelected (disp : StateBlockDisposition) (key : Nat) : Bool :=
  scopeSelected disp (renderStateScope key)

/-- Official Microsoft D3D9 texture-stage-state scope (18 pixel states, 2 vertex states). -/
def isD3d9PixelTss (key : Nat) : Bool :=
  (key >= kD3DTSS_COLOROP && key <= kD3DTSS_TEXCOORDINDEX) ||
  (key >= kD3DTSS_BUMPENVLSCALE && key <= kD3DTSS_TEXTURETRANSFORMFLAGS) ||
  (key >= kD3DTSS_COLORARG0 && key <= kD3DTSS_RESULTARG) || key == kD3DTSS_CONSTANT

def isD3d9VertexTss (key : Nat) : Bool :=
  key == kD3DTSS_TEXCOORDINDEX || key == kD3DTSS_TEXTURETRANSFORMFLAGS

def tssScope (key : Nat) : StateBlockScope :=
  match isD3d9PixelTss key, isD3d9VertexTss key with
  | false, false => .none
  | true,  false => .pixelOnly
  | false, true  => .vertexOnly
  | true,  true  => .pixelAndVertex

def tssSelected (disp : StateBlockDisposition) (key : Nat) : Bool :=
  scopeSelected disp (tssScope key)

/-- Official Microsoft D3D9 sampler-state scope (`ADDRESSU..ELEMENTINDEX` pixel, `DMAPOFFSET` vertex). -/
def samplerStateScope (key : Nat) : StateBlockScope :=
  if key >= kD3DSAMP_ADDRESSU && key <= kD3DSAMP_ELEMENTINDEX then .pixelOnly
  else if key == kD3DSAMP_DMAPOFFSET then .vertexOnly
  else .none

def samplerStateSelected (disp : StateBlockDisposition) (key : Nat) : Bool :=
  scopeSelected disp (samplerStateScope key)

/-- All 22 StateBlock state categories matching `StateBlockCaptureCategory` 1:1. -/
inductive StateBlockCategory where
  | renderState
  | textureStageState
  | samplerState
  | transform
  | texture
  | streamSource
  | streamFrequency
  | indexBuffer
  | vertexShader
  | pixelShader
  | fvf
  | vertexDeclaration
  | renderTarget
  | depthStencil
  | viewport
  | scissor
  | material
  | clipPlane
  | light
  | lightEnable
  | vertexConstants
  | pixelConstants
  deriving DecidableEq, Repr

def allCategories : List StateBlockCategory :=
  [ .renderState, .textureStageState, .samplerState, .transform, .texture
  , .streamSource, .streamFrequency, .indexBuffer, .vertexShader, .pixelShader
  , .fvf, .vertexDeclaration, .renderTarget, .depthStencil, .viewport
  , .scissor, .material, .clipPlane, .light, .lightEnable
  , .vertexConstants, .pixelConstants ]

def categoryScope : StateBlockCategory → StateBlockScope
  | .renderState | .textureStageState | .samplerState => .pixelAndVertex
  | .streamFrequency | .vertexShader | .fvf | .vertexDeclaration
  | .light | .lightEnable | .vertexConstants => .vertexOnly
  | .pixelShader | .pixelConstants => .pixelOnly
  | .transform | .texture | .streamSource | .indexBuffer
  | .renderTarget | .depthStencil | .viewport | .scissor
  | .material | .clipPlane => .none

def categorySelected (disp : StateBlockDisposition) (cat : StateBlockCategory) : Bool :=
  scopeSelected disp (categoryScope cat)

-- ============================================================================
-- 2. D3D9 Initial / Reset Default State Tables (`R-VERIF-29.2`)
-- ============================================================================

def kFloatOneBits : Nat := 0x3f800000

/-- Exact D3D9 initial / `Reset()` default value for `D3DRS_*` (key in `0..255`). -/
def defaultRenderStateValue (key : Nat) (enableAutoDepthStencil : Bool)
    (maxPointSizeBits : Nat) : Nat :=
  if key == kD3DRS_ZENABLE then if enableAutoDepthStencil then 1 else 0
  else if key == kD3DRS_FILLMODE then kD3DFILL_SOLID
  else if key == kD3DRS_SHADEMODE then kD3DSHADE_GOURAUD
  else if key == kD3DRS_ZWRITEENABLE || key == kD3DRS_LASTPIXEL || key == kD3DRS_DESTBLEND ||
          key == kD3DRS_STENCILFAIL || key == kD3DRS_STENCILZFAIL || key == kD3DRS_STENCILPASS ||
          key == kD3DRS_CLIPPING || key == kD3DRS_LIGHTING || key == kD3DRS_COLORVERTEX ||
          key == kD3DRS_LOCALVIEWER || key == kD3DRS_DIFFUSEMATERIALSOURCE ||
          key == kD3DRS_MULTISAMPLEANTIALIAS || key == kD3DRS_BLENDOP ||
          key == kD3DRS_NORMALDEGREE || key == kD3DRS_CCW_STENCILFAIL ||
          key == kD3DRS_CCW_STENCILZFAIL || key == kD3DRS_CCW_STENCILPASS ||
          key == kD3DRS_DESTBLENDALPHA || key == kD3DRS_BLENDOPALPHA then 1
  else if key == kD3DRS_SRCBLEND || key == kD3DRS_SPECULARMATERIALSOURCE ||
          key == kD3DRS_SRCBLENDALPHA then kD3DBLEND_ONE
  else if key == kD3DRS_CULLMODE then kD3DCULL_CCW
  else if key == kD3DRS_POSITIONDEGREE then 3
  else if key == kD3DRS_ZFUNC then kD3DCMP_LESSEQUAL
  else if key == kD3DRS_ALPHAFUNC || key == kD3DRS_STENCILFUNC ||
          key == kD3DRS_CCW_STENCILFUNC then kD3DCMP_ALWAYS
  else if key == kD3DRS_FOGEND || key == kD3DRS_FOGDENSITY || key == kD3DRS_POINTSIZE ||
          key == kD3DRS_POINTSIZE_MIN || key == kD3DRS_POINTSCALE_A ||
          key == kD3DRS_MINTESSELLATIONLEVEL || key == kD3DRS_MAXTESSELLATIONLEVEL ||
          key == kD3DRS_ADAPTIVETESS_Z then kFloatOneBits
  else if key == kD3DRS_POINTSIZE_MAX then maxPointSizeBits
  else if key == kD3DRS_STENCILMASK || key == kD3DRS_STENCILWRITEMASK ||
          key == kD3DRS_TEXTUREFACTOR || key == kD3DRS_MULTISAMPLEMASK ||
          key == kD3DRS_BLENDFACTOR then 0xffffffff
  else if key == kD3DRS_COLORWRITEENABLE || key == kD3DRS_COLORWRITEENABLE1 ||
          key == kD3DRS_COLORWRITEENABLE2 || key == kD3DRS_COLORWRITEENABLE3 then 0xf
  else 0

/-- Exact D3D9 initial / `Reset()` default value for `D3DTSS_*` (`stage < 8`). -/
def defaultTextureStageStateValue (stage : Nat) (key : Nat) : Nat :=
  if stage >= 8 then 0
  else if key == kD3DTSS_COLOROP then if stage == 0 then kD3DTOP_MODULATE else kD3DTOP_DISABLE
  else if key == kD3DTSS_COLORARG1 || key == kD3DTSS_ALPHAARG1 then kD3DTA_TEXTURE
  else if key == kD3DTSS_COLORARG2 || key == kD3DTSS_ALPHAARG2 ||
          key == kD3DTSS_COLORARG0 || key == kD3DTSS_ALPHAARG0 ||
          key == kD3DTSS_RESULTARG then kD3DTA_CURRENT
  else if key == kD3DTSS_ALPHAOP then if stage == 0 then kD3DTOP_SELECTARG1 else kD3DTOP_DISABLE
  else if key == kD3DTSS_TEXCOORDINDEX then stage
  else 0

/-- Exact D3D9 initial / `Reset()` default value for `D3DSAMP_*` (`sampler < 20`). -/
def defaultSamplerStateValue (sampler : Nat) (key : Nat) : Nat :=
  if sampler >= 20 then 0
  else if key == kD3DSAMP_ADDRESSU || key == kD3DSAMP_ADDRESSV || key == kD3DSAMP_ADDRESSW ||
          key == kD3DSAMP_MAGFILTER || key == kD3DSAMP_MINFILTER ||
          key == kD3DSAMP_MAXANISOTROPY then 1
  else 0

-- ============================================================================
-- 3. Abstract Capture/Apply State Algebra (`R-VERIF-29.3`)
-- ============================================================================

def captureState {K V : Type} (mask : K → Bool) (dev : K → V) : K → Option V :=
  fun k => if mask k then some (dev k) else none

def applyState {K V : Type} (blk : K → Option V) (dev : K → V) : K → V :=
  fun k => match blk k with
    | some v => v
    | none => dev k

def composeBlocks {K V : Type} (first second : K → Option V) : K → Option V :=
  fun k => match second k with
    | some v => some v
    | none => first k

-- ============================================================================
-- 4. Proved Theorems (`R-VERIF-29.1`–`29.3`)
-- ============================================================================

/-- **R-VERIF-29.1 (1)**: D3DSTATEBLOCKTYPE mapping is total and exact. -/
theorem stateBlock_disposition_mapping :
    dispositionFromD3dType 1 = .all ∧
    dispositionFromD3dType 2 = .pixelState ∧
    dispositionFromD3dType 3 = .vertexState := by
  exact ⟨rfl, rfl, rfl⟩

/-- **R-VERIF-29.1 (2)**: Exact D3D9 render-state cardinality and overlap over `Fin 256`:
    61 pixel states, 45 vertex states, exactly 4 shared `{9, 36, 37, 38}` (`SHADEMODE`,
    `FOGSTART`, `FOGEND`, `FOGDENSITY`), and `All`/`Explicit` covers every `Pixel ∪ Vertex`. -/
theorem stateBlock_renderState_exact_counts :
    ((List.range 256).filter (renderStateSelected .pixelState)).length = 61 ∧
    ((List.range 256).filter (renderStateSelected .vertexState)).length = 45 ∧
    (List.range 256).filter (fun k => renderStateSelected .pixelState k && renderStateSelected .vertexState k) =
      [9, 36, 37, 38] ∧
    (∀ k : Fin 256,
      (renderStateSelected .pixelState k.val || renderStateSelected .vertexState k.val) = true →
      renderStateSelected .all k.val = true) := by
  refine ⟨by decide, by decide, by decide, ?_⟩
  intro k _
  rfl

/-- **R-VERIF-29.1 (3)**: All 6 previously-omitted D3D9 pixel render states
    (`FOGSTART=36`, `FOGEND=37`, `FOGDENSITY=38`, `COLORWRITEENABLE=168`,
    `BLENDOP=171`, `ANTIALIASEDLINEENABLE=176`) are captured by `D3DSBT_PIXELSTATE`,
    and pixel-only states `{168, 171, 176}` are excluded from `D3DSBT_VERTEXSTATE`. -/
theorem stateBlock_pixel_critical_states_included :
    renderStateSelected .pixelState 36 = true ∧
    renderStateSelected .pixelState 37 = true ∧
    renderStateSelected .pixelState 38 = true ∧
    renderStateSelected .pixelState 168 = true ∧
    renderStateSelected .pixelState 171 = true ∧
    renderStateSelected .pixelState 176 = true ∧
    renderStateSelected .vertexState 168 = false ∧
    renderStateSelected .vertexState 171 = false ∧
    renderStateSelected .vertexState 176 = false := by
  decide

/-- **R-VERIF-29.1 (4)**: Previously-omitted `D3DRS_FOGENABLE (28)` and vertex-only
    render states (`CULLMODE=22`, `LIGHTING=137`) + `StreamFrequency` are captured
    by `D3DSBT_VERTEXSTATE` and excluded from `D3DSBT_PIXELSTATE`. -/
theorem stateBlock_vertex_critical_states_included :
    renderStateSelected .vertexState 28 = true ∧
    renderStateSelected .pixelState 28 = false ∧
    renderStateSelected .vertexState 22 = true ∧
    renderStateSelected .pixelState 22 = false ∧
    renderStateSelected .vertexState 137 = true ∧
    renderStateSelected .pixelState 137 = false ∧
    categorySelected .vertexState .streamFrequency = true ∧
    categorySelected .pixelState .streamFrequency = false := by
  decide

/-- **R-VERIF-29.1 (5)**: Exact TSS partition over `Fin 64`: 18 pixel states,
    2 vertex states `{11, 24}`, and `Vertex ⊆ Pixel`. -/
theorem stateBlock_tss_exact_partition :
    ((List.range 64).filter (tssSelected .pixelState)).length = 18 ∧
    (List.range 64).filter (tssSelected .vertexState) = [11, 24] ∧
    (∀ k : Fin 64, tssSelected .vertexState k.val = true → tssSelected .pixelState k.val = true) := by
  refine ⟨by decide, by decide, ?_⟩
  decide

/-- **R-VERIF-29.1 (6)**: Sampler states `1..12` (pixel) and `13` (vertex) are
    mutually disjoint and exhaustively cover `D3DSAMP_*` (`1..13`). -/
theorem stateBlock_sampler_disjoint_cover :
    ∀ k : Fin 16,
      !(samplerStateSelected .pixelState k.val && samplerStateSelected .vertexState k.val) ∧
      ((samplerStateSelected .pixelState k.val || samplerStateSelected .vertexState k.val) =
        (k.val >= 1 && k.val <= 13)) := by
  decide

/-- **R-VERIF-29.1 (7)**: Category partition: `All`/`Explicit` selects all 22 categories;
    `VertexState` selects 10, `PixelState` selects 5, and their overlap is strictly the
    3 mixed families (`RenderState`, `TextureStageState`, `SamplerState`). -/
theorem stateBlock_category_partition :
    (allCategories.all (categorySelected .all)) = true ∧
    (allCategories.all (categorySelected .explicit)) = true ∧
    (allCategories.filter (categorySelected .vertexState)).length = 10 ∧
    (allCategories.filter (categorySelected .pixelState)).length = 5 ∧
    allCategories.filter (fun c => categorySelected .vertexState c && categorySelected .pixelState c) =
      [.renderState, .textureStageState, .samplerState] := by
  decide

/-- **R-VERIF-29.2**: Key D3D9 initial / `Reset()` default-state invariants across
    render states, texture stages `0..7`, and samplers `0..19`. -/
theorem stateBlock_default_state_invariants (maxPt : Nat) :
    (defaultRenderStateValue 7 true maxPt = 1 ∧ defaultRenderStateValue 7 false maxPt = 0) ∧
    (defaultRenderStateValue 166 true maxPt = maxPt) ∧
    (defaultRenderStateValue 19 true maxPt = 2 ∧ defaultRenderStateValue 20 true maxPt = 1) ∧
    (defaultRenderStateValue 22 true maxPt = 3 ∧ defaultRenderStateValue 23 true maxPt = 4) ∧
    (defaultRenderStateValue 168 true maxPt = 0xf ∧ defaultRenderStateValue 171 true maxPt = 1) ∧
    (defaultTextureStageStateValue 0 1 = 4 ∧ defaultTextureStageStateValue 0 4 = 2) ∧
    (∀ s : Fin 8, s.val > 0 →
      defaultTextureStageStateValue s.val 1 = 1 ∧ defaultTextureStageStateValue s.val 4 = 1) ∧
    (∀ s : Fin 8, defaultTextureStageStateValue s.val 11 = s.val) ∧
    (∀ sm : Fin 20,
      defaultSamplerStateValue sm.val 1 = 1 ∧
      defaultSamplerStateValue sm.val 5 = 1 ∧
      defaultSamplerStateValue sm.val 10 = 1) := by
  refine ⟨⟨rfl, rfl⟩, rfl, ⟨rfl, rfl⟩, ⟨rfl, rfl⟩, ⟨rfl, rfl⟩, ⟨rfl, rfl⟩, ?_, ?_, ?_⟩
  · decide
  · decide
  · decide

/-- **R-VERIF-29.3**: Abstract `Capture` / `Apply` algebraic restoration, isolation,
    idempotence, and sequential composition laws for ALL key/value domains. -/
theorem stateBlock_capture_apply_laws {K V : Type} (mask : K → Bool)
    (s0 s1 : K → V) (b1 b2 : K → Option V) (k : K) :
    (applyState (captureState mask s0) s0 k = s0 k) ∧
    (mask k = true → applyState (captureState mask s0) s1 k = s0 k) ∧
    (mask k = false → applyState (captureState mask s0) s1 k = s1 k) ∧
    (applyState b1 (applyState b1 s1) k = applyState b1 s1 k) ∧
    (applyState b2 (applyState b1 s1) k = applyState (composeBlocks b1 b2) s1 k) := by
  refine ⟨?_, ?_, ?_, ?_, ?_⟩
  · unfold applyState captureState; cases mask k <;> rfl
  · intro hm; simp [applyState, captureState, hm]
  · intro hm; simp [applyState, captureState, hm]
  · unfold applyState; cases b1 k <;> rfl
  · unfold applyState composeBlocks; cases b2 k <;> rfl

/-- **R-VERIF-29.1 (Negative control)**: Refutes the pre-fix `d3d9_pe_state_views.hpp`
    predicates that omitted `COLORWRITEENABLE(168)` / `BLENDOP(171)` from `PIXELSTATE`
    and `FOGENABLE(28)` from `VERTEXSTATE`: applying a captured block failed to restore
    the saved value after mutation! -/
theorem buggy_pre_fix_stateblock_omissions_refuted :
    let buggyPixelMask : Nat → Bool := fun k => renderStateSelected .pixelState k && k != 168 && k != 171
    let buggyVertexMask : Nat → Bool := fun k => renderStateSelected .vertexState k && k != 28
    let saved : Nat → Nat := fun k => if k == 168 then 0xf else if k == 171 then 1 else if k == 28 then 1 else 0
    let mutated : Nat → Nat := fun _ => 0
    (applyState (captureState buggyPixelMask saved) mutated 168 ≠ saved 168) ∧
    (applyState (captureState (renderStateSelected .pixelState) saved) mutated 168 = saved 168) ∧
    (applyState (captureState buggyVertexMask saved) mutated 28 ≠ saved 28) ∧
    (applyState (captureState (renderStateSelected .vertexState) saved) mutated 28 = saved 28) := by
  decide

def scopeIncludesPixel : StateBlockScope → Bool
  | .none => false
  | .pixelOnly => true
  | .vertexOnly => false
  | .pixelAndVertex => true

def scopeIncludesVertex : StateBlockScope → Bool
  | .none => false
  | .pixelOnly => false
  | .vertexOnly => true
  | .pixelAndVertex => true

theorem scopeIncludes_exact (s : StateBlockScope) :
    scopeIncludesPixel s = scopeSelected .pixelState s ∧
    scopeIncludesVertex s = scopeSelected .vertexState s := by
  cases s <;> decide

end Dxmt9Semantics.StateBlock
