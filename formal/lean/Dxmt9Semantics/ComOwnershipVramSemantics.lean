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
    if ext == 0 then
      ⟨p32, ext, false, false, false, false⟩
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

/-- Contribution to `poolDefaultCount` for `Reset()` gating (`R-CORE-4.9`, `R-CORE-4.9.1`):
    implicit backbuffers/swapchain surfaces contribute `0`; explicit `D3DPOOL_DEFAULT`
    resources (`pool = 0`) contribute `1`. -/
def poolDefaultResetContribution (pool : Nat) (isImplicitContainerChild : Bool) : Nat :=
  if isImplicitContainerChild then 0
  else if pool == 0 then 1
  else 0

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
    cases act <;> simp only [planCachedComTransition] at hv ⊢ <;> split at hv <;> simp_all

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
  constructor <;> intro hv <;> simp only [planCachedComTransition] at hv ⊢ <;> split at hv <;> simp_all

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

end Dxmt9Semantics.ComOwnershipVram
