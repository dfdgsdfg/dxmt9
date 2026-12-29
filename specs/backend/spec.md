---
type: "Spec"
title: "Backend Specification"
description: "Single-architecture DirectWireEncode over Shared-Ring Flat Opcode Stream execution and shared ownership."
tags: [specs, backend, shared-ring, spec]
---

# Backend Specification

## Execution architecture

[DirectWireEncode](direct-wire-encode/spec.md) over a **Shared-Ring Flat Opcode
Stream** targeting Metal 4 (`MTL4CommandQueue`, `MTL4CommandBuffer`,
`MTL4RenderCommandEncoder`, `MTL4ArgumentTable`, `MTL4Compiler`, `MTL4Archive`,
and `MTLResidencySet`) is the sole backend execution architecture.

Prior art and design mapping are documented in
[`docs/research/shared-ring-flat-opcode-stream.md`](../../docs/research/shared-ring-flat-opcode-stream.md).

```mermaid
flowchart LR
  PE["PE state shadow + SPSC ring writer"] -->|"direct UMA write + release seq"| RING["D9CSharedQueueProgress + SharedCommandRing + SharedUploadRing + SharedQueryTable"]
  PE -.->|"conditional wine_unix_call doorbell"| ENC["Encode thread: copy-once validate + DirectEncodeState + Conservative/TBDR + Metal 4"]
  RING -->|"single-pass decode (reclaims consumerSeq)"| ENC
  ENC -->|"MTL4CommandBuffers + GPU waterline"| GPU["Metal 4 / Finish: reclaim UMA upload ring, allocators, residency & handles"]
```

## Ownership and data boundaries

| Owner | Responsibility |
|---|---|
| PE D3D9 | COM validation, `D3DCREATE_MULTITHREADED` entry serialization, getters, state blocks, dirty-delta filtering, `SharedCommandRing` writes, direct `SharedUploadRing` UMA writes, and lock-free `SharedQueryTable` reads |
| PE bridge | ABI marshalling only: negotiation, conditional doorbell wake, oversized fallback, hard sync drains, and WSI bootstrap |
| Three Lock-Free Shared Rings | 128B cache-line split `D9CSharedQueueProgress`, low-4GB `SharedCommandRing`, GPU-visible UMA `SharedUploadRing`, and lock-free `SharedQueryTable` (`R-BACK-45.15`, `R-BACK-48.2`) |
| Encode thread | Copy-once TOCTOU validation, lock-free dense ID lookup (`DenseDeviceSlotTable`), persistent flat `DirectEncodeState`, dirty domains, `Conservative`/`TBDR` pass lowering (`R-BACK-46.*`), `CbHazardTracker`, and Metal 4 encoding (`R-BACK-47.*`) |
| Presenter | Drawable acquisition, `CAMetalLayer` residency, and tail Present |
| GPU/Finish | Ordered completion (`completedSeqId` / `presentCompletedSeqId`) via `MTL4CommitFeedback` and lock-free waterline reclamation of UMA slices, rename slabs, allocators, residency removals, and handles (`R-BACK-48.8`) |

Shared ring bytes are writable by PE until the monotonic sequence cursor
advances (`memory_order_release`) and are copied once into Encode-thread
private scratch before validation and Metal 4 encoding; validation never trusts
in-place ring bytes across a second read. `SharedCommandRing` slots reclaim
immediately on decode/copy (`consumerSeq`); `SharedUploadRing` UMA slices,
dynamic rename slabs, `MTL4CommandAllocator` slots, deferred `MTLResidencySet`
removals, and deferred resource destroys remain completion-owned until
`completedSeqId >= lastUsedSeqId`.

## Runtime ordering and failures

PE writes flat packets contiguously (emitting forward-only `OP_WRAP` when
trailing ring bytes are insufficient), publishes `tail` with release + seq_cst
fence ordering, and skips `wine_unix_call` whenever `consumerState == ACTIVE`.
The Encode thread spins briefly when empty, sets `consumerState = SLEEPING`,
and re-checks `tail` before blocking.

Any malformed header, integer overflow, invalid `OP_WRAP`, or stale handle
triggers terminal `DirectEncodeQueue::enterFailStop()` and publishes
`D9CSharedQueueProgress::failStopOrLost = 1` without executing Metal effects;
any failure after prefix sub-CB submission drains that same-queue prefix before
releasing leases, poisons admission, and wakes all waiters. `Reset`/shutdown
drain the ring/FIFO and GPU before mutating worker-owned state.

## Runtime overrides, MetalFX, and Metal HUD

User-facing backend overrides resolved by the cold
[Configuration spec](../configuration/spec.md) enter unix/Metal 4 code through
an immutable POD `Dxmt9RuntimeConfig` snapshot (`R-CFG-1.3`) with zero hot-path
`getenv()`, file I/O, or bridge round-trips:

- **Sampler & shader archive overrides (`R-BACK-3.23`–`3.25`):**
  - `makeSamplerInfo()` (`src/dxmt9/pipeline/dxmt9_pipeline_cache.mm`) applies
    `d3d9.samplerAnisotropy` as a pure value transform while guarding pure
    `POINT`, depth-compare (`PCF`/`HWDST`), and `Fetch4` samplers.
  - `src/dxmt9/metal/dxmt9_direct_metal_draw.mm` applies `d3d9.samplerLodBias`
    and `d3d9.clampNegativeLodBias`, skipping `kFourCcGet4`/`kFourCcGet1`
    sentinels and preserving the zero-bias fast path.
  - `src/dxmt9/pipeline/dxmt9_archive_prewarm.mm` executes
    `DXMT9_CLEAR_SHADER_CACHE` / `dxmt9.clearShaderCache` strictly at cold init
    before `MTL4Archive` load/prewarm under non-blocking `flock` (falling back
    to compile-only on contention), never while `SerializerGate` or
    `MTL4Compiler` holds active references.
- **Presenter pacing, MetalFX & Metal HUD (`R-BACK-6.13`–`6.16`):**
  `src/dxmt9/present/wsi/dxmt9_presenter.mm` and
  `src/dxmt9/present/policy/dxmt9_present_policy.hpp` own
  frame-rate limiting (`auto` / `metal` / `cpu`), unified `d3d9.presentInterval`
  / `d3d9.maxFrameLatency` overrides, Metal 4 MetalFX Spatial swapchain
  upscaling (isolated to `Presenter` with `ResidencySetTracker` membership and
  sequence-ID reclamation), and optional `_CADeveloperHUDProperties` custom
  metrics (`present/hud/dxmt9_hud.{hpp,mm}`, dynamic SPI lookup preferring macOS 26+ `FPMTLMetricsServiceInternal`
  selectors with legacy fallback, 250–500 ms rate limit, live `Actual FPS` in
  both `minimal` and `full` modes, `CounterSnapshot` + `MTL4CommitFeedback`
  metrics in `full` mode without requiring a Perfetto SDK build).
- **Decoupled latest-frame presenter & low-latency pacer (`R-BACK-6.17`–`6.18`):**
  See [present/spec](present/spec.md) for the four presentation modes
  (`VSync`, `Sync`, `Async Unsynced`, and `Fast Sync / Async+DSync`) and
  orthogonal timing controllers.
  4-layer unidirectional DAG (`policy -> {async | hud} -> wsi`):
  `present/policy/dxmt9_present_policy.hpp` (shared `PresentFramePlan` SSOT),
  `present/policy/dxmt9_present_pacer.hpp` (`PresentClockScheduler`,
  `LowLatencyFramePacer`, `AsyncPresentDeadlineController`),
  `present/policy/dxmt9_async_present_ring.hpp` (`AsyncLatestFrameRingState`),
  and `present/async/dxmt9_async_presenter.{hpp,mm}` (5-slot private ring,
  single `QOS_CLASS_USER_INTERACTIVE` presenter thread, post-`nextDrawable`
  late-latch, independent `MTLCommandQueue` blit, display-synced `CAMetalLayer`
  default via `dxmt9.asyncPresentDisplaySync`, `CAMetalDrawable.presentedTime`
  deadline scheduling, strict `ImmediateUnlocked` gating) and opt-in
  `dxmt9.lowLatencyPacer`
  (`off | vsync_jit | ema`, closed-loop residual-wait servo). Paced/VSync,
  frame-limited, clock-paced, headless, capture, and mirror paths remain on
  the synchronous presenter.
- **Metal 4 frame interpolation foundation (`R-BACK-6.19`–`6.21`):**
  [frame-interpolation/spec](frame-interpolation/spec.md) extends
  `AsyncLatestFrameRingState` with opt-in `PrevAnchor` pinning and
  `LowLatencyFramePacer` with half-refresh JIT pacing plus dual-tick cadence
  for future Presenter-side GPU Optical Flow + `MTL4FXFrameInterpolator` 2x
  frame generation.

The diagram below depicts the synchronous presentation path (`VSync` / `Sync`);
see [present/spec](present/spec.md) for all four presentation modes (`VSync`,
`Sync`, `Async Unsynced`, and `Fast Sync / Async+DSync`).

```mermaid
sequenceDiagram
  participant Q as "CommandQueue"
  participant P as "Presenter (src/dxmt9/present)"
  participant L as "CAMetalLayer / macOS"

  Q->>P: Encode present (resolved presentInterval, maxFrameRate)
  alt d3d9.maxFrameRate > 0 (cpu mode or non-divisor)
    P->>P: Sleep/yield to monotonic frame deadline (1/N s)
  end
  P->>P: Acquire CAMetalLayer drawable
  opt dxmt9.metalFxSpatial == True
    P->>P: Encode MTLFX spatial upscale -> drawable texture
  end
  alt metal pacing (divisor of refresh Hz)
    P->>L: presentDrawable:afterMinimumDuration:
  else normal / VSync off
    P->>L: presentDrawable:
  end
  opt MTL_HUD_ENABLED && interval elapsed >= 250ms
    P->>L: Update _CADeveloperHUDProperties (CounterSnapshot + CommitFeedback)
  end
```

## Shared contracts and verification

- [Backend requirements](requirements.md): translation, command encoding, PSO
  caches, resources, presentation, multisampling, and Wine boundary contracts.
- [Configuration spec](../configuration/spec.md): cross-cutting `dxmt9.conf`,
  `DXMT9_CONFIG`, precedence, and PE↔unix POD snapshot delivery (`R-CFG-*`).
- [DirectWireEncode spec](direct-wire-encode/spec.md): three-ring lock-free
  shared memory layout (`SharedCommandRing`, `SharedUploadRing`,
  `SharedQueryTable`), SPSC ordering, conditional doorbell, and opcode routing
  (`R-BACK-45.1`–`45.18`).
- [Pass lowering spec](pass-lowering/spec.md): dual-mode `Conservative`
  (DRAM-persistent control/oracle) vs `TBDR` (elision, `Memoryless`, hoist,
  Metal 4 subpass fusion) pass lowering over the single Metal 4 backend
  (`R-BACK-46.1`–`46.9`).
- [Metal 4 runtime spec](metal4/spec.md): `MTL4CommandAllocator` ring,
  `MTL4ArgumentTable`, split `MTLResidencySet`, global `Untracked` + explicit
  barriers, and `SerializerGate` compiler/archive concurrency (`R-BACK-47.1`–`47.9`).
- [Memory & lifetime spec](memory-lifetime/spec.md): Apple Silicon UMA storage
  matrix, shared UMA `SharedUploadRing`, sub-allocation dynamic rename, dense
  generation-tagged slot tables, and sequence-ID dual reclamation (`R-BACK-48.1`–`48.9`).
- [Presentation modes & pacing](present/spec.md): `VSync`, `Sync`, `Async Unsynced`,
  and `Fast Sync` (`Async+DSync`) modes, orthogonal schedulers, and 4-layer
  presenter architecture (`R-BACK-6.1`–`6.18`).
- [Surface operations](surface-ops/spec.md): copy/fill/scale/readback semantics.
- [Lock-scope refinement](lock-scope/spec.md): bounded synchronization
  contract ([requirements](lock-scope/requirements.md)) for texture/surface upload and lock scopes.
- [Verification suite](../verification/spec.md): active TLA+ inventory and its
  scope (`R-VERIF-2.26` tracks `SharedCommandRing.tla`, `SharedUploadRing.tla`,
  and `SharedQueryTable.tla`).
- [DirectWireEncode gaps](direct-wire-encode/gap.md): shared-ring migration
  implementation, native TOCTOU/wrap tests, GPU oracle, and performance gates.

No bounded formal model alone proves shader ABI bytes, Metal behavior, pixels,
C++ memory ordering, or end-to-end performance.

---

## Formal Verification & Reflection Mapping

| Contract | Lean 4 / TLA+ Models | Reflected Headers & Production Owners | Grounding & Exclusions |
|---|---|---|---|
| `R-VERIF-18` | `Dxmt9Semantics/CoordSemantics.lean` (12 theorems) | `core_format.cpp`, `dxmt9_direct_metal_constants.cpp`, `dxmt9_ffp_shaders.cpp`, `dxmt9_format_convert.cpp` | `dxmt9-semantics-lean-differential-spec`, `dxmt9-semantics-metal-gpu-oracle-spec` (quad row `0`/`H-1`, `VPOS`); IEEE subpixel tie-breaking & MSAA sample offsets outside Lean scope |
| `R-VERIF-23`, `R-VERIF-24` | `VertexSemantics.lean`, `SamplerSemantics.lean` | `dxmt9_shader_semantics_tables.generated.hpp`, `dxmt9_state_tables.generated.hpp` → `dxmt9_vertex_descriptor.hpp`, `dxmt9_pipeline_state_cache.mm`, `dxmt9_direct_metal_draw.mm` | `VTX_FMT`/`STREAM_STEP`/`SAMPLER` differential oracle |
| `R-VERIF-33` | `DepthStencilSemantics.lean` (8 theorems) | `dxmt9_state_tables.generated.hpp` → `dxmt9_pipeline_key.cpp`, `dxmt9_direct_metal_{draw.mm,encoder_core.cpp,prefetch.mm}`, `dxmt9_direct_wire_predicates.hpp`, `dxmt9_tbdr_subpass_fusion.hpp` | `DS_*` differential oracle, `dxmt9-core-ffp-state-key-spec` |
| `F-BACK-1.1`–`1.3` | `BlendMrtPsoSemantics.lean` (8 theorems), `DrawPsoIdentity.tla`, `PsoSlotPublication.tla`, `AsyncPsoPrefetch.tla` | `dxmt9_state_tables.generated.hpp` → `dxmt9_pipeline_key.cpp`, `core_constants.hpp` | `BLEND_KEY`/`MS_MASK_A2C` differential oracle; hardware Metal blend-unit float rounding outside Lean scope |
| `F-BACK-3.1`–`3.4` *(F5, planned)* | Planned: Lean 4 `TexturePolicyPresentSemantics.lean` + TLA+ `TextureMigrationAndHeapReclaim.tla` | Target: `dxmt9_state_tables.generated.hpp` → `dxmt9_resource_pool_texture.mm`, `dxmt9_heap_manager.mm`, `dxmt9_presenter.mm` | Monotone usage-promotion lattice, in-flight migration safety, total Present pacing ADT, and heap reclamation waterline. |
| `F-BACK-4.1`–`4.2` *(F8a, planned)* | Planned: Lean 4 `PsoKeyArchiveNonInterference.lean` | Target: shared canonical key helper → `dxmt9_pipeline_key.cpp`, `dxmt9_pipeline_cache.mm` | Dual-path PSO key equivalence/non-interference and diagnostic-variant/backend archive isolation. |
| `F-BACK-6.1`–`6.3` *(implemented)* | Lean 4 `TexturePolicyPresentSemantics.lean` (`asyncPresentEligible`, `stepJitPacerDelayNs`) + TLA+ `AsyncLatestFrameRing.tla` (safety + progress + 3 negative controls) | `dxmt9_pipeline_policy_tables.generated.hpp` → `dxmt9_async_present_ring.hpp`, `dxmt9_present_pacer.hpp`, `dxmt9_async_presenter.mm`, `dxmt9_presenter.mm`, `dxmt9_direct_metal_encoder.mm` | Strict `ImmediateUnlocked` gating, bounded JIT servo, single drawable owner, late-latch supersession, generation-safe resize/teardown; raw mouse input (`winemac.drv`) and photodiode timing outside scope. |
