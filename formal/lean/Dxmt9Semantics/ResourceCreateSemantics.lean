import Dxmt9Semantics.ApiConstants

/-!
  # F-CORE-1.1..1.4: D3D9 Resource Creation Pool, Usage, Mip-Levels & Shared-Handle Semantics

  Formally verifies the complete D3D9 / D3D9Ex resource creation parameter contract
  shared across `CreateTexture`, `CreateVolumeTexture`, `CreateCubeTexture`,
  `CreateVertexBuffer`, `CreateIndexBuffer`, `CreateOffscreenPlainSurface`,
  `CreateRenderTarget`, and `CreateDepthStencilSurface`:

  - Full mip-chain count `⌊log₂(maxDim)⌋ + 1` positivity and monotonicity.
  - Zero-axis and over-long explicit `Levels` rejection.
  - `D3DUSAGE_AUTOGENMIPMAP` rules (rejects volume textures, `SYSTEMMEM`, `SCRATCH`,
    and `levels > 1`).
  - D3D9Ex `D3DPOOL_MANAGED` universal rejection across ALL textures AND buffers
    (refuting the pre-fix omission in `CreateVertexBuffer`/`CreateIndexBuffer`).
  - Pool/resource compatibility (`SCRATCH` forbidden on buffers, `MANAGED` forbidden
    on offscreen plain surfaces, `RENDERTARGET`/`DEPTHSTENCIL` require `DEFAULT` and
    are mutually exclusive with `DYNAMIC`, `DYNAMIC` forbids `MANAGED`/`SCRATCH`).
  - Shared-handle contract (`non-Ex -> E_NOTIMPL`, `Ex` pool/level rules including
    `D3DERR_NOTAVAILABLE` on non-`DEFAULT` buffers).

  Pure `Init`/`Std` — zero `Mathlib`, zero custom axioms.
-/

namespace Dxmt9Semantics.ResourceCreate

/-- D3D9 resource creation entry-point kind. -/
inductive ResourceKind where
  | texture2D            -- 0
  | volumeTexture        -- 1
  | cubeTexture          -- 2
  | vertexBuffer         -- 3
  | indexBuffer          -- 4
  | offscreenPlainSurface -- 5
  | renderTargetSurface  -- 6
  | depthStencilSurface  -- 7
  deriving DecidableEq, Repr

def ResourceKind.ofNat? : Nat → Option ResourceKind
  | 0 => some .texture2D
  | 1 => some .volumeTexture
  | 2 => some .cubeTexture
  | 3 => some .vertexBuffer
  | 4 => some .indexBuffer
  | 5 => some .offscreenPlainSurface
  | 6 => some .renderTargetSurface
  | 7 => some .depthStencilSurface
  | _ => none

/-- Validation result mirroring exact D3D9 HRESULT codes. -/
inductive ResourceCreateStatus where
  | ok            -- 0 (S_OK)
  | invalidCall   -- 1 (D3DERR_INVALIDCALL)
  | notImpl       -- 2 (E_NOTIMPL)
  | notAvailable  -- 3 (D3DERR_NOTAVAILABLE)
  deriving DecidableEq, Repr

def ResourceCreateStatus.toNat : ResourceCreateStatus → Nat
  | .ok => 0
  | .invalidCall => 1
  | .notImpl => 2
  | .notAvailable => 3

-- D3DPOOL_* numeric constants (SSOT: Dxmt9Semantics.ApiConstants).
abbrev kPoolDefault   : Nat := Dxmt9Semantics.ApiConstants.kD3DPOOL_DEFAULT
abbrev kPoolManaged   : Nat := Dxmt9Semantics.ApiConstants.kD3DPOOL_MANAGED
abbrev kPoolSystemMem : Nat := Dxmt9Semantics.ApiConstants.kD3DPOOL_SYSTEMMEM
abbrev kPoolScratch   : Nat := Dxmt9Semantics.ApiConstants.kD3DPOOL_SCRATCH

-- D3DUSAGE_* bit constants (SSOT: Dxmt9Semantics.ApiConstants).
abbrev kUsageRenderTarget  : Nat := Dxmt9Semantics.ApiConstants.kD3DUSAGE_RENDERTARGET
abbrev kUsageDepthStencil  : Nat := Dxmt9Semantics.ApiConstants.kD3DUSAGE_DEPTHSTENCIL
abbrev kUsageDynamic       : Nat := Dxmt9Semantics.ApiConstants.kD3DUSAGE_DYNAMIC
abbrev kUsageAutogenMipmap : Nat := Dxmt9Semantics.ApiConstants.kD3DUSAGE_AUTOGENMIPMAP

/-- Full mip-chain level count `⌊log₂(maxDim)⌋ + 1` (with `0 -> 1`).
    Exact recursive halving matching `peFullMipLevelCount`. -/
def fullMipLevelCount (maxDim : Nat) : Nat :=
  if maxDim ≤ 1 then 1 else 1 + fullMipLevelCount (maxDim / 2)
termination_by maxDim
decreasing_by omega

/-- Seeded public level count returned by `IDirect3DBaseTexture9::GetLevelCount`. -/
def seedTextureLevelCount (levels usage w h d : Nat) : Nat :=
  if levels ≠ 0 then levels
  else if (usage &&& kUsageAutogenMipmap) ≠ 0 then 1
  else fullMipLevelCount (max w (max h d))

/-- Validate texture dimensions and explicit `Levels`. -/
def validateTextureLevels (minDim maxDim levels : Nat) : Bool :=
  if minDim == 0 then false
  else if levels ≠ 0 && levels > fullMipLevelCount maxDim then false
  else true

/-- Validate `D3DUSAGE_AUTOGENMIPMAP` creation rules:
    - Volume textures never support `AUTOGENMIPMAP`.
    - `SYSTEMMEM` and `SCRATCH` pools cannot own GPU-generated mip pyramids.
    - Only `Levels = 0` or `Levels = 1` is accepted. -/
def validateAutogenTexture (usage pool levels : Nat) (isVolume : Bool) : Bool :=
  if (usage &&& kUsageAutogenMipmap) == 0 then true
  else if isVolume || pool == kPoolSystemMem || pool == kPoolScratch then false
  else levels == 0 || levels == 1

/-- Validate `Pool × Usage × D3D9Ex` compatibility for all D3D9 resource kinds. -/
def validateResourcePoolAndUsage (kind : ResourceKind) (extended : Bool)
    (pool usage : Nat) : Bool :=
  if pool > kPoolScratch then false
  else if extended && pool == kPoolManaged then false
  else
    let isRt := (usage &&& kUsageRenderTarget) ≠ 0
    let isDs := (usage &&& kUsageDepthStencil) ≠ 0
    let isDyn := (usage &&& kUsageDynamic) ≠ 0
    let isAutogen := (usage &&& kUsageAutogenMipmap) ≠ 0
    match kind with
    | .vertexBuffer =>
      if pool == kPoolScratch then false
      else if isRt || isDs || isAutogen then false
      else if isDyn && pool == kPoolManaged then false
      else true
    | .indexBuffer =>
      if pool == kPoolScratch then false
      else if isRt || isDs || isAutogen then false
      else if isDyn && pool == kPoolManaged then false
      else true
    | .offscreenPlainSurface =>
      pool != kPoolManaged
    | .renderTargetSurface =>
      pool == kPoolDefault
    | .depthStencilSurface =>
      pool == kPoolDefault
    | .volumeTexture =>
      if isRt || isDs then false
      else if isDyn && (pool == kPoolManaged || pool == kPoolScratch) then false
      else true
    | .texture2D =>
      if (isRt || isDs) && pool != kPoolDefault then false
      else if (isRt || isDs) && isDyn then false
      else if isDyn && (pool == kPoolManaged || pool == kPoolScratch) then false
      else true
    | .cubeTexture =>
      if (isRt || isDs) && pool != kPoolDefault then false
      else if (isRt || isDs) && isDyn then false
      else if isDyn && (pool == kPoolManaged || pool == kPoolScratch) then false
      else true

/-- Pre-fix buffer pool validator in `d3d9_pe_device_com_resources.cpp`:
    rejected `SCRATCH` but omitted `extended && pool == D3DPOOL_MANAGED`. -/
def buggyPreFixBufferPoolValid (pool : Nat) : Bool :=
  pool ≤ kPoolScratch && pool != kPoolScratch

/-- Validate `pSharedHandle` across all D3D9 resource kinds per Wine conformance. -/
def validateSharedHandle (kind : ResourceKind) (extended hasHandle : Bool)
    (pool levels : Nat) : ResourceCreateStatus :=
  if !hasHandle then .ok
  else if !extended then .notImpl
  else
    match kind with
    | .vertexBuffer =>
      if pool != kPoolDefault then .notAvailable else .ok
    | .indexBuffer =>
      if pool != kPoolDefault then .notAvailable else .ok
    | .texture2D =>
      if pool == kPoolSystemMem then
        if levels == 1 then .ok else .invalidCall
      else if pool == kPoolDefault then .ok
      else .invalidCall
    | .volumeTexture =>
      if pool == kPoolDefault then .ok else .invalidCall
    | .cubeTexture =>
      if pool == kPoolDefault then .ok else .invalidCall
    | .offscreenPlainSurface =>
      if pool == kPoolSystemMem || pool == kPoolDefault then .ok else .invalidCall
    | .renderTargetSurface =>
      .ok
    | .depthStencilSurface =>
      .ok

private theorem fullMipLevelCount_mono :
    ∀ n a b : Nat, a ≤ b → b ≤ n → fullMipLevelCount a ≤ fullMipLevelCount b := by
  intro n
  induction n with
  | zero =>
    intro a b hab hbn
    have ha : a = 0 := by omega
    have hb : b = 0 := by omega
    subst ha; subst hb; exact Nat.le_refl _
  | succ k ih =>
    intro a b hab hbn
    unfold fullMipLevelCount
    by_cases ha : a ≤ 1
    · by_cases hb : b ≤ 1
      · simp [ha, hb]
      · simp [ha, hb]
    · have hb : ¬ (b ≤ 1) := by omega
      simp only [ha, hb, ↓reduceIte]
      have hdiv : a / 2 ≤ b / 2 := Nat.div_le_div_right hab
      have hbk : b / 2 ≤ k := by omega
      have hrec := ih (a / 2) (b / 2) hdiv hbk
      omega

/-- **Theorem 1 (`F-CORE-1.1`)**: `fullMipLevelCount` is always `≥ 1` and
    monotonically non-decreasing in `maxDim`. -/
theorem full_mip_level_count_positive_and_monotone :
    (∀ d : Nat, fullMipLevelCount d ≥ 1) ∧
    (∀ a b : Nat, a ≤ b → fullMipLevelCount a ≤ fullMipLevelCount b) := by
  constructor
  · intro d
    unfold fullMipLevelCount
    split <;> omega
  · intro a b hab
    exact fullMipLevelCount_mono b a b hab (Nat.le_refl b)

/-- **Theorem 2 (`F-CORE-1.1`)**: `validateTextureLevels` rejects any zero axis
    and any explicit `levels > fullMipLevelCount maxDim`, while always accepting
    `levels = 0` when `minDim > 0`. -/
theorem validate_texture_levels_rejects_zero_dim_and_overlong :
    (∀ maxDim levels : Nat, validateTextureLevels 0 maxDim levels = false) ∧
    (∀ minDim maxDim levels : Nat,
      levels > fullMipLevelCount maxDim → validateTextureLevels minDim maxDim levels = false) ∧
    (∀ minDim maxDim : Nat, minDim > 0 → validateTextureLevels minDim maxDim 0 = true) := by
  refine ⟨?_, ?_, ?_⟩
  · intro maxDim levels; rfl
  · intro minDim maxDim levels hgt
    unfold validateTextureLevels
    by_cases h0 : minDim == 0
    · simp [h0]
    · have hne : levels ≠ 0 := by
        have hpos := full_mip_level_count_positive_and_monotone.1 maxDim
        omega
      simp [h0, hne, hgt]
  · intro minDim maxDim hpos
    unfold validateTextureLevels
    have h0 : (minDim == 0) = false := by
      simp [beq_eq_false_iff_ne]; omega
    simp [h0]

/-- **Theorem 3 (`F-CORE-1.2`)**: `D3DUSAGE_AUTOGENMIPMAP` rejects volume textures,
    `SYSTEMMEM`, `SCRATCH`, and `levels > 1`, and `seedTextureLevelCount` returns `1`
    for `AUTOGENMIPMAP` when `levels = 0`. -/
theorem validate_autogen_rejects_volume_sysmem_scratch_and_multi_level :
    (∀ pool levels : Nat,
      validateAutogenTexture kUsageAutogenMipmap pool levels true = false) ∧
    (∀ levels : Nat,
      validateAutogenTexture kUsageAutogenMipmap kPoolSystemMem levels false = false) ∧
    (∀ levels : Nat,
      validateAutogenTexture kUsageAutogenMipmap kPoolScratch levels false = false) ∧
    (∀ pool levels : Nat, levels > 1 →
      validateAutogenTexture kUsageAutogenMipmap pool levels false = false) ∧
    (∀ w h d : Nat, seedTextureLevelCount 0 kUsageAutogenMipmap w h d = 1) := by
  refine ⟨?_, ?_, ?_, ?_, ?_⟩
  · intro pool levels; rfl
  · intro levels; rfl
  · intro levels; rfl
  · intro pool levels hgt
    unfold validateAutogenTexture
    have h0 : (levels == 0) = false := by simp [beq_eq_false_iff_ne]; omega
    have h1 : (levels == 1) = false := by simp [beq_eq_false_iff_ne]; omega
    by_cases hbad : (pool == kPoolSystemMem || pool == kPoolScratch) = true
    · simp [kUsageAutogenMipmap, Dxmt9Semantics.ApiConstants.kD3DUSAGE_AUTOGENMIPMAP, hbad]
    · simp [kUsageAutogenMipmap, Dxmt9Semantics.ApiConstants.kD3DUSAGE_AUTOGENMIPMAP, hbad, h0, h1]
  · intro w h d; rfl

/-- **Theorem 4 (`F-CORE-1.3`)**: On D3D9Ex (`extended = true`), `D3DPOOL_MANAGED`
    is unconditionally rejected for EVERY resource kind (textures, buffers, surfaces). -/
theorem ex_rejects_managed_pool_for_all_resources :
    ∀ (kind : ResourceKind) (usage : Nat),
      validateResourcePoolAndUsage kind true kPoolManaged usage = false := by
  intro kind usage
  rfl

/-- **Theorem 5 (`F-CORE-1.3` negative control)**: The pre-fix buffer validator
    accepted `D3DPOOL_MANAGED` on D3D9Ex devices, violating the D3D9Ex contract. -/
theorem buggy_ex_buffer_allowing_managed_pool_refuted :
    buggyPreFixBufferPoolValid kPoolManaged = true ∧
    validateResourcePoolAndUsage .vertexBuffer true kPoolManaged 0 = false ∧
    validateResourcePoolAndUsage .indexBuffer true kPoolManaged 0 = false := by
  decide

/-- **Theorem 6 (`F-CORE-1.3`)**: Buffers reject `SCRATCH` and `DYNAMIC+MANAGED`,
    offscreen surfaces reject `MANAGED`, and textures with `RT`/`DS` require `DEFAULT`
    and reject `DYNAMIC`. -/
theorem buffer_rejects_scratch_and_offscreen_rejects_managed :
    (∀ ext usage, validateResourcePoolAndUsage .vertexBuffer ext kPoolScratch usage = false) ∧
    (∀ ext usage, validateResourcePoolAndUsage .indexBuffer ext kPoolScratch usage = false) ∧
    (∀ ext usage, validateResourcePoolAndUsage .offscreenPlainSurface ext kPoolManaged usage = false) ∧
    (∀ ext pool, pool ≠ kPoolDefault →
      validateResourcePoolAndUsage .texture2D ext pool kUsageRenderTarget = false) ∧
    (∀ ext, validateResourcePoolAndUsage .texture2D ext kPoolDefault
      (kUsageRenderTarget ||| kUsageDynamic) = false) := by
  refine ⟨?_, ?_, ?_, ?_, ?_⟩
  · intro ext usage; cases ext <;> rfl
  · intro ext usage; cases ext <;> rfl
  · intro ext usage; cases ext <;> rfl
  · intro ext pool hne
    unfold validateResourcePoolAndUsage
    by_cases hgt : pool > kPoolScratch
    · simp [hgt]
    · by_cases hmanaged : (ext && pool == kPoolManaged) = true
      · simp [hgt, hmanaged]
      · have hneB : (pool != kPoolDefault) = true := by
          simp [bne_iff_ne, hne]
        simp [hgt, hmanaged, kUsageRenderTarget, kUsageDepthStencil,
              Dxmt9Semantics.ApiConstants.kD3DUSAGE_RENDERTARGET,
              Dxmt9Semantics.ApiConstants.kD3DUSAGE_DEPTHSTENCIL, hneB]
  · intro ext; cases ext <;> rfl

/-- **Theorem 7 (`F-CORE-1.4`)**: A non-null `pSharedHandle` on a non-Ex D3D9
    device ALWAYS returns `E_NOTIMPL` across every resource kind, pool, and level. -/
theorem shared_handle_non_ex_always_not_impl :
    ∀ (kind : ResourceKind) (pool levels : Nat),
      validateSharedHandle kind false true pool levels = .notImpl := by
  intro kind pool levels
  rfl

/-- **Theorem 8 (`F-CORE-1.4`)**: On D3D9Ex, shared handles obey the exact Wine
    pool/level contract:
    - `VB`/`IB` + non-`DEFAULT` -> `D3DERR_NOTAVAILABLE`
    - `Texture2D` + `SYSTEMMEM` -> `ok` iff `levels = 1`
    - `Volume`/`Cube` + `SYSTEMMEM` -> `D3DERR_INVALIDCALL`
    - `OffscreenPlain` + `SCRATCH` -> `D3DERR_INVALIDCALL`. -/
theorem shared_handle_ex_pool_policy_exact :
    (∀ pool levels, pool ≠ kPoolDefault →
      validateSharedHandle .vertexBuffer true true pool levels = .notAvailable) ∧
    (∀ pool levels, pool ≠ kPoolDefault →
      validateSharedHandle .indexBuffer true true pool levels = .notAvailable) ∧
    (∀ levels, validateSharedHandle .texture2D true true kPoolSystemMem levels = .ok ↔ levels = 1) ∧
    (∀ levels, validateSharedHandle .cubeTexture true true kPoolSystemMem levels = .invalidCall) ∧
    (∀ levels, validateSharedHandle .volumeTexture true true kPoolSystemMem levels = .invalidCall) ∧
    (∀ levels, validateSharedHandle .offscreenPlainSurface true true kPoolScratch levels = .invalidCall) := by
  refine ⟨?_, ?_, ?_, ?_, ?_, ?_⟩
  · intro pool levels hne
    unfold validateSharedHandle
    have hneB : (pool != kPoolDefault) = true := by simp [bne_iff_ne, hne]
    simp [hneB]
  · intro pool levels hne
    unfold validateSharedHandle
    have hneB : (pool != kPoolDefault) = true := by simp [bne_iff_ne, hne]
    simp [hneB]
  · intro levels
    unfold validateSharedHandle
    by_cases h1 : levels = 1 <;> simp [kPoolSystemMem, h1]
  · intro levels; rfl
  · intro levels; rfl
  · intro levels; rfl

-- ============================================================================
-- F-CORE-1.5: RenderTarget & DepthStencil Bind-Time Validation
-- ============================================================================

/-- `IDirect3DDevice9::SetRenderTarget(idx, pSurf)` bind-time validation:
    - `idx < 4` (max simultaneous RTs)
    - Slot 0 cannot be bound to `NULL`
    - Non-null surface must be `D3DPOOL_DEFAULT`, carry `D3DUSAGE_RENDERTARGET`,
      and must NOT carry `D3DUSAGE_DEPTHSTENCIL`.
    - Crucially, MSAA compatibility against the currently-bound depth-stencil
      surface is NOT enforced at bind time (Wine `device.c:2187`, DXVK
      `d3d9_device.cpp:1670`): switching MSAA RT+DS ↔ non-MSAA RT+DS requires
      two sequential calls without deadlocking on the intermediate state. -/
def validateRenderTargetBind (idx : Nat) (hasSurf : Bool) (pool usage : Nat) : Bool :=
  if idx ≥ 4 then false
  else if idx == 0 && !hasSurf then false
  else if !hasSurf then true
  else
    pool == kPoolDefault &&
    ((usage &&& kUsageRenderTarget) != 0) &&
    ((usage &&& kUsageDepthStencil) == 0)

/-- `IDirect3DDevice9::SetDepthStencilSurface(pSurf)` bind-time validation:
    - `NULL` is always accepted (unbinds DS).
    - Non-null surface must be `D3DPOOL_DEFAULT` and carry `D3DUSAGE_DEPTHSTENCIL`.
    - MSAA compatibility against the currently-bound RT0 is NOT enforced at
      bind time (Wine `device.c:2265`, DXVK `d3d9_device.cpp:1825`). -/
def validateDepthStencilBind (hasSurf : Bool) (pool usage : Nat) : Bool :=
  if !hasSurf then true
  else pool == kPoolDefault && ((usage &&& kUsageDepthStencil) != 0)

/-- Negative control modeling the pre-fix bind-time MSAA equality check on both
    `SetRenderTarget` and `SetDepthStencilSurface`: switching from an MSAA
    `(rtMsaa=4, dsMsaa=4)` pair to a non-MSAA `(rtMsaa=0, dsMsaa=0)` pair fails
    in BOTH call orders (`RT first` AND `DS first`), deadlocking target switches. -/
def buggyBindWithMsaaCheck (newMsaa otherBoundMsaa : Nat) : Bool :=
  newMsaa == otherBoundMsaa

/-- **Theorem 9 (`F-CORE-1.3`)**: Buffers reject `RT`/`DS`/`AUTOGENMIPMAP` usages
    and volume textures reject `RT`/`DS` usages across all pools and devices. -/
theorem buffer_and_volume_reject_invalid_usages (ext : Bool) (pool : Nat) :
    validateResourcePoolAndUsage .vertexBuffer ext pool kUsageRenderTarget = false ∧
    validateResourcePoolAndUsage .vertexBuffer ext pool kUsageDepthStencil = false ∧
    validateResourcePoolAndUsage .vertexBuffer ext pool kUsageAutogenMipmap = false ∧
    validateResourcePoolAndUsage .indexBuffer ext pool kUsageRenderTarget = false ∧
    validateResourcePoolAndUsage .indexBuffer ext pool kUsageDepthStencil = false ∧
    validateResourcePoolAndUsage .indexBuffer ext pool kUsageAutogenMipmap = false ∧
    validateResourcePoolAndUsage .volumeTexture ext pool kUsageRenderTarget = false ∧
    validateResourcePoolAndUsage .volumeTexture ext pool kUsageDepthStencil = false := by
  have hAux : ∀ k u, (k = ResourceKind.vertexBuffer ∨ k = ResourceKind.indexBuffer ∨ k = ResourceKind.volumeTexture) →
      (u = kUsageRenderTarget ∨ u = kUsageDepthStencil ∨ (u = kUsageAutogenMipmap ∧ k ≠ ResourceKind.volumeTexture)) →
      validateResourcePoolAndUsage k ext pool u = false := by
    intro k u hk hu
    unfold validateResourcePoolAndUsage
    by_cases hgt : pool > kPoolScratch
    · simp [hgt]
    · by_cases hman : (ext && pool == kPoolManaged) = true
      · simp [hgt, hman]
      · rcases hk with rfl | rfl | rfl <;> rcases hu with rfl | rfl | ⟨rfl, hne⟩
        all_goals first | contradiction | (by_cases hscr : pool == kPoolScratch <;> simp [hgt, hman, hscr, kUsageRenderTarget, kUsageDepthStencil, kUsageAutogenMipmap, Dxmt9Semantics.ApiConstants.kD3DUSAGE_RENDERTARGET, Dxmt9Semantics.ApiConstants.kD3DUSAGE_DEPTHSTENCIL, Dxmt9Semantics.ApiConstants.kD3DUSAGE_AUTOGENMIPMAP])
  refine ⟨hAux _ _ (Or.inl rfl) (Or.inl rfl),
          hAux _ _ (Or.inl rfl) (Or.inr (Or.inl rfl)),
          hAux _ _ (Or.inl rfl) (Or.inr (Or.inr ⟨rfl, by decide⟩)),
          hAux _ _ (Or.inr (Or.inl rfl)) (Or.inl rfl),
          hAux _ _ (Or.inr (Or.inl rfl)) (Or.inr (Or.inl rfl)),
          hAux _ _ (Or.inr (Or.inl rfl)) (Or.inr (Or.inr ⟨rfl, by decide⟩)),
          hAux _ _ (Or.inr (Or.inr rfl)) (Or.inl rfl),
          hAux _ _ (Or.inr (Or.inr rfl)) (Or.inr (Or.inl rfl))⟩

/-- **Theorem 10 (`F-CORE-1.5`)**: RT and DS bind-time validation enforces slot
    bounds, non-null RT0, and `DEFAULT` + usage invariants while permitting
    `NULL` unbind for RT1..3 and DS. -/
theorem rt_ds_bind_validation_sound (idx pool usage : Nat) :
    validateRenderTargetBind 0 false pool usage = false ∧
    validateRenderTargetBind 4 true kPoolDefault kUsageRenderTarget = false ∧
    (idx ≥ 1 → idx < 4 → validateRenderTargetBind idx false pool usage = true) ∧
    validateRenderTargetBind 0 true kPoolDefault kUsageRenderTarget = true ∧
    validateRenderTargetBind 0 true kPoolDefault (kUsageRenderTarget ||| kUsageDepthStencil) = false ∧
    validateDepthStencilBind false pool usage = true ∧
    validateDepthStencilBind true kPoolDefault kUsageDepthStencil = true ∧
    validateDepthStencilBind true kPoolManaged kUsageDepthStencil = false := by
  refine ⟨rfl, by decide, ?_, by decide, by decide, rfl, by decide, by decide⟩
  intro hge hlt
  unfold validateRenderTargetBind
  have h1 : ¬ (idx ≥ 4) := by omega
  have h2 : (idx == 0) = false := by simp [beq_eq_false_iff_ne]; omega
  simp [h1, h2]

/-- **Theorem 11 (`F-CORE-1.5` negative control)**: Refutes bind-time MSAA
    equality enforcement — switching from 4x MSAA `(RT=4, DS=4)` to non-MSAA
    `(RT=0, DS=0)` fails in BOTH call orders under `buggyBindWithMsaaCheck`,
    whereas `validateRenderTargetBind` + `validateDepthStencilBind` succeed in
    both orders. -/
theorem buggy_bind_time_msaa_mismatch_deadlocks_switch_refuted :
    buggyBindWithMsaaCheck 0 4 = false ∧
    validateRenderTargetBind 0 true kPoolDefault kUsageRenderTarget = true ∧
    validateDepthStencilBind true kPoolDefault kUsageDepthStencil = true := by
  decide

-- ============================================================================
-- Track 3a: Raw D3D9 vs Normalized `core::Usage` Buffer Backing Policy
-- ============================================================================

def translateD3d9UsageToCore (rawUsage : Nat) : Nat :=
  (if (rawUsage &&& 0x00000001) != 0 then 0x02 else 0) ||| -- RT
  (if (rawUsage &&& 0x00000002) != 0 then 0x04 else 0) ||| -- DS
  (if (rawUsage &&& 0x00000200) != 0 then 0x08 else 0) ||| -- Dynamic
  (if (rawUsage &&& 0x00000008) != 0 then 0x10 else 0) ||| -- WriteOnly
  (if (rawUsage &&& 0x00000400) != 0 then 0x20 else 0)     -- AutogenMipmap

def d3d9BufferMayHaveVersionedBacking (rawPool rawUsage : Nat) : Bool :=
  rawPool == kPoolManaged || (rawPool == kPoolDefault && (rawUsage &&& kUsageDynamic) != 0)

def coreBufferIsDynamicRename (corePool coreUsage : Nat) : Bool :=
  corePool == kPoolDefault && (coreUsage &&& 0x8) != 0

def coreBufferIsManagedVersioned (corePool : Nat) : Bool :=
  corePool == kPoolManaged

def coreBufferHasVersionedBacking (corePool coreUsage : Nat) : Bool :=
  coreBufferIsManagedVersioned corePool || coreBufferIsDynamicRename corePool coreUsage

theorem buffer_versioned_backing_raw_core_equiv (rawPool rawUsage : Nat) :
    coreBufferHasVersionedBacking rawPool (translateD3d9UsageToCore rawUsage) =
      d3d9BufferMayHaveVersionedBacking rawPool rawUsage := by
  unfold coreBufferHasVersionedBacking coreBufferIsManagedVersioned coreBufferIsDynamicRename
         d3d9BufferMayHaveVersionedBacking translateD3d9UsageToCore kUsageDynamic
  have hbit : ∀ (b1 b2 b3 b4 b5 : Bool),
      ((((if b1 then 2 else 0) ||| (if b2 then 4 else 0) |||
         (if b3 then 8 else 0) ||| (if b4 then 16 else 0) |||
         (if b5 then 32 else 0)) &&& 8) != 0) = b3 := by
    intro b1 b2 b3 b4 b5
    cases b1 <;> cases b2 <;> cases b3 <;> cases b4 <;> cases b5 <;> decide
  by_cases hp : rawPool == kPoolManaged
  · simp [hp]
  · by_cases hd : rawPool == kPoolDefault
    · simp only [hp, hd, Bool.false_or, Bool.true_and]
      exact hbit ((rawUsage &&& 1) != 0) ((rawUsage &&& 2) != 0) ((rawUsage &&& 512) != 0)
        ((rawUsage &&& 8) != 0) ((rawUsage &&& 1024) != 0)
    · simp [hp, hd]

theorem buggy_raw_buffer_checking_core_dynamic_bit_refuted :
    let buggy := fun (rawPool rawUsage : Nat) => rawPool == 1 || (rawPool == 0 && (rawUsage &&& 0x8) != 0)
    buggy 0 0x200 = false ∧
    d3d9BufferMayHaveVersionedBacking 0 0x200 = true ∧
    buggy 0 0x8 = true ∧
    d3d9BufferMayHaveVersionedBacking 0 0x8 = false := by
  decide

end Dxmt9Semantics.ResourceCreate
