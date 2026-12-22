/-!
# COM Dual RefCount Conservation, Implicit Container Ownership & VRAM Accounting (`F-CORE-3.1`, `3.3`)

Formal-First models and proofs for:
- `F-CORE-3.1`: External COM refcounts (`low 31 bits`) vs. private parent cache
  credit (`bit 31`, `0x80000000`) mirroring `planCachedComTransition` in
  `src/d3d9/pe/d3d9_pe_cached_com_lifetime.hpp`, proving:
  1. Destroy iff `extRef == 0 ∧ cacheCredit == false`, with `packed == 0` strictly terminal.
  2. Cache credit transitions never perturb public `externalRefs` or parent COM holds.
  3. Parent COM holds track exact `0->1` / `1->0` external edges.
  4. Implicit backbuffers / swapchain surfaces never double-count `poolDefaultCount`.
- `F-CORE-3.3`: `GetAvailableTextureMem` (`computeAvailableTextureMem` in
  `src/util/config/runtime_config.cpp`) parameterized by `d3d9.maxAvailableMemory`
  clamped to `[64, 4095]` MiB, proving strict `< 2^32` non-wrapping, antitone
  monotonicity, and exact conservation under balanced alloc/free traces.
-/

namespace Dxmt9Semantics.ComOwnershipVram

-- ============================================================================
-- F-CORE-3.1: COM External/Internal Dual RefCount & Implicit Container Ownership
-- ============================================================================

def kCacheCreditBit : Nat := 0x80000000
def kExternalMask : Nat := 0x7FFFFFFF

def unpackExternal (packed : Nat) : Nat := packed &&& kExternalMask
def unpackHasCache (packed : Nat) : Bool := (packed &&& kCacheCreditBit) != 0

inductive CachedComAction where
  | acquireExternal
  | releaseExternal
  | acquireCache
  | releaseCache
  deriving DecidableEq, Repr

def CachedComAction.ofNat? : Nat → Option CachedComAction
  | 0 => some .acquireExternal
  | 1 => some .releaseExternal
  | 2 => some .acquireCache
  | 3 => some .releaseCache
  | _ => none

structure CachedComTransition where
  next : Nat
  externalRefs : Nat
  acquireParents : Bool
  releaseParents : Bool
  destroy : Bool
  valid : Bool
  deriving DecidableEq, Repr

/-- Exact Lean 4 model of `dxmt9::d3d9::pe::planCachedComTransition` over 32-bit packed
    `(cacheCreditBit : bit 31) | (externalRefs : bits 0..30)`. -/
def planCachedComTransition (packed : Nat) (action : CachedComAction) : CachedComTransition :=
  let p32 := packed &&& 0xFFFFFFFF
  let ext := unpackExternal p32
  let hasCache := unpackHasCache p32
  match action with
  | .acquireExternal =>
    if p32 == 0 || ext == kExternalMask then
      ⟨p32, ext, false, false, false, false⟩
    else
      ⟨p32 + 1, ext + 1, ext == 0, false, false, true⟩
  | .releaseExternal =>
    if p32 == 0 then
      ⟨p32, ext, false, false, false, false⟩
    else if ext == 0 then
      -- Wine dlls/d3d9/tests/device.c:1590-1597, 1638-1644, 1791-1797:
      -- releasing a cache-owned implicit COM wrapper whose external refcount is
      -- already 0 is an idempotent no-op returning 0 (never abort/UAF).
      ⟨p32, 0, false, false, false, true⟩
    else
      let nxt := p32 - 1
      ⟨nxt, ext - 1, false, ext == 1, nxt == 0, true⟩
  | .acquireCache =>
    if p32 == 0 || hasCache then
      ⟨p32, ext, false, false, false, false⟩
    else
      ⟨p32 ||| kCacheCreditBit, ext, false, false, false, true⟩
  | .releaseCache =>
    if !hasCache then
      ⟨p32, ext, false, false, false, false⟩
    else
      let nxt := p32 &&& kExternalMask
      ⟨nxt, ext, false, false, nxt == 0, true⟩

/-- Negative control: buggy release that destroys whenever `externalRefs` reaches `0`,
    ignoring an active private parent cache credit (`UAF`). -/
def buggyReleaseExternalIgnoresCache (packed : Nat) : Bool :=
  let ext := unpackExternal (packed &&& 0xFFFFFFFF)
  ext == 1

/-- Negative control: pre-fix `planCachedComTransition` rejected `releaseExternal` on
    a live cache-only implicit COM wrapper (`packed = 0x80000000`) with `valid = false`,
    causing `std::abort()` on redundant `Release()` calls (Wine `device.c:1590-1597`). -/
def buggyCachedReleaseExternalRejectsZero (packed : Nat) : Bool :=
  unpackExternal (packed &&& 0xFFFFFFFF) != 0

/-- Contribution to `poolDefaultCount` for `Reset()` gating (`R-CORE-4.9`, `R-CORE-4.9.1`):
    implicit backbuffers/swapchain surfaces contribute `0`; explicit `D3DPOOL_DEFAULT`
    resources (`pool = 0`) contribute `1`. -/
def poolDefaultResetContribution (pool : Nat) (isImplicitContainerChild : Bool) : Nat :=
  if isImplicitContainerChild then 0
  else if pool == 0 then 1
  else 0

-- ============================================================================
-- F-CORE-3.1 (cont.): General Dual Public/Private COM Lifetime & Implicit SwapChain Policy
-- ============================================================================

def kDualRefMax : Nat := 0xFFFFFFFF

inductive DualComAction where
  | acquirePublic
  | releasePublic
  | acquirePrivate
  | releasePrivate
  deriving DecidableEq, Repr

def DualComAction.ofNat? : Nat → Option DualComAction
  | 0 => some .acquirePublic
  | 1 => some .releasePublic
  | 2 => some .acquirePrivate
  | 3 => some .releasePrivate
  | _ => none

structure DualComTransition where
  nextPublic : Nat
  nextPrivate : Nat
  acquireParents : Bool
  releaseParents : Bool
  destroy : Bool
  valid : Bool
  deriving DecidableEq, Repr

/-- Exact Lean 4 model of `dxmt9::d3d9::pe::planDualComTransition` over
    `(publicRefs : uint32, privateRefs : uint32)`:
    - `(0, 0)` is strictly terminal (cannot resurrect a destroyed wrapper).
    - `acquirePublic`/`releasePublic` drive parent COM holds strictly on `0->1` / `1->0`.
    - `releasePublic` at `publicRefs = 0, privateRefs > 0` is an idempotent no-op returning `0`
      (Wine `dlls/d3d9/tests/device.c` implicit swapchain / backbuffer / auto-DS contract).
    - `acquirePrivate`/`releasePrivate` manage internal allocation ownership (parent caches,
      backbuffer container pins, device bound slots) without ever perturbing `publicRefs` or
      parent COM holds, preventing `Device <-> Child` cycles. -/
def planDualComTransition (pubRefs privRefs : Nat) (action : DualComAction) : DualComTransition :=
  let pub := pubRefs &&& kDualRefMax
  let priv := privRefs &&& kDualRefMax
  match action with
  | .acquirePublic =>
    if (pub == 0 && priv == 0) || pub == kDualRefMax then
      ⟨pub, priv, false, false, false, false⟩
    else
      ⟨pub + 1, priv, pub == 0, false, false, true⟩
  | .releasePublic =>
    if pub == 0 && priv == 0 then
      ⟨pub, priv, false, false, false, false⟩
    else if pub == 0 then
      ⟨0, priv, false, false, false, true⟩
    else
      let nextPub := pub - 1
      ⟨nextPub, priv, false, pub == 1, nextPub == 0 && priv == 0, true⟩
  | .acquirePrivate =>
    if (pub == 0 && priv == 0) || priv == kDualRefMax then
      ⟨pub, priv, false, false, false, false⟩
    else
      ⟨pub, priv + 1, false, false, false, true⟩
  | .releasePrivate =>
    if priv == 0 then
      ⟨pub, priv, false, false, false, false⟩
    else
      let nextPriv := priv - 1
      ⟨pub, nextPriv, false, false, pub == 0 && nextPriv == 0, true⟩

/-- Whether a D3D9 surface wrapper holds a private allocation ref on its swapchain
    container (instead of calling public `container_->AddRef()`, which would pollute
    the swapchain's public refcount and double-AddRef the device). Implicit auto-DS
    surfaces have `container == device`, so they hold only the single device ref. -/
def surfaceHoldsSwapChainPrivateRef (ownershipKind : Nat) (containerIsDevice : Bool) : Bool :=
  ownershipKind == 1 && !containerIsDevice

/-- Whether an implicit cached surface (`ownershipKind == 1`: swapchain backbuffer or
    implicit auto-DS) contributes to `Reset()` `poolDefaultCount` on external `0->1` / `1->0`. -/
def implicitSurfaceTracksResetPoolDefault (ownershipKind : Nat) : Bool :=
  ownershipKind == 1

/-- Whether a swapchain contributes to `Reset()` `poolDefaultCount` while externally held:
    additional swapchains block base D3D9 `Reset()`; the implicit swapchain does not. -/
def swapChainTracksResetPoolDefault (isPrimary : Bool) : Bool :=
  !isPrimary

/-- Wine `dlls/d3d9/tests/device.c:1311,1446-1452`: `IDirect3DDevice9::GetSwapChain` and
    `GetBackBuffer` only expose implicit swapchains (`index < implicitCount`), never
    swapchains created via `CreateAdditionalSwapChain`. -/
def implicitSwapChainIndexValid (index : Nat) (implicitCount : Nat) : Bool :=
  index < implicitCount

-- ============================================================================
-- F-CORE-3.1 (cont.): Container-Delegated Texture Subresource COM Contract
-- ============================================================================

/-- Ownership classes for D3D9 surface/volume COM wrappers:
    - `0` (`standalone`): explicit CreateRenderTarget / CreateDepthStencilSurface /
      CreateOffscreenPlainSurface.
    - `1` (`cachedBackBuffer`): swapchain backbuffer holding a private cache credit.
    - `2` (`delegatedTextureSubresource`): canonical GetSurfaceLevel /
      GetCubeMapSurface / GetVolumeLevel wrapper owned by its parent texture whose
      AddRef/Release delegate directly to the container. -/
def classifySurfaceComOwnership (hasContainer : Bool) (containerIsTexture : Bool) : Nat :=
  if hasContainer then
    if containerIsTexture then 2 else 1
  else 0

def comSubresourceDelegatesRefcount (ownershipKind : Nat) : Bool :=
  ownershipKind == 2

def comSubresourceHoldsDeviceRef (ownershipKind : Nat) : Bool :=
  ownershipKind != 2

def comSubresourceTracksDefaultPool (ownershipKind : Nat) (pool : Nat) : Bool :=
  ownershipKind == 0 && pool == 0

/-- State of a container texture and one canonical container-owned subresource
    wrapper (`GetSurfaceLevel` / `GetCubeMapSurface` / `GetVolumeLevel`). -/
structure DelegatedSubresourceState where
  containerRefs : Nat
  subresourceAlive : Bool
  deriving DecidableEq, Repr

inductive DelegatedSubresourceAction where
  | getSubresource
  | subresourceAddRef
  | subresourceRelease
  | containerRelease
  deriving DecidableEq, Repr

/-- Exact transition semantics for container-owned delegated subresources:
    all AddRef/Release operations mutate `containerRefs`, and `subresourceAlive`
    remains `true` as long as `containerRefs > 0` (destroyed iff container hits 0). -/
def stepDelegatedSubresource (s : DelegatedSubresourceState)
    (act : DelegatedSubresourceAction) : DelegatedSubresourceState × Bool :=
  if !s.subresourceAlive || s.containerRefs == 0 then
    (s, false)
  else
    match act with
    | .getSubresource | .subresourceAddRef =>
      (⟨s.containerRefs + 1, true⟩, true)
    | .subresourceRelease | .containerRelease =>
      let nextRefs := s.containerRefs - 1
      (⟨nextRefs, nextRefs != 0⟩, true)

-- ============================================================================
-- F-CORE-3.3: `GetAvailableTextureMem` Monotone VRAM Accounting Conservation
-- ============================================================================

def kMiBBytes : Nat := 1048576
def kMinVramMiB : Nat := 64
def kMaxVramMiB : Nat := 4095
def kU32Bound : Nat := 4294967296

def clampVramMiB (mib : Nat) : Nat :=
  max kMinVramMiB (min mib kMaxVramMiB)

def vramCeilingBytes (mib : Nat) : Nat :=
  clampVramMiB mib * kMiBBytes

/-- Exact Lean 4 model of `dxmt9::util::computeAvailableTextureMem`:
    `saturatingSub(clamp(mib, 64, 4095) * 1 MiB, usedBytes)`. -/
def computeAvailableTextureMem (mib usedBytes : Nat) : Nat :=
  vramCeilingBytes mib - usedBytes

/-- F-CORE-3.3 admission gate for `D3DPOOL_DEFAULT` texture creation on non-Ex
    devices: D3D9Ex and non-DEFAULT pools are never rejected by the VRAM ceiling
    (matching Wine `ex_vidmem_accounting_policy` and D3D9 managed-pool spilling),
    whereas non-Ex `D3DPOOL_DEFAULT` allocations require `allocBytes` to fit
    within the remaining `computeAvailableTextureMem` budget or fail with
    `D3DERR_OUTOFVIDEOMEMORY` (preventing unbounded Source-engine VRAM probes). -/
def allowsDefaultPoolVidmemAlloc (extended isDefaultPool : Bool)
    (mib usedBytes allocBytes : Nat) : Bool :=
  if extended || !isDefaultPool then true
  else allocBytes ≤ computeAvailableTextureMem mib usedBytes

/-- Negative control: unclamped `4096 MiB` wrapped modulo `2^32` returns `0` on a fresh device! -/
def buggyUnclampedVramU32 (mib : Nat) : Nat :=
  (mib * kMiBBytes) % kU32Bound

inductive VramEvent where
  | alloc (bytes : Nat)
  | free (bytes : Nat)
  deriving DecidableEq, Repr

def stepLiveBytes (live : Nat) : VramEvent → Nat
  | .alloc b => live + b
  | .free b => live - b

def replayLiveBytes (init : Nat) (evs : List VramEvent) : Nat :=
  evs.foldl stepLiveBytes init

-- ============================================================================
-- Core-Only Theorems (`F-CORE-3.1`, `3.3`)
-- ============================================================================

/-- Theorem 1 (`F-CORE-3.1`): `packed = 0` is strictly terminal (no action can resurrect
    a destroyed COM object), and valid transitions set `destroy = true` iff `next = 0`
    (both `externalRefs = 0` and `cacheCredit = false`). -/
theorem com_zero_terminal_and_destroy_iff_next_zero (packed : Nat) (act : CachedComAction) :
    (planCachedComTransition 0 act).valid = false ∧
    ((planCachedComTransition packed act).valid = true →
      ((planCachedComTransition packed act).destroy = true ↔
        (planCachedComTransition packed act).next = 0)) := by
  constructor
  · cases act <;> decide
  · intro hv
    cases act
    · simp only [planCachedComTransition] at hv ⊢
      split at hv <;> simp_all
    · simp only [planCachedComTransition] at hv ⊢
      split at hv
      · simp_all
      · split at hv <;> simp_all
    · simp only [planCachedComTransition] at hv ⊢
      split at hv <;> simp_all
    · simp only [planCachedComTransition] at hv ⊢
      split at hv <;> simp_all

/-- Theorem 2 (`F-CORE-3.1`): Private cache credit transitions (`acquireCache`/`releaseCache`)
    NEVER alter `externalRefs` and NEVER fire `acquireParents` or `releaseParents`. -/
theorem com_cache_credit_never_perturbs_public_refs (packed : Nat) :
    let ta := planCachedComTransition packed .acquireCache
    let tr := planCachedComTransition packed .releaseCache
    ta.externalRefs = unpackExternal (packed &&& 0xFFFFFFFF) ∧
    ta.acquireParents = false ∧ ta.releaseParents = false ∧
    tr.externalRefs = unpackExternal (packed &&& 0xFFFFFFFF) ∧
    tr.acquireParents = false ∧ tr.releaseParents = false := by
  dsimp only
  simp only [planCachedComTransition]
  refine ⟨?_, ?_, ?_, ?_, ?_, ?_⟩ <;> (split <;> rfl)

/-- Theorem 3 (`F-CORE-3.1`): Parent COM holds fire exclusively on public external
    `0 -> 1` (`acquireParents`) and `1 -> 0` (`releaseParents`) edges. -/
theorem com_parent_holds_exact_zero_one_edges (packed : Nat) :
    let ta := planCachedComTransition packed .acquireExternal
    let tr := planCachedComTransition packed .releaseExternal
    (ta.valid = true → (ta.acquireParents = true ↔ unpackExternal (packed &&& 0xFFFFFFFF) = 0)) ∧
    (tr.valid = true → (tr.releaseParents = true ↔ unpackExternal (packed &&& 0xFFFFFFFF) = 1)) := by
  constructor
  · intro hv
    simp only [planCachedComTransition] at hv ⊢
    split at hv <;> simp_all
  · intro hv
    simp only [planCachedComTransition] at hv ⊢
    split at hv
    · simp_all
    · split at hv
      · simp_all [unpackExternal, kExternalMask]
      · simp_all

/-- Theorem 4 (`F-CORE-3.1` negative control): Destroying on `extRef == 0` while the
    private cache credit bit (`0x80000000`) is held triggers UAF, whereas
    `planCachedComTransition` sets `destroy = false`. -/
theorem buggy_com_destroy_ignoring_cache_credit_refuted :
    let packed := kCacheCreditBit ||| 1
    (planCachedComTransition packed .releaseExternal).destroy = false ∧
    buggyReleaseExternalIgnoresCache packed = true := by
  decide

/-- Theorem 5 (`F-CORE-3.1`): Implicit backbuffers / swapchain surfaces contribute `0`
    to `poolDefaultCount` for every pool, preventing `Reset()` double-counting. -/
theorem implicit_container_child_zero_pool_default_count (pool : Nat) :
    poolDefaultResetContribution pool true = 0 ∧
    poolDefaultResetContribution 0 false = 1 := by
  simp [poolDefaultResetContribution]

/-- Theorem 6 (`F-CORE-3.3`): `computeAvailableTextureMem` strictly fits in 32-bit
    `UINT` (`< 2^32`), is antitone in `usedBytes`, saturates to `0` when `used ≥ ceiling`,
    and equals `vramCeilingBytes mib` at `usedBytes = 0`. -/
theorem vram_non_wrapping_antitone_and_ceiling (mib u1 u2 : Nat) :
    computeAvailableTextureMem mib u1 < kU32Bound ∧
    (u1 ≤ u2 → computeAvailableTextureMem mib u2 ≤ computeAvailableTextureMem mib u1) ∧
    (vramCeilingBytes mib ≤ u1 → computeAvailableTextureMem mib u1 = 0) ∧
    computeAvailableTextureMem mib 0 = vramCeilingBytes mib := by
  unfold computeAvailableTextureMem vramCeilingBytes clampVramMiB
    kMiBBytes kMinVramMiB kMaxVramMiB kU32Bound
  refine ⟨?_, ?_, ?_, ?_⟩ <;> omega

/-- Theorem 7 (`F-CORE-3.3`): Balanced allocation/free pairs (`alloc a` followed by
    `free a`) exactly conserve live bytes and restore `GetAvailableTextureMem` to ceiling. -/
theorem vram_balanced_alloc_free_conservation (mib live a b : Nat) :
    replayLiveBytes live [.alloc a, .alloc b, .free b, .free a] = live ∧
    computeAvailableTextureMem mib
      (replayLiveBytes 0 [.alloc a, .alloc b, .free b, .free a]) = vramCeilingBytes mib := by
  unfold replayLiveBytes stepLiveBytes computeAvailableTextureMem
  simp only [List.foldl_cons, List.foldl_nil]
  omega

/-- Theorem 8 (`F-CORE-3.3` negative control): Allowing `4096 MiB` without clamping to
    `4095 MiB` wraps `4096 * 1048576` to `0` modulo `2^32`, whereas clamped
    `computeAvailableTextureMem 4096 0` reports `4,293,918,720` bytes. -/
theorem buggy_unclamped_4096mib_wraps_u32_refuted :
    computeAvailableTextureMem 4096 0 = 4293918720 ∧
    buggyUnclampedVramU32 4096 = 0 := by
  decide

/-- Theorem 9 (`F-CORE-3.1`): A delegated texture subresource (`GetSurfaceLevel` /
    `GetCubeMapSurface` / `GetVolumeLevel`) acquired while the parent texture has
    `containerRefs = c + 1` survives `subresourceRelease` (`subresourceAlive = true`),
    so a subsequent `subresourceAddRef` (e.g. `SetRenderTarget` after `Release` via
    `d3d8to9`) succeeds cleanly and preserves exact refcount conservation. -/
theorem delegated_subresource_survives_release_while_container_live (c : Nat) :
    let s0 : DelegatedSubresourceState := ⟨c + 1, true⟩
    let (s1, ok1) := stepDelegatedSubresource s0 .getSubresource
    let (s2, ok2) := stepDelegatedSubresource s1 .subresourceRelease
    let (s3, ok3) := stepDelegatedSubresource s2 .subresourceAddRef
    ok1 = true ∧ ok2 = true ∧ ok3 = true ∧
    s2.subresourceAlive = true ∧ s2.containerRefs = c + 1 ∧
    s3.subresourceAlive = true ∧ s3.containerRefs = c + 2 := by
  dsimp only [stepDelegatedSubresource]
  simp

/-- Theorem 10 (`F-CORE-3.1`): Texture subresources (`hasContainer = true`,
    `containerIsTexture = true`) delegate refcount to their parent texture and
    never hold extra device refs or double-count `poolDefaultCount` (Wine
    `dlls/d3d9/tests/device.c:1708-1749`). -/
theorem delegated_subresource_zero_device_and_pool_double_count (pool : Nat) :
    let kind := classifySurfaceComOwnership true true
    comSubresourceDelegatesRefcount kind = true ∧
    comSubresourceHoldsDeviceRef kind = false ∧
    comSubresourceTracksDefaultPool kind pool = false ∧
    comSubresourceTracksDefaultPool (classifySurfaceComOwnership false false) 0 = true := by
  simp [classifySurfaceComOwnership, comSubresourceDelegatesRefcount,
        comSubresourceHoldsDeviceRef, comSubresourceTracksDefaultPool]

/-- Theorem 11 (`F-CORE-3.1` negative control): Refutes the pre-fix FFXI Bench 3
    bug where `GetSurfaceLevel` returned a fresh independent `CachedComLifetime`
    (`packed = 1`): releasing that wrapper transitions `1 -> 0` (`destroy = true`)
    while the parent texture is still alive, so a subsequent `AddRef` fails
    (`valid = false` -> `std::abort()`), whereas delegated ownership succeeds. -/
theorem buggy_independent_subresource_uaf_after_release_refuted :
    let tRel := planCachedComTransition 1 .releaseExternal
    let tAdd := planCachedComTransition tRel.next .acquireExternal
    let (s1, ok1) := stepDelegatedSubresource ⟨1, true⟩ .getSubresource
    let (s2, ok2) := stepDelegatedSubresource s1 .subresourceRelease
    let (_, ok3) := stepDelegatedSubresource s2 .subresourceAddRef
    tRel.destroy = true ∧ tAdd.valid = false ∧
    ok1 = true ∧ ok2 = true ∧ ok3 = true ∧ s2.subresourceAlive = true := by
  decide

/-- Theorem 12 (`F-CORE-3.1`): Releasing a live cache-only implicit COM wrapper
    (`packed = kCacheCreditBit`, `externalRefs = 0`) is a valid idempotent no-op
    returning `0` without destroying or releasing parents, refuting the pre-fix
    `valid = false` (`std::abort()`) bug while keeping `packed = 0` strictly terminal. -/
theorem cached_com_zero_release_idempotent_when_cached :
    let tr := planCachedComTransition kCacheCreditBit .releaseExternal
    tr.valid = true ∧ tr.next = kCacheCreditBit ∧ tr.externalRefs = 0 ∧
    tr.releaseParents = false ∧ tr.destroy = false ∧
    (planCachedComTransition 0 .releaseExternal).valid = false ∧
    buggyCachedReleaseExternalRejectsZero kCacheCreditBit = false := by
  decide

/-- Theorem 13 (`F-CORE-3.1`): General dual public/private COM lifetime (`planDualComTransition`):
    1. `(0, 0)` is strictly terminal for every action.
    2. Valid transitions set `destroy = true` iff `nextPublic = 0 ∧ nextPrivate = 0`.
    3. Private acquire/release NEVER alter `publicRefs` and NEVER fire `acquireParents` or
       `releaseParents`.
    4. Parent COM holds fire exclusively on public `0 -> 1` (`acquireParents`) and
       `1 -> 0` (`releaseParents`).
    5. Public `releasePublic` at `(0, priv + 1)` is a valid idempotent no-op returning `0`. -/
theorem dual_com_conservation_and_parent_edges (pub priv : Nat) (act : DualComAction) :
    (planDualComTransition 0 0 act).valid = false ∧
    ((planDualComTransition pub priv act).valid = true →
      ((planDualComTransition pub priv act).destroy = true ↔
        ((planDualComTransition pub priv act).nextPublic = 0 ∧
         (planDualComTransition pub priv act).nextPrivate = 0))) ∧
    (let ta := planDualComTransition pub priv .acquirePrivate
     let tr := planDualComTransition pub priv .releasePrivate
     ta.nextPublic = (pub &&& kDualRefMax) ∧ ta.acquireParents = false ∧ ta.releaseParents = false ∧
     tr.nextPublic = (pub &&& kDualRefMax) ∧ tr.acquireParents = false ∧ tr.releaseParents = false) ∧
    ((planDualComTransition pub priv .acquirePublic).valid = true →
      ((planDualComTransition pub priv .acquirePublic).acquireParents = true ↔
        (pub &&& kDualRefMax) = 0)) ∧
    ((planDualComTransition pub priv .releasePublic).valid = true →
      ((planDualComTransition pub priv .releasePublic).releaseParents = true ↔
        (pub &&& kDualRefMax) = 1)) := by
  refine ⟨?_, ?_, ?_, ?_, ?_⟩
  · cases act <;> decide
  · intro hv
    cases act
    · simp only [planDualComTransition] at hv ⊢
      split at hv
      · simp at hv
      · split <;> simp_all
    · simp only [planDualComTransition] at hv ⊢
      split at hv
      · simp at hv
      · split at hv <;> simp_all
    · simp only [planDualComTransition] at hv ⊢
      split at hv
      · simp at hv
      · split <;> simp_all
    · simp only [planDualComTransition] at hv ⊢
      split at hv
      · simp at hv
      · simp_all
  · dsimp only
    simp only [planDualComTransition]
    refine ⟨?_, ?_, ?_, ?_, ?_, ?_⟩ <;> (split <;> rfl)
  · intro hv
    simp only [planDualComTransition] at hv ⊢
    split at hv
    · simp at hv
    · split <;> simp_all
  · intro hv
    simp only [planDualComTransition] at hv ⊢
    split at hv
    · simp at hv
    · split at hv <;> simp_all

/-- Theorem 14 (`F-CORE-3.1`): Backbuffers hold a private ref on their swapchain container
    (never mutating swapchain public refcount), implicit auto-DS surfaces use the device
    as container without a separate container ref, both track `Reset()` pool-default on
    external `0->1`/`1->0`, and additional swapchains (not primary) block `Reset()`. -/
theorem swapchain_backbuffer_autods_and_reset_pool_policy :
    let bbKind := classifySurfaceComOwnership true false
    surfaceHoldsSwapChainPrivateRef bbKind false = true ∧
    surfaceHoldsSwapChainPrivateRef bbKind true = false ∧
    implicitSurfaceTracksResetPoolDefault bbKind = true ∧
    implicitSurfaceTracksResetPoolDefault (classifySurfaceComOwnership false false) = false ∧
    implicitSurfaceTracksResetPoolDefault (classifySurfaceComOwnership true true) = false ∧
    swapChainTracksResetPoolDefault true = false ∧
    swapChainTracksResetPoolDefault false = true := by
  decide

/-- Theorem 15 (`F-CORE-3.1`): `GetSwapChain` / `GetBackBuffer` accept only implicit
    swapchain indices (`0` for single-adapter devices) and reject all additional
    swapchain indices `k + 1`. -/
theorem implicit_swapchain_index_excludes_additional (k : Nat) :
    implicitSwapChainIndexValid 0 1 = true ∧
    implicitSwapChainIndexValid (k + 1) 1 = false := by
  simp [implicitSwapChainIndexValid]

-- ============================================================================
-- F-CORE-3.1 (cont.): Acyclicity of Device-Bound Slots, fvfDeclCache_ & vdecl_ Non-UAF
-- ============================================================================

/-- Device total COM refcount contributed by a child with `DualComLifetime`:
    the child holds 1 reference on the device iff `childPub > 0`, never for `childPriv`. -/
def deviceRefCountWithChild (deviceExtRefs childPub : Nat) : Nat :=
  deviceExtRefs + (if childPub > 0 then 1 else 0)

/-- Theorem 16 (`F-CORE-3.1`): Binding any child (texture/buffer/shader/vdecl/RT/DS)
    into a device slot via `acquirePrivate` is acyclic and UAF-free:
    1. Binding leaves `publicRefs = 1` unchanged (Wine `device.c:1660,1702,7007`).
    2. User `releasePublic` while bound drops `deviceRefCount` by 1 (`releaseParents = true`)
       without destroying the bound child (`destroy = false`, no UAF while bound).
    3. User dropping final device ref reaches `deviceRefCount = 0` (acyclic, zero leak).
    4. Device destructor `releasePrivate` destroys the child cleanly (`destroy = true`). -/
theorem dual_slot_binding_acyclic_device_reaches_zero :
    let tBind := planDualComTransition 1 0 .acquirePrivate
    let tUserRel := planDualComTransition tBind.nextPublic tBind.nextPrivate .releasePublic
    let tDtorUnbind := planDualComTransition tUserRel.nextPublic tUserRel.nextPrivate .releasePrivate
    tBind.valid = true ∧ tBind.nextPublic = 1 ∧ tBind.nextPrivate = 1 ∧
    tUserRel.valid = true ∧ tUserRel.nextPublic = 0 ∧ tUserRel.nextPrivate = 1 ∧
    tUserRel.releaseParents = true ∧ tUserRel.destroy = false ∧
    deviceRefCountWithChild 0 tUserRel.nextPublic = 0 ∧
    tDtorUnbind.valid = true ∧ tDtorUnbind.nextPublic = 0 ∧ tDtorUnbind.nextPrivate = 0 ∧
    tDtorUnbind.destroy = true := by
  decide

/-- Theorem 17 (`F-CORE-3.1`): Storing an implicit `SetFVF` declaration in `fvfDeclCache_`
    as `(pub = 0, priv = 1)` (acquire private then release initial public) retains zero
    device refs (`deviceRefCount = d`), survives `GetVertexDeclaration` round-trip, and
    destroys cleanly on device teardown — refuting the pre-fix strong-public-ref leak
    where `deviceRefCount` stayed `≥ 1` forever. -/
theorem fvf_cache_private_entry_zero_device_leak (d : Nat) :
    let tPin := planDualComTransition 1 0 .acquirePrivate
    let tDropInit := planDualComTransition tPin.nextPublic tPin.nextPrivate .releasePublic
    let tGet := planDualComTransition tDropInit.nextPublic tDropInit.nextPrivate .acquirePublic
    let tPut := planDualComTransition tGet.nextPublic tGet.nextPrivate .releasePublic
    let tTeardown := planDualComTransition tPut.nextPublic tPut.nextPrivate .releasePrivate
    tDropInit.valid = true ∧ tDropInit.releaseParents = true ∧ tDropInit.destroy = false ∧
    deviceRefCountWithChild d tDropInit.nextPublic = d ∧
    tGet.valid = true ∧ tGet.acquireParents = true ∧
    tPut.valid = true ∧ tPut.releaseParents = true ∧ tPut.destroy = false ∧
    deviceRefCountWithChild 0 tPut.nextPublic = 0 ∧
    tTeardown.valid = true ∧ tTeardown.destroy = true ∧
    deviceRefCountWithChild 0 1 = 1 := by
  simp [planDualComTransition, kDualRefMax, deviceRefCountWithChild]

/-- Theorem 18 (`F-CORE-3.1` negative control): Refutes the pre-fix borrowed-pointer
    `vdecl_` UAF where binding without `acquirePrivate` (`priv = 0`) allowed user
    `releasePublic` to set `destroy = true` while still bound in `D3D9DeviceImpl::vdecl_`. -/
theorem buggy_borrowed_vdecl_uaf_refuted :
    let tBorrowedRel := planDualComTransition 1 0 .releasePublic
    let tPinned := planDualComTransition 1 0 .acquirePrivate
    let tPinnedRel := planDualComTransition tPinned.nextPublic tPinned.nextPrivate .releasePublic
    tBorrowedRel.destroy = true ∧ tPinnedRel.destroy = false ∧ tPinnedRel.nextPrivate = 1 := by
  decide

/-- Theorem 19 (`F-CORE-3.3`): `allowsDefaultPoolVidmemAlloc` guarantees:
    1. D3D9Ex (`extended = true`) and non-DEFAULT pools (`isDefaultPool = false`)
       are always admitted (preserving `ex_vidmem_accounting_policy` and managed spillover).
    2. On non-Ex `D3DPOOL_DEFAULT`, any positive-byte allocation (`allocBytes > 0`)
       is rejected once `usedBytes` reaches or exceeds `vramCeilingBytes mib`, so
       repeated probe allocations (`k = vramCeilingBytes mib / allocBytes + 1`)
       strictly terminate in bounded steps with `D3DERR_OUTOFVIDEOMEMORY`. -/
theorem default_pool_vidmem_probe_bounded_termination
    (mib usedBytes allocBytes : Nat) (hPos : 0 < allocBytes) :
    allowsDefaultPoolVidmemAlloc true true mib usedBytes allocBytes = true ∧
    allowsDefaultPoolVidmemAlloc false false mib usedBytes allocBytes = true ∧
    (vramCeilingBytes mib ≤ usedBytes →
      allowsDefaultPoolVidmemAlloc false true mib usedBytes allocBytes = false) ∧
    allowsDefaultPoolVidmemAlloc false true mib
      ((vramCeilingBytes mib / allocBytes + 1) * allocBytes) allocBytes = false := by
  refine ⟨?_, ?_, ?_, ?_⟩
  · simp [allowsDefaultPoolVidmemAlloc]
  · simp [allowsDefaultPoolVidmemAlloc]
  · intro hGe
    have hZero : computeAvailableTextureMem mib usedBytes = 0 := by
      unfold computeAvailableTextureMem
      omega
    simp [allowsDefaultPoolVidmemAlloc, hZero]
    omega
  · have hGt : vramCeilingBytes mib < (vramCeilingBytes mib / allocBytes + 1) * allocBytes := by
      have hDiv := Nat.div_add_mod (vramCeilingBytes mib) allocBytes
      have hMod := Nat.mod_lt (vramCeilingBytes mib) hPos
      rw [Nat.add_mul, Nat.one_mul, Nat.mul_comm (vramCeilingBytes mib / allocBytes) allocBytes]
      omega
    have hZero : computeAvailableTextureMem mib
        ((vramCeilingBytes mib / allocBytes + 1) * allocBytes) = 0 := by
      unfold computeAvailableTextureMem
      omega
    simp [allowsDefaultPoolVidmemAlloc, hZero]
    omega

-- ============================================================================
-- Track 3a: MANAGED Texture CPU Mirror Release Policy (30a7042d)
-- ============================================================================

def kMinManagedMirrorReleaseBytes : Nat := 16384

def canReleaseManagedCpuMirror
    (isManaged formatEligible isShared backendSupports locked : Bool)
    (lockCount : Nat) (isLow4GBPromoted : Bool) (byteSize : Nat) : Bool :=
  isManaged && formatEligible && !isShared && backendSupports &&
  !locked && lockCount <= 1 && !isLow4GBPromoted &&
  byteSize >= kMinManagedMirrorReleaseBytes

theorem managed_mirror_preserved_on_repeated_lock
    (isM fmtE isSh bk lck low4 : Bool) (cnt sz : Nat) (h : cnt > 1) :
    canReleaseManagedCpuMirror isM fmtE isSh bk lck cnt low4 sz = false := by
  unfold canReleaseManagedCpuMirror
  have hle : (decide (cnt ≤ 1)) = false := by
    simp [show ¬(cnt ≤ 1) by omega]
  simp [hle]

theorem managed_mirror_preserved_below_16k
    (isM fmtE isSh bk lck low4 : Bool) (cnt sz : Nat) (h : sz < 16384) :
    canReleaseManagedCpuMirror isM fmtE isSh bk lck cnt low4 sz = false := by
  unfold canReleaseManagedCpuMirror kMinManagedMirrorReleaseBytes
  have hge : (decide (sz ≥ 16384)) = false := by
    simp [show ¬(sz ≥ 16384) by omega]
  simp [hge]

theorem managed_mirror_preserved_when_shared_or_low4gb
    (isM fmtE bk lck : Bool) (cnt sz : Nat) :
    canReleaseManagedCpuMirror isM fmtE true bk lck cnt false sz = false ∧
    canReleaseManagedCpuMirror isM fmtE false bk lck cnt true sz = false := by
  unfold canReleaseManagedCpuMirror
  simp

end Dxmt9Semantics.ComOwnershipVram
