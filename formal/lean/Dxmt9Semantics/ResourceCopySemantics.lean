/-!
# Phase B.3: Resource Pool / Usage / Copy Matrix & `UpdateTexture` Mip-Chain Soundness (`R-VERIF-25`)

Independent D3D9 (`Sem_D3D9`) vs Metal (`Sem_Metal`) resource pool, UMA storage
mode, copy-operation pool-pair compatibility matrix (`UpdateTexture`,
`UpdateSurface`, `StretchRect`, `GetRenderTargetData`), and `UpdateTexture`
mip-chain sub-level alignment proofs.
-/

namespace Dxmt9Semantics.ResourceCopy

-- ============================================================================
-- Pool / Usage / Copy Compatibility Matrix (`R-VERIF-25.1`–`25.2`)
-- ============================================================================

inductive D3dPool where
  | default   -- 0
  | managed   -- 1
  | systemMem -- 2
  | scratch   -- 3
  deriving DecidableEq, Repr

def d3dPoolOfNat? : Nat → Option D3dPool
  | 0 => some .default
  | 1 => some .managed
  | 2 => some .systemMem
  | 3 => some .scratch
  | _ => none

inductive MetalStorageMode where
  | shared     -- 0 (MTLResourceStorageModeShared)
  | gpuPrivate -- 32 (MTLResourceStorageModePrivate)
  deriving DecidableEq, Repr

inductive CopyOp where
  | updateTexture       -- 0: SYSTEMMEM -> DEFAULT
  | updateSurface       -- 1: SYSTEMMEM -> DEFAULT
  | stretchRect         -- 2: DEFAULT   -> DEFAULT
  | getRenderTargetData -- 3: DEFAULT   -> SYSTEMMEM
  deriving DecidableEq, Repr

/-- Apple Silicon UMA pool/usage → Metal storage mode (`R-BACK-5.7`,
    `dxmt9::convert::toResourceOptions`). -/
def toMetalStorageMode (pool : D3dPool) (isDynamic : Bool) : MetalStorageMode :=
  match pool with
  | .systemMem | .scratch | .managed => .shared
  | .default => if isDynamic then .shared else .gpuPrivate

/-- D3D9 CPU-lockable pool/usage requirement (`Sem_D3D9`):
    `SYSTEMMEM`, `SCRATCH`, `MANAGED`, and `DEFAULT + DYNAMIC` require CPU
    direct accessibility on Apple Silicon UMA (`StorageModeShared`). -/
def semD3d9RequiresCpuAccess (pool : D3dPool) (isDynamic : Bool) : Bool :=
  match pool with
  | .systemMem | .scratch | .managed => true
  | .default => isDynamic

theorem storage_mode_preserves_cpu_access (pool : D3dPool) (isDynamic : Bool) :
    (toMetalStorageMode pool isDynamic == .shared) = semD3d9RequiresCpuAccess pool isDynamic := by
  cases pool <;> cases isDynamic <;> rfl

/-- Independent D3D9 copy-operation pool-pair compatibility matrix (`Sem_D3D9`):
    - `UpdateTexture`:       `SYSTEMMEM -> DEFAULT`
    - `UpdateSurface`:       `SYSTEMMEM -> DEFAULT`
    - `StretchRect`:         `DEFAULT   -> DEFAULT`
    - `GetRenderTargetData`: `DEFAULT   -> SYSTEMMEM` -/
def copyOpPoolsValid (op : CopyOp) (srcPool dstPool : D3dPool) : Bool :=
  match op with
  | .updateTexture       => srcPool == .systemMem && dstPool == .default
  | .updateSurface       => srcPool == .systemMem && dstPool == .default
  | .stretchRect         => srcPool == .default   && dstPool == .default
  | .getRenderTargetData => srcPool == .default   && dstPool == .systemMem

/-- **R-VERIF-25.2**: Copy-operation pool compatibility invariants:
    - `SCRATCH` and `MANAGED` are never valid endpoints for any device copy op.
    - `UpdateTexture` and `UpdateSurface` strictly require `SYSTEMMEM -> DEFAULT`.
    - `GetRenderTargetData` is the exact pool transpose of `UpdateSurface`. -/
theorem copy_op_pool_matrix_laws (op : CopyOp) (src dst : D3dPool) :
    (copyOpPoolsValid op src dst = true →
      src ≠ .scratch ∧ dst ≠ .scratch ∧ src ≠ .managed ∧ dst ≠ .managed) ∧
    (copyOpPoolsValid .getRenderTargetData src dst = copyOpPoolsValid .updateSurface dst src) := by
  cases op <;> cases src <;> cases dst <;> decide

-- ============================================================================
-- `UpdateTexture` Mip-Chain Sub-Level Alignment (`R-VERIF-25.3`)
-- ============================================================================

def mipDim (base level : Nat) : Nat :=
  max 1 (base >>> level)

private theorem shift_right_add (n a b : Nat) :
    (n >>> a) >>> b = n >>> (a + b) := by
  simp [Nat.shiftRight_eq_div_pow, Nat.div_div_eq_div_mul, Nat.pow_add]

/-- Stepping a mip chain by `l` levels from an already-clamped level `k` gives
    the exact same dimension as stepping directly by `k + l` levels. -/
theorem mipDim_step (base k l : Nat) :
    mipDim (mipDim base k) l = mipDim base (k + l) := by
  unfold mipDim
  by_cases h0 : base >>> k = 0
  · have hmax : max 1 (base >>> k) = 1 := by omega
    rw [hmax]
    have hkl : base >>> (k + l) = 0 := by
      rw [← shift_right_add, h0]
      simp [Nat.shiftRight_eq_div_pow]
    rw [hkl]
    cases l with
    | zero => rfl
    | succ l' =>
      have hpow : 1 < 2 ^ (l' + 1) := by
        have h2 := Nat.lt_two_pow_self (n := l' + 1)
        omega
      have h1 : 1 >>> (l' + 1) = 0 := by
        rw [Nat.shiftRight_eq_div_pow]
        exact Nat.div_eq_of_lt hpow
      rw [h1]
  · have hge : 1 ≤ base >>> k := Nat.pos_of_ne_zero h0
    have hmax : max 1 (base >>> k) = base >>> k := Nat.max_eq_right hge
    rw [hmax, shift_right_add]

structure UpdateTextureMipPlan where
  srcBase : Nat
  dstBase : Nat
  copyLevels : Nat
  deriving DecidableEq, Repr

/-- Structurally recursive search over `remaining` mip levels starting at `idx`. -/
def findMatchingMipAux (baseW baseH baseD targetW targetH targetD idx : Nat) :
    Nat → Option Nat
  | 0 => none
  | remaining + 1 =>
    if mipDim baseW idx == targetW && mipDim baseH idx == targetH &&
       mipDim baseD idx == targetD then
      some idx
    else
      findMatchingMipAux baseW baseH baseD targetW targetH targetD (idx + 1) remaining

/-- Production `resolveUpdateTextureMipPlan`: handles equal-size, smaller-source
    mip-tail streaming (`src` into `dst[dstBase..]`), and larger-source top-drop
    (`src[srcBase..]` into `dst`), matching D3D9 `IDirect3DDevice9::UpdateTexture`. -/
def resolveUpdateTextureMipPlan
    (srcW srcH srcD srcLevels dstW dstH dstD dstLevels : Nat) :
    Option UpdateTextureMipPlan :=
  if srcW == 0 || srcH == 0 || srcD == 0 || dstW == 0 || dstH == 0 || dstD == 0 ||
     srcLevels == 0 || dstLevels == 0 then
    none
  else if srcW == dstW && srcH == dstH && srcD == dstD then
    some ⟨0, 0, min srcLevels dstLevels⟩
  else if srcW ≤ dstW && srcH ≤ dstH && srcD ≤ dstD then
    match findMatchingMipAux dstW dstH dstD srcW srcH srcD 0 dstLevels with
    | some dstBase =>
      let count := min srcLevels (dstLevels - dstBase)
      if count > 0 then some ⟨0, dstBase, count⟩ else none
    | none => none
  else if dstW ≤ srcW && dstH ≤ srcH && dstD ≤ srcD then
    match findMatchingMipAux srcW srcH srcD dstW dstH dstD 0 srcLevels with
    | some srcBase =>
      let count := min (srcLevels - srcBase) dstLevels
      if count > 0 then some ⟨srcBase, 0, count⟩ else none
    | none => none
  else
    none

private theorem findMatchingMipAux_sound
    (baseW baseH baseD targetW targetH targetD idx remaining lvl : Nat)
    (h : findMatchingMipAux baseW baseH baseD targetW targetH targetD idx remaining = some lvl) :
    lvl < idx + remaining ∧
    mipDim baseW lvl = targetW ∧ mipDim baseH lvl = targetH ∧ mipDim baseD lvl = targetD := by
  induction remaining generalizing idx with
  | zero => cases h
  | succ rem ih =>
    dsimp only [findMatchingMipAux] at h
    split at h
    · rename_i hmatch
      cases h
      simp only [Bool.and_eq_true, beq_iff_eq] at hmatch
      exact ⟨by omega, hmatch.1.1, hmatch.1.2, hmatch.2⟩
    · have ⟨hlt, hw, hh, hd⟩ := ih (idx + 1) h
      exact ⟨by omega, hw, hh, hd⟩

/-- **R-VERIF-25.3**: Whenever `resolveUpdateTextureMipPlan` succeeds, every
    copied mip level `l < copyLevels` stays strictly within both `srcLevels` and
    `dstLevels` AND has bit-exact matching `(W, H, D)` dimensions on both
    source and destination textures (guaranteeing Metal `copyFromTexture` never
    clips or goes out of bounds). -/
theorem update_texture_mip_plan_sound
    (srcW srcH srcD srcLevels dstW dstH dstD dstLevels : Nat)
    (plan : UpdateTextureMipPlan)
    (hplan : resolveUpdateTextureMipPlan srcW srcH srcD srcLevels dstW dstH dstD dstLevels = some plan) :
    plan.copyLevels > 0 ∧
    plan.srcBase + plan.copyLevels ≤ srcLevels ∧
    plan.dstBase + plan.copyLevels ≤ dstLevels ∧
    ∀ l, l < plan.copyLevels →
      mipDim srcW (plan.srcBase + l) = mipDim dstW (plan.dstBase + l) ∧
      mipDim srcH (plan.srcBase + l) = mipDim dstH (plan.dstBase + l) ∧
      mipDim srcD (plan.srcBase + l) = mipDim dstD (plan.dstBase + l) := by
  unfold resolveUpdateTextureMipPlan at hplan
  split at hplan
  · cases hplan
  · rename_i hnonzero
    simp only [Bool.or_eq_true, beq_iff_eq, not_or] at hnonzero
    have hsW : srcW > 0 := by omega
    have hsH : srcH > 0 := by omega
    have hsD : srcD > 0 := by omega
    have hdW : dstW > 0 := by omega
    have hdH : dstH > 0 := by omega
    have hdD : dstD > 0 := by omega
    have hsL : srcLevels > 0 := by omega
    have hdL : dstLevels > 0 := by omega
    split at hplan
    · rename_i heq
      cases hplan
      simp only [Bool.and_eq_true, beq_iff_eq] at heq
      rcases heq with ⟨⟨hw, hh⟩, hd⟩
      refine ⟨by dsimp only; omega, by dsimp only; omega, by dsimp only; omega, ?_⟩
      intro l _
      simp [hw, hh, hd]
    · split at hplan
      · cases hf : findMatchingMipAux dstW dstH dstD srcW srcH srcD 0 dstLevels with
        | none => rw [hf] at hplan; cases hplan
        | some dstBase =>
          rw [hf] at hplan
          have ⟨hdbLt, hw, hh, hd⟩ := findMatchingMipAux_sound _ _ _ _ _ _ _ _ _ hf
          dsimp only at hplan
          split at hplan
          · cases hplan
            refine ⟨by dsimp only; omega, by dsimp only; omega, by dsimp only; omega, ?_⟩
            intro l _
            have h0w : mipDim srcW (0 + l) = mipDim (mipDim dstW dstBase) l := by
              simp [hw]
            have h0h : mipDim srcH (0 + l) = mipDim (mipDim dstH dstBase) l := by
              simp [hh]
            have h0d : mipDim srcD (0 + l) = mipDim (mipDim dstD dstBase) l := by
              simp [hd]
            rw [h0w, h0h, h0d, mipDim_step, mipDim_step, mipDim_step]
            exact ⟨rfl, rfl, rfl⟩
          · cases hplan
      · split at hplan
        · cases hf : findMatchingMipAux srcW srcH srcD dstW dstH dstD 0 srcLevels with
          | none => rw [hf] at hplan; cases hplan
          | some srcBase =>
            rw [hf] at hplan
            have ⟨hsbLt, hw, hh, hd⟩ := findMatchingMipAux_sound _ _ _ _ _ _ _ _ _ hf
            dsimp only at hplan
            split at hplan
            · cases hplan
              refine ⟨by dsimp only; omega, by dsimp only; omega, by dsimp only; omega, ?_⟩
              intro l _
              have h0w : mipDim dstW (0 + l) = mipDim (mipDim srcW srcBase) l := by
                simp [hw]
              have h0h : mipDim dstH (0 + l) = mipDim (mipDim srcH srcBase) l := by
                simp [hh]
              have h0d : mipDim dstD (0 + l) = mipDim (mipDim srcD srcBase) l := by
                simp [hd]
              rw [h0w, h0h, h0d, mipDim_step, mipDim_step, mipDim_step]
              exact ⟨rfl, rfl, rfl⟩
            · cases hplan
        · cases hplan

/-- Concrete witness: streaming a `128x128` 2-level mip tail into a `512x512`
    10-level texture resolves cleanly to `dstBase = 2, copyLevels = 2` (which
    the pre-fix `dxmt9_direct_metal_ops.mm:445` equality check rejected!). -/
theorem update_texture_mip_tail_streaming_witness :
    resolveUpdateTextureMipPlan 128 128 1 2 512 512 1 10 = some ⟨0, 2, 2⟩ := by
  decide

def isCopyOpPoolPairValidOrd (op : CopyOp) (srcPool dstPool : Nat) : Bool :=
  match op with
  | .updateTexture       => srcPool == 2 && dstPool == 0
  | .updateSurface       => srcPool == 2 && dstPool == 0
  | .stretchRect         => srcPool == 0 && dstPool == 0
  | .getRenderTargetData => srcPool == 0 && dstPool == 2

theorem isCopyOpPoolPairValidOrd_eq_copyOpPoolsValid
    (op : CopyOp) (src dst : D3dPool) :
    let poolToNat := fun p : D3dPool =>
      match p with | .default => 0 | .managed => 1 | .systemMem => 2 | .scratch => 3
    isCopyOpPoolPairValidOrd op (poolToNat src) (poolToNat dst) = copyOpPoolsValid op src dst := by
  cases op <;> cases src <;> cases dst <;> decide

def mipDimClamped (base level : Nat) : Nat :=
  if level >= 32 then 1
  else
    let v := base >>> level
    if v > 0 then v else 1

theorem mipDimClamped_ge_one (base level : Nat) :
    mipDimClamped base level ≥ 1 := by
  unfold mipDimClamped
  split
  · omega
  · dsimp only
    split <;> omega

end Dxmt9Semantics.ResourceCopy
